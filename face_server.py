#!/usr/bin/env python3
"""
face_server.py — Serveur reconnaissance faciale (OpenCV LBPH) + Alerte Gmail
═════════════════════════════════════════════════════════════════════════════
Installation :
    pip install flask opencv-python numpy Pillow

Entraînement (ajoutez des photos dans known_faces/) :
    known_faces/
        iheb.jpg        ← nom du fichier = identité reconnue
        alice.jpg
        iheb_2.jpg      ← variante acceptée (normalisée → "iheb")

Démarrage :
    python face_server.py

Routes disponibles :
    POST /recognize         ← ESP32 envoie un JPEG, reçoit {"recognized": bool, ...}
    POST /alert             ← ESP32 envoie un JPEG intrus → sauvegarde + email
    GET  /health            ← État du serveur (JSON)
    GET  /test_recognize    ← Test manuel depuis le dashboard (?ip=192.168.x.x)
    GET  /                  ← Dashboard HTML (flux vidéo + bouton test)
    GET  /reload_faces      ← Recharger les visages sans redémarrer
"""

import os
import io
import re
import cv2
import smtplib
import logging
import urllib.request
import numpy as np
from datetime import datetime
from email.message import EmailMessage
from PIL import Image
from flask import Flask, request, jsonify

# ─── Configuration ────────────────────────────────────────────────────────────
KNOWN_FACES_DIR      = "known_faces"
CONFIDENCE_THRESHOLD = float(os.getenv("FACE_DISTANCE_THRESHOLD", "85"))
                       # Distance LBPH : 0 = identique, >100 = très différent.
                       # 85 = bon équilibre sécurité/tolérance.
                       # Augmentez (ex: 100) si trop de faux refus.
                       # Baissez (ex: 60) pour plus de sécurité.
CONFIDENCE_DISPLAY_MAX = float(os.getenv("FACE_CONFIDENCE_DISPLAY_MAX", "120"))
                       # Distance maximale utilisée pour normaliser l'affichage en %.
                       # confiance_% = max(0, 1 - distance / CONFIDENCE_DISPLAY_MAX)
SERVER_PORT          = 5000

# ─── Configuration Gmail ──────────────────────────────────────────────────────
# Pour créer un mot de passe d'application :
#   https://myaccount.google.com/apppasswords  (2FA doit être activée)
def load_env_file(path: str = ".env") -> None:
    if not os.path.exists(path):
        return
    with open(path, "r", encoding="utf-8") as f:
        for line in f:
            raw = line.strip()
            if not raw or raw.startswith("#") or "=" not in raw:
                continue
            key, value = raw.split("=", 1)
            os.environ.setdefault(key.strip(), value.strip().strip("\"").strip("'"))


def env_bool(name: str, default: str = "false") -> bool:
    return os.getenv(name, default).strip().lower() in {"1", "true", "yes", "y", "on"}


load_env_file()

GMAIL_SENDER   = os.getenv("GMAIL_SENDER", "")
GMAIL_PASSWORD = os.getenv("GMAIL_PASSWORD", "")  # Mot de passe d'APPLICATION (16 caractères)
GMAIL_RECEIVER = os.getenv("GMAIL_RECEIVER", "")
GMAIL_ENABLED  = env_bool("GMAIL_ENABLED", "false")

# IP par défaut de l'ESP32 (utilisée par le dashboard et /test_recognize)
ESP32_IP_DEFAULT = os.getenv("ESP32_IP_DEFAULT", "192.168.1.11")

# ─── Logging ──────────────────────────────────────────────────────────────────
logging.basicConfig(
    level=logging.INFO,
    format="%(asctime)s [%(levelname)s] %(message)s",
    datefmt="%H:%M:%S"
)
log = logging.getLogger(__name__)

if GMAIL_ENABLED and not (GMAIL_SENDER and GMAIL_PASSWORD and GMAIL_RECEIVER):
    GMAIL_ENABLED = False
    log.warning("Gmail activé mais variables manquantes — désactivation")

# ─── Flask App ────────────────────────────────────────────────────────────────
app = Flask(__name__)

