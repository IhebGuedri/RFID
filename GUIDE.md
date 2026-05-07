# Guide complet — ESP32-CAM + RFID + Servo + Reconnaissance faciale
**Version 2 — Mode serveur Python OpenCV (recommandé)**

---

## Schéma de câblage

### ESP32-CAM AI-Thinker — vue d'ensemble

```
┌──────────────────────────────────────────────────────────────┐
│                    ESP32-CAM AI-Thinker                       │
│                                                              │
│  GPIO 32 ──── PWDN (interne caméra)                         │
│  GPIO  0 ──── XCLK (interne caméra)                         │
│  GPIO 26 ──── SIOD (interne caméra)                         │
│  GPIO 27 ──── SIOC (interne caméra)                         │
│                                                              │
│  GPIO 13 ──── MOSI  ┐                                       │
│  GPIO 12 ──── MISO  │  RC522 RFID                           │
│  GPIO 14 ──── SCK   │                                       │
│  GPIO 15 ──── SDA   │                                       │
│  GPIO  2 ──── RST   ┘                                       │
│                                                              │
│  GPIO  4 ──── Signal ──── Servo SG90 / MG90S                │
│  GND   ──── GND (masse commune servo + RC522)               │
│  3.3V  ──── VCC RC522                                       │
│                                                              │
│  NOTE: Servo VCC → 5V EXTERNE (jamais depuis l'ESP32-CAM !) │
└──────────────────────────────────────────────────────────────┘
```

### RC522 → ESP32-CAM

| Pin RC522 | Pin ESP32-CAM | Couleur conseillé |
|-----------|--------------|-------------------|
| 3.3V      | 3.3V         | Rouge             |
| GND       | GND          | Noir              |
| MOSI      | GPIO 13      | Bleu              |
| MISO      | GPIO 12      | Vert              |
| SCK       | GPIO 14      | Jaune             |
| SDA (SS)  | GPIO 15      | Orange            |
| RST       | GPIO 2       | Violet            |

### Servo → Alimentation externe 5V

```
Alimentation 5V externe
    (+) ──────── Servo VCC (fil rouge)
    (-) ──────── Servo GND (fil marron/noir)
                 Servo Signal (orange/jaune) ─── GPIO 4 ESP32-CAM
                 GND alim ────────────────────── GND ESP32-CAM (masse commune !)
```

> **IMPORTANT** : Ne jamais alimenter le servo depuis la broche 5V ou 3.3V de
> l'ESP32-CAM. Le servo consomme jusqu'à 500 mA et ferait planter le microcontrôleur.

---

## Matériel nécessaire

| Composant         | Modèle recommandé     | Prix approx. |
|-------------------|-----------------------|--------------|
| Microcontrôleur   | ESP32-CAM AI-Thinker  | 5–8 €        |
| Lecteur RFID      | RC522 + carte/badge   | 3–5 €        |
| Servo-moteur      | SG90 ou MG90S (métal) | 2–4 €        |
| Alim. servo       | Adaptateur USB 5V/2A  | 3–5 €        |
| PC (serveur IA)   | Windows / Linux / Mac | (existant)   |

---

## Installation

### 1. Arduino IDE

**Librairies** (Gestionnaire de librairies) :
- `MFRC522` by GithubCommunity
- `ESP32Servo` by Kevin Harrington

**Board** : `AI Thinker ESP32-CAM`
**Package** : `esp32 by Espressif Systems` (v2.x recommandé)

### 2. Serveur Python

```bash
pip install flask opencv-python numpy Pillow
```

### 3. Ajouter vos visages autorisés

```bash
mkdir known_faces
# Copiez des photos nettes, visage bien centré et éclairé :
#   known_faces/iheb.jpg
#   known_faces/alice.jpg
# Plusieurs variantes par personne sont acceptées :
#   known_faces/iheb_2.jpg  →  normalisé en "iheb"
```

---

## Configuration

### `face_recognition_config.h`

```cpp
// Mode serveur Python (recommandé) :
#define FACE_RECOGNITION_MODE FACE_MODE_PYTHON_SERVER

// IP de votre PC sur le réseau WiFi local :
#define FACE_SERVER_IP  "192.168.1.100"   // ← adaptez
```

Pour trouver l'IP de votre PC : `ipconfig` (Windows) ou `ip addr` (Linux/Mac).

### `face_server.py`

Les identifiants sont maintenant lus via variables d'environnement.
Créez un fichier `.env` (non versionne) a partir de l'exemple :

```bash
copy .env.example .env
```

Puis editez `.env` :

```dotenv
GMAIL_SENDER=votre.email@gmail.com
GMAIL_PASSWORD=xxxx xxxx xxxx xxxx
GMAIL_RECEIVER=alerte@email.com
GMAIL_ENABLED=true
ESP32_IP_DEFAULT=192.168.1.11
```

**Créer un mot de passe d'application Google :**
1. Activez la validation en 2 étapes sur votre compte Google
2. Allez sur https://myaccount.google.com/apppasswords
3. Créez un mot de passe "Autre → ESP32-CAM"
4. Copiez les 16 caractères générés

### `esp32cam_door.ino`

Pour eviter d'exposer vos identifiants, utilisez `secrets.h` (non versionne).
Copiez l'exemple et adaptez :

```bash
copy secrets.example.h secrets.h
```

`secrets.h` contient :

```cpp
#define USE_CUSTOM_SECRETS
#define WIFI_SSID "VOTRE_SSID"
#define WIFI_PASSWORD "VOTRE_MOT_DE_PASSE"

const byte AUTHORIZED_UIDS[][4] = {
  {0xAA, 0xBB, 0xCC, 0xDD},
};
const uint8_t NUM_AUTHORIZED = sizeof(AUTHORIZED_UIDS) / sizeof(AUTHORIZED_UIDS[0]);
```