# ─── Moteur OpenCV LBPH ───────────────────────────────────────────────────────
# LBPH = Local Binary Pattern Histogram.
# Avantages : rapide, pas de GPU, fonctionne avec peu de photos d'entraînement.
face_recognizer  = cv2.face.LBPHFaceRecognizer_create()
face_detector    = cv2.CascadeClassifier(
    cv2.data.haarcascades + "haarcascade_frontalface_default.xml"
)
known_face_names: list[str] = []   # index label → nom d'identité
model_trained    = False

# ─── Utilitaires image ────────────────────────────────────────────────────────

def detect_faces_gray(img_gray: np.ndarray):
    """Retourne les rectangles des visages détectés dans une image grise."""
    # Essai 1 : paramètres stricts (bonne qualité)
    rects = face_detector.detectMultiScale(
        img_gray,
        scaleFactor=1.1,
        minNeighbors=4,
        minSize=(40, 40)
    )
    if len(rects) > 0:
        return rects
    # Essai 2 : paramètres souples (image ESP32 compressée ou petite)
    rects = face_detector.detectMultiScale(
        img_gray,
        scaleFactor=1.2,
        minNeighbors=3,
        minSize=(30, 30)
    )
    if len(rects) > 0:
        log.debug("Visage détecté en mode souple (qualité image basse)")
    return rects


def pil_to_gray(pil_image: Image.Image) -> np.ndarray:
    """Convertit une image PIL en numpy array niveaux de gris."""
    rgb  = np.array(pil_image.convert("RGB"))
    return cv2.cvtColor(rgb, cv2.COLOR_RGB2GRAY)


def bytes_to_gray(raw_bytes: bytes) -> np.ndarray | None:
    """Décode des bytes JPEG/PNG en image grise. Retourne None si erreur."""
    try:
        pil = Image.open(io.BytesIO(raw_bytes))
        return pil_to_gray(pil)
    except Exception as e:
        log.error(f"Décodage image échoué : {e}")
        return None


def normalize_name(raw: str) -> str:
    """'iheb_2', 'iheb-3', 'iheb3' → 'iheb'."""
    return re.sub(r"[_\-]?\d+$", "", raw.strip().lower()) or raw.strip().lower()


def preprocess_face_roi(gray: np.ndarray, x: int, y: int, w: int, h: int) -> np.ndarray:
    """Recadre, redimensionne et égalise l'histogramme du visage."""
    roi = cv2.resize(gray[y:y+h, x:x+w], (150, 150))
    return cv2.equalizeHist(roi)


def predict_best(gray: np.ndarray) -> dict | None:
    """
    Détecte jusqu'à 3 visages et retourne la prédiction avec la distance minimale.
    Retourne None si aucun visage n'est détecté.
    """
    rects = detect_faces_gray(gray)
    if len(rects) == 0:
        return None

    # Trie par surface décroissante, on garde les 3 plus grands
    rects = sorted(rects, key=lambda r: r[2] * r[3], reverse=True)[:3]
    best  = None

    for x, y, w, h in rects:
        roi = preprocess_face_roi(gray, x, y, w, h)
        label, distance = face_recognizer.predict(roi)
        confidence      = max(0.0, 1.0 - distance / CONFIDENCE_DISPLAY_MAX)
        name            = known_face_names[label] if label < len(known_face_names) else "inconnu"
        candidate = {
            "name":       name,
            "distance":   float(distance),
            "confidence": float(confidence),
            "recognized": bool(distance <= CONFIDENCE_THRESHOLD),
        }
        if best is None or candidate["distance"] < best["distance"]:
            best = candidate

    return best

# ─── Chargement / entraînement du modèle ─────────────────────────────────────

def load_known_faces():
    """Lit known_faces/, entraîne le modèle LBPH, met à jour known_face_names."""
    global known_face_names, model_trained

    known_face_names = []
    model_trained    = False

    os.makedirs(KNOWN_FACES_DIR, exist_ok=True)

    faces_data:  list[np.ndarray] = []
    labels_data: list[int]        = []
    label_map:   dict[str, int]   = {}
    current_id   = 0

    for filename in sorted(os.listdir(KNOWN_FACES_DIR)):
        if not filename.lower().endswith((".jpg", ".jpeg", ".png")):
            continue

        raw_name = os.path.splitext(filename)[0]
        name     = normalize_name(raw_name)
        filepath = os.path.join(KNOWN_FACES_DIR, filename)

        if name not in label_map:
            label_map[name] = current_id
            known_face_names.append(name)
            current_id += 1

        label = label_map[name]

        try:
            pil   = Image.open(filepath)
            gray  = pil_to_gray(pil)
            rects = detect_faces_gray(gray)

            if len(rects) == 0:
                log.warning(f"  Aucun visage dans {filename} — fichier ignoré")
                continue

            # On prend le plus grand visage de la photo d'entraînement
            rects = sorted(rects, key=lambda r: r[2] * r[3], reverse=True)
            x, y, w, h = rects[0]
            roi = preprocess_face_roi(gray, x, y, w, h)
            faces_data.append(roi)
            labels_data.append(label)

            suffix = f" → identité '{name}'" if raw_name != name else ""
            log.info(f"  ✅ Visage chargé : {raw_name}{suffix} (face at {x},{y} size {w}x{h})")

        except Exception as e:
            log.error(f"  Erreur chargement {filename} : {e}")

    if len(faces_data) == 0:
        log.warning(f"Aucun visage valide dans '{KNOWN_FACES_DIR}/'")
        log.warning("  Ajoutez des photos JPG avec un visage bien visible et redémarrez.")
        return

    face_recognizer.train(faces_data, np.array(labels_data))
    model_trained = True
    log.info(f"Modèle entraîné : {len(faces_data)} image(s), {len(known_face_names)} identité(s)")
    log.info(f"  Identités : {', '.join(known_face_names)}")

# ─── Routes Flask ─────────────────────────────────────────────────────────────

@app.route("/recognize", methods=["POST"])
def recognize():
    """Reçoit un JPEG de l'ESP32, retourne {"recognized": bool, "name": str, ...}"""
    if not request.data:
        return jsonify({"error": "Aucune image reçue"}), 400

    log.info(f"Image reçue pour reconnaissance : {len(request.data)} bytes")

    # Mode démo : si aucun modèle, ouvre automatiquement (pratique pour les tests)
    if not model_trained:
        log.warning("MODE DÉMO — porte ouverte pour tout le monde")
        log.warning(f"  Ajoutez des photos dans '{KNOWN_FACES_DIR}/' et relancez le serveur")
        return jsonify({
            "recognized": True,
            "name":       "demo_mode",
            "confidence": 1.0,
            "message":    f"Ajoutez des photos dans {KNOWN_FACES_DIR}/ et redémarrez"
        })

    try:
        gray = bytes_to_gray(request.data)
        if gray is None:
            return jsonify({"recognized": False, "message": "Image illisible"}), 400

        best = predict_best(gray)

        if best is None:
            log.info("Aucun visage détecté dans l'image")
            log.info(f"  → Taille image : {gray.shape}, min={gray.min()}, max={gray.max()}")
            log.info("  → Conseil : approchez-vous de la caméra, améliorez l'éclairage")
            return jsonify({
                "recognized": False,
                "name":       None,
                "confidence": 0.0,
                "message":    "Aucun visage détecté — centrez votre visage"
            })

        log.info(f"Résultat : {best['name']} | distance={best['distance']:.1f} "
                 f"| confiance={best['confidence']:.2f} ({best['confidence']*100:.0f}%)"
                 f"| seuil={CONFIDENCE_THRESHOLD} | reconnu={best['recognized']}")

        if best["recognized"]:
            return jsonify({
                "recognized": True,
                "name":       best["name"],
                "confidence": best["confidence"],
                "distance":   best["distance"],
            })
        else:
            return jsonify({
                "recognized": False,
                "name":       None,
                "confidence": best["confidence"],
                "distance":   best["distance"],
                "message":    "Visage non autorisé"
            })

    except Exception as e:
        log.error(f"Erreur reconnaissance : {e}", exc_info=True)
        return jsonify({"error": str(e)}), 500