---

## Démarrage

### Sur votre PC (démarrer AVANT de flasher l'ESP32)

```bash
python face_server.py
```

Sortie attendue :
```
✅ Visage chargé : iheb
✅ Visage chargé : alice
Modèle entraîné : 2 image(s), 2 identité(s)
🚀 Serveur démarré → http://0.0.0.0:5000
   Dashboard → http://localhost:5000/
```

### Sur l'ESP32-CAM

1. Flashez via Arduino IDE (bouton IO0 sur GND pendant le flash, puis relâchez)
2. Moniteur Série à 115200 bauds
3. Sortie attendue :
```
✅ Servo initialisé — Porte fermée
✅ RC522 OK (version reg = 0x92)
✅ Caméra JPEG OK — 12345 bytes
✅ WiFi connecté — IP: 192.168.1.11
✅ Système prêt — Scannez une carte RFID !
```

---

## Logique de fonctionnement

```
Scan RFID
    │
    ├─ UID non autorisé ──→ "RFID REFUSÉ" (rien)
    │
    └─ UID autorisé
            │
            ├─ Porte OUVERTE ──→ Fermer (servo 0°)
            │
            └─ Porte FERMÉE ──→ Attente 3 s → Capture
                    │
                    ├─ Visage reconnu ──→ Ouvrir (servo 90°)
                    │
                    └─ Non reconnu
                            │
                            ├─ < 3 tentatives → Réessayer
                            │
                            └─ 3 échecs ──→ Alerte Gmail + photo
```

**Timeout** : si la reconnaissance n'aboutit pas en 10 secondes, l'authentification
RFID expire et il faut rescanner la carte.

---

## API REST de l'ESP32-CAM

| Route           | Description                        | Auth RFID |
|-----------------|------------------------------------|-----------|
| `GET /`         | Interface web caméra               | Non       |
| `GET /status`   | État complet JSON                  | Non       |
| `GET /control`  | Réglages caméra (?var=...&val=...) | Non       |
| `GET /capture`  | Photo JPEG instantanée             | Non       |
| `GET /stream`   | Flux MJPEG (port 81)               | Non       |
| `GET /door_status` | État porte + RFID              | Non       |
| `GET /open_door`   | Ouvrir manuellement            | Oui       |
| `GET /close_door`  | Fermer manuellement            | Oui       |

## API du serveur Python

| Route                  | Description                         |
|------------------------|-------------------------------------|
| `POST /recognize`      | Reconnaissance (corps = JPEG)       |
| `POST /alert`          | Alerte intrus (corps = JPEG)        |
| `GET  /health`         | État du serveur JSON                |
| `GET  /reload_faces`   | Recharger known_faces/ sans redémarrer |
| `GET  /test_recognize` | Test manuel depuis navigateur       |
| `GET  /`               | Dashboard HTML + flux vidéo         |

---

## Dépannage

**RC522 non détecté (`version reg = 0x00 ou 0xFF`) :**
- Vérifiez que vous utilisez 3.3V (pas 5V) pour le RC522
- Vérifiez MOSI=13, MISO=12, SCK=14, SS=15 (et non l'inverse)
- Assurez-vous que la masse est commune entre RC522 et ESP32-CAM

**Servo qui vibre sans tourner :**
- Ajustez les valeurs min/max de `attach()` :
  ```cpp
  doorServo.attach(SERVO_PIN, 500, 2400);  // essayez 544, 2400
  ```
- Vérifiez que le servo est alimenté en 5V externe (pas depuis l'ESP32)

**Caméra échoue à l'initialisation :**
- Alimentation insuffisante : utilisez un câble USB de qualité + 5V/2A minimum
- Vérifiez la nappe caméra (connecteur fragile)
- GPIO 4 partagé avec le flash LED : si le flash est utilisé ailleurs, changez `SERVO_PIN`

**Serveur Python inaccessible depuis l'ESP32 :**
- Vérifiez que `FACE_SERVER_IP` dans `face_recognition_config.h` est l'IP de votre PC
- Vérifiez que `face_server.py` est bien démarré et écoute sur `0.0.0.0:5000`
- Vérifiez que votre pare-feu Windows/Linux n'bloque pas le port 5000 :
  ```
  # Windows (PowerShell admin) :
  netsh advfirewall firewall add rule name="face_server" dir=in action=allow protocol=TCP localport=5000
  # Linux :
  sudo ufw allow 5000
  ```

**Aucun visage détecté par le serveur Python :**
- Photo d'entraînement floue ou trop petite — reprenez une photo nette, lumière correcte
- Visage trop petit dans le cadre — approchez-vous de la caméra
- Consultez `http://localhost:5000/health` pour vérifier que le modèle est entraîné
- Rechargez les visages sans redémarrer : `http://localhost:5000/reload_faces`

**Email Gmail non reçu :**
- Utilisez impérativement un mot de passe d'APPLICATION (pas votre mot de passe Gmail)
- La validation en 2 étapes doit être activée sur le compte expéditeur
- Vérifiez le dossier spam du destinataire

**Calibration du servo :**
```cpp
#define SERVO_OPEN   90   // Angle "ouvert"  — ajustez entre 45 et 180
#define SERVO_CLOSE   0   // Angle "fermé"   — ajustez entre 0 et 90
```

**Trouver l'UID de votre carte RFID :**
Scannez votre carte — l'UID s'affiche dans le moniteur série :
```
🔖 Carte détectée : C3:41:E3:0C
🚫 RFID REFUSÉ
```
Copiez les octets dans `AUTHORIZED_UIDS` :
```cpp
{0xC3, 0x41, 0xE3, 0x0C},
```