@app.route("/alert", methods=["POST"])
def alert():
    """Reçoit un JPEG intrus, le sauvegarde localement et envoie un email Gmail."""
    if not request.data:
        return jsonify({"error": "Aucune image reçue"}), 400

    uid        = request.headers.get("X-Alert-UID", "INCONNU")
    timestamp  = datetime.now().strftime("%Y-%m-%d %H:%M:%S")
    image_data = request.data

    log.warning(f"🚨 ALERTE INTRUSION ! UID={uid} — {timestamp}")

    # Sauvegarde locale
    alert_dir = "alerts"
    os.makedirs(alert_dir, exist_ok=True)
    fname = f"{alert_dir}/intruder_{datetime.now().strftime('%Y%m%d_%H%M%S')}.jpg"
    with open(fname, "wb") as f:
        f.write(image_data)
    log.info(f"Image intrus sauvegardée : {fname}")

    if GMAIL_ENABLED:
        success = send_gmail_alert(image_data, uid, timestamp)
        status  = "alert_sent" if success else "alert_failed_but_saved"
        code    = 200 if success else 500
        return jsonify({"status": status, "saved_as": fname}), code
    else:
        log.info("Gmail désactivé — alerte sauvegardée localement seulement")
        return jsonify({"status": "alert_saved_locally", "saved_as": fname})


def send_gmail_alert(image_data: bytes, uid: str, timestamp: str) -> bool:
    """Envoie un email Gmail avec la photo de l'intrus en pièce jointe."""
    try:
        msg              = EmailMessage()
        msg["Subject"]   = f"🚨 ALERTE INTRUSION ESP32-CAM — {timestamp}"
        msg["From"]      = GMAIL_SENDER
        msg["To"]        = GMAIL_RECEIVER

        text_body = (
            f"Tentative d'intrusion détectée !\n"
            f"Date/Heure : {timestamp}\n"
            f"Carte RFID : {uid}\n"
            f"Échecs visage : 3 / 3\n"
            f"Photo de l'intrus en pièce jointe."
        )
        html_body = f"""<html><body>
<h2 style="color:#c0392b;">🚨 Tentative d'intrusion détectée !</h2>
<table border="1" cellpadding="8" style="border-collapse:collapse;">
  <tr><td><b>Date / Heure</b></td><td>{timestamp}</td></tr>
  <tr><td><b>Carte RFID</b></td><td>{uid}</td></tr>
  <tr><td><b>Échecs visage</b></td><td>3 / 3</td></tr>
</table>
<p>Photo de l'intrus en pièce jointe.</p>
<p><i>Système ESP32-CAM — Contrôle d'accès automatique</i></p>
</body></html>"""

        msg.set_content(text_body)
        msg.add_alternative(html_body, subtype="html")
        msg.add_attachment(image_data, maintype="image", subtype="jpeg",
                           filename="intruder.jpg")

        with smtplib.SMTP("smtp.gmail.com", 587, timeout=20) as server:
            server.ehlo()
            server.starttls()
            server.ehlo()
            server.login(GMAIL_SENDER, GMAIL_PASSWORD)
            server.send_message(msg)

        log.info(f"✅ Email envoyé à {GMAIL_RECEIVER}")
        return True

    except Exception as e:
        log.error(f"❌ Erreur Gmail : {e}", exc_info=True)
        return False


@app.route("/health", methods=["GET"])
def health():
    """État du serveur — utile pour diagnostiquer depuis un navigateur."""
    return jsonify({
        "status":                    "ok",
        "engine":                    "OpenCV LBPH",
        "model_trained":             model_trained,
        "known_faces_count":         len(known_face_names),
        "known_faces":               known_face_names,
        "confidence_threshold":      CONFIDENCE_THRESHOLD,
        "gmail_enabled":             GMAIL_ENABLED,
        "known_faces_dir":           os.path.abspath(KNOWN_FACES_DIR),
    })


@app.route("/reload_faces", methods=["GET"])
def reload_faces():
    """Recharge les visages sans redémarrer le serveur."""
    load_known_faces()
    return jsonify({
        "status":        "reloaded",
        "model_trained": model_trained,
        "known_faces":   known_face_names,
    })


@app.route("/test_recognize", methods=["GET"])
def test_recognize():
    """Test manuel : récupère une image depuis l'ESP32 et lance la reconnaissance."""
    ip = request.args.get("ip", ESP32_IP_DEFAULT)
    url = f"http://{ip}/capture"
    log.info(f"Test manuel — capture depuis {url}")
    try:
        with urllib.request.urlopen(url, timeout=6) as r:
            img_bytes = r.read()

        gray = bytes_to_gray(img_bytes)
        if gray is None:
            return jsonify({"recognized": False, "message": "Image illisible"}), 400

        best = predict_best(gray)
        if best is None:
            return jsonify({"recognized": False, "message": "Aucun visage détecté", "confidence": 0.0})

        if best["recognized"]:
            return jsonify({"recognized": True,  "name": best["name"],
                            "confidence": best["confidence"], "distance": best["distance"]})
        else:
            return jsonify({"recognized": False, "name": best["name"],
                            "confidence": best["confidence"], "message": "Visage non autorisé"})

    except urllib.error.URLError as e:
        log.error(f"Impossible de joindre l'ESP32 ({url}) : {e}")
        return jsonify({"error": f"ESP32 inaccessible : {e}"}), 503
    except Exception as e:
        log.error(f"Erreur test_recognize : {e}", exc_info=True)
        return jsonify({"error": str(e)}), 500


@app.route("/", methods=["GET"])
def dashboard():
    """Dashboard HTML : flux vidéo + bouton test reconnaissance."""
    esp32_ip = request.args.get("ip", ESP32_IP_DEFAULT)
    faces_str = ", ".join(known_face_names) if known_face_names else "Aucun (ajoutez des photos dans known_faces/)"
    status_color = "#4CAF50" if model_trained else "#f44336"
    status_label = f"{len(known_face_names)} identité(s) chargée(s)" if model_trained else "Modèle non entraîné — MODE DÉMO"

    return f"""<!DOCTYPE html>
<html lang="fr">
<head>
  <meta charset="UTF-8">
  <meta name="viewport" content="width=device-width, initial-scale=1.0">
  <title>ESP32-CAM — Contrôle d'accès</title>
  <style>
    * {{ box-sizing: border-box; margin: 0; padding: 0; }}
    body {{ font-family: Arial, sans-serif; background: #121212; color: #e0e0e0; padding: 20px; }}
    h1 {{ color: #4CAF50; margin-bottom: 16px; }}
    .card {{ background: #1e1e1e; border-radius: 10px; padding: 20px; margin-bottom: 16px;
             max-width: 700px; box-shadow: 0 4px 12px rgba(0,0,0,0.5); }}
    .stream {{ width: 100%; border-radius: 8px; border: 2px solid #333; }}
    table {{ width: 100%; border-collapse: collapse; margin-top: 8px; }}
    td {{ padding: 8px 12px; border-bottom: 1px solid #333; }}
    td:first-child {{ color: #aaa; width: 180px; }}
    .badge {{ display: inline-block; padding: 3px 10px; border-radius: 12px;
              font-size: 13px; font-weight: bold; }}
    .btn {{ margin-top: 14px; padding: 12px 24px; font-size: 15px; cursor: pointer;
            background: #4CAF50; color: #fff; border: none; border-radius: 6px; }}
    .btn:hover {{ background: #45a049; }}
    #result {{ margin-top: 12px; font-size: 15px; font-weight: bold; min-height: 22px; }}
    label {{ font-size: 13px; color: #aaa; }}
    input[type=text] {{ background: #2b2b2b; border: 1px solid #444; color: #e0e0e0;
                        padding: 6px 10px; border-radius: 4px; width: 160px; }}
  </style>
</head>
<body>
  <div class="card">
    <h1>🏠 ESP32-CAM — Contrôle d'accès</h1>
    <table>
      <tr><td>Moteur IA</td><td>OpenCV LBPH</td></tr>
      <tr><td>État modèle</td>
          <td><span class="badge" style="background:{status_color}22;color:{status_color}">{status_label}</span></td></tr>
      <tr><td>Identités connues</td><td>{faces_str}</td></tr>
      <tr><td>Seuil distance</td><td>{CONFIDENCE_THRESHOLD:.0f} (plus bas = plus strict)</td></tr>
      <tr><td>Alertes Gmail</td><td>{"Activé → " + GMAIL_RECEIVER if GMAIL_ENABLED else "Désactivé"}</td></tr>
    </table>
  </div>

  <div class="card">
    <b>📷 Flux vidéo ESP32-CAM (port 81)</b>
    <br><br>
    <label>IP ESP32 :
      <input type="text" id="esp-ip" value="{esp32_ip}">
    </label>
    <button class="btn" style="margin-left:8px;padding:8px 16px;font-size:13px"
            onclick="updateStream()">Mettre à jour</button>
    <br><br>
    <img id="stream-img" class="stream"
         src="http://{esp32_ip}:81/stream"
         onerror="this.alt='ESP32 inaccessible sur {esp32_ip}:81'"
         alt="Flux vidéo">
  </div>

  <div class="card">
    <b>🔍 Test reconnaissance manuelle</b>
    <p style="color:#aaa;font-size:13px;margin-top:6px">
      Déclenche une capture depuis l'ESP32 et l'analyse immédiatement.</p>
    <br>
    <button class="btn" onclick="testRecognition()">Tester maintenant</button>
    <div id="result"></div>
  </div>

  <script>
    function updateStream() {{
      const ip = document.getElementById('esp-ip').value.trim();
      document.getElementById('stream-img').src = 'http://' + ip + ':81/stream';
    }}

    function testRecognition() {{
      const ip = document.getElementById('esp-ip').value.trim();
      const r  = document.getElementById('result');
      r.style.color = '#aaa';
      r.innerText = '⏳ Capture et analyse en cours...';
      fetch('/test_recognize?ip=' + encodeURIComponent(ip))
        .then(res => res.json())
        .then(data => {{
          if (data.error) {{
            r.style.color = '#f44336';
            r.innerText = '❌ Erreur : ' + data.error;
          }} else if (data.recognized) {{
            r.style.color = '#4CAF50';
            r.innerText = '✅ Reconnu — Bonjour ' + data.name +
                          ' (confiance : ' + Math.round(data.confidence * 100) + '%)';
          }} else {{
            r.style.color = '#f44336';
            r.innerText = '❌ Non reconnu : ' + (data.message || 'Inconnu') +
                          ' (confiance : ' + Math.round((data.confidence || 0) * 100) + '%)';
          }}
        }})
        .catch(err => {{
          r.style.color = '#f44336';
          r.innerText = '❌ Erreur réseau : ' + err;
        }});
    }}
  </script>
</body>
</html>"""


# ─── Point d'entrée ───────────────────────────────────────────────────────────
if __name__ == "__main__":
    log.info("=" * 60)
    log.info("  Serveur Reconnaissance Faciale — OpenCV LBPH")
    log.info("=" * 60)

    load_known_faces()

    if not model_trained:
        log.warning("⚠️  MODE DÉMO ACTIF — tout le monde peut entrer !")
        log.warning(f"    Ajoutez des photos dans '{KNOWN_FACES_DIR}/' et redémarrez.")
    else:
        log.info(f"✅ Modèle prêt — {len(known_face_names)} identité(s) : {', '.join(known_face_names)}")

    log.info(f"🚀 Serveur démarré → http://0.0.0.0:{SERVER_PORT}")
    log.info(f"   Dashboard    → http://localhost:{SERVER_PORT}/")
    log.info(f"   Santé        → http://localhost:{SERVER_PORT}/health")
    log.info(f"   Recharger    → http://localhost:{SERVER_PORT}/reload_faces")

    app.run(host="0.0.0.0", port=SERVER_PORT, debug=False)