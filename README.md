# Guide complet — ESP32-CAM + RFID + Servo + Reconnaissance faciale
**Version 2 — Mode serveur Python OpenCV (recommandé)**

---

## Schema de cablage

### ESP32-CAM AI-Thinker — vue d'ensemble

```
┌──────────────────────────────────────────────────────────────┐
│                    ESP32-CAM AI-Thinker                       │
│                                                              │
│  GPIO 32 ──── PWDN (interne camera)                         │
│  GPIO  0 ──── XCLK (interne camera)                         │
│  GPIO 26 ──── SIOD (interne camera)                         │
│  GPIO 27 ──── SIOC (interne camera)                         │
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

| Pin RC522 | Pin ESP32-CAM | Couleur conseille |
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
> l'ESP32-CAM. Le servo consomme jusqu'a 500 mA et ferait planter le microcontroleur.

---

## Materiel necessaire

| Composant         | Modele recommande     | Prix approx. |
|-------------------|-----------------------|--------------|
| Microcontroleur   | ESP32-CAM AI-Thinker  | 5–8 EUR      |
| Lecteur RFID      | RC522 + carte/badge   | 3–5 EUR      |
| Servo-moteur      | SG90 ou MG90S (metal) | 2–4 EUR      |
| Alim. servo       | Adaptateur USB 5V/2A  | 3–5 EUR      |
| PC (serveur IA)   | Windows / Linux / Mac | (existant)   |

---

## Installation

### 1. Arduino IDE

**Librairies** (Gestionnaire de librairies) :
- `MFRC522` by GithubCommunity
- `ESP32Servo` by Kevin Harrington

**Board** : `AI Thinker ESP32-CAM`
**Package** : `esp32 by Espressif Systems` (v2.x recommande)

### 2. Serveur Python

```bash
pip install flask opencv-python numpy Pillow
```

### 3. Ajouter vos visages autorises

```bash
mkdir known_faces
# Copiez des photos nettes, visage bien centre et eclaire :
#   known_faces/iheb.jpg
#   known_faces/alice.jpg
# Plusieurs variantes par personne sont acceptees :
#   known_faces/iheb_2.jpg  →  normalise en "iheb"
```

---

## Configuration

### `face_recognition_config.h`

```cpp
// Mode serveur Python (recommande) :
#define FACE_RECOGNITION_MODE FACE_MODE_PYTHON_SERVER

// IP de votre PC sur le reseau WiFi local :
#define FACE_SERVER_IP  "192.168.1.100"   // ← adaptez
```

Pour trouver l'IP de votre PC : `ipconfig` (Windows) ou `ip addr` (Linux/Mac).

### `face_server.py`

Les identifiants sont maintenant lus via variables d'environnement.
Creez un fichier `.env` (non versionne) a partir de l'exemple :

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

**Creer un mot de passe d'application Google :**
1. Activez la validation en 2 etapes sur votre compte Google
2. Allez sur https://myaccount.google.com/apppasswords
3. Creez un mot de passe "Autre → ESP32-CAM"
4. Copiez les 16 caracteres generes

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

## Demarrage

### Sur votre PC (demarrer AVANT de flasher l'ESP32)

```bash
python face_server.py
```

Sortie attendue :
```
✅ Visage charge : iheb
✅ Visage charge : alice
Modele entraine : 2 image(s), 2 identite(s)
🚀 Serveur demarre → http://0.0.0.0:5000
   Dashboard → http://localhost:5000/
```

### Sur l'ESP32-CAM

1. Flashez via Arduino IDE (bouton IO0 sur GND pendant le flash, puis relachez)
2. Moniteur Serie a 115200 bauds
3. Sortie attendue :
```
✅ Servo initialise — Porte fermee
✅ RC522 OK (version reg = 0x92)
✅ Camera JPEG OK — 12345 bytes
✅ WiFi connecte — IP: 192.168.1.11
✅ Systeme pret — Scannez une carte RFID !
```

---

## Logique de fonctionnement

```
Scan RFID
    │
    ├─ UID non autorise ──→ "RFID REFUSE" (rien)
    │
    └─ UID autorise
            │
            ├─ Porte OUVERTE ──→ Fermer (servo 0 deg)
            │
            └─ Porte FERMEE ──→ Attente 3 s → Capture
                    │
                    ├─ Visage reconnu ──→ Ouvrir (servo 90 deg)
                    │
                    └─ Non reconnu
                            │
                            ├─ < 3 tentatives → Reessayer
                            │
                            └─ 3 echecs ──→ Alerte Gmail + photo
```

**Timeout** : si la reconnaissance n'aboutit pas en 10 secondes, l'authentification
RFID expire et il faut rescanner la carte.

---

## API REST de l'ESP32-CAM

| Route           | Description                        | Auth RFID |
|-----------------|------------------------------------|-----------|
| `GET /`         | Interface web camera               | Non       |
| `GET /status`   | Etat complet JSON                  | Non       |
| `GET /control`  | Reglages camera (?var=...&val=...) | Non       |
| `GET /capture`  | Photo JPEG instantanee             | Non       |
| `GET /stream`   | Flux MJPEG (port 81)               | Non       |
| `GET /door_status` | Etat porte + RFID              | Non       |
| `GET /open_door`   | Ouvrir manuellement            | Oui       |
| `GET /close_door`  | Fermer manuellement            | Oui       |

## API du serveur Python

| Route                  | Description                         |
|------------------------|-------------------------------------|
| `POST /recognize`      | Reconnaissance (corps = JPEG)       |
| `POST /alert`          | Alerte intrus (corps = JPEG)        |
| `GET  /health`         | Etat du serveur JSON                |
| `GET  /reload_faces`   | Recharger known_faces/ sans redemarrer |
| `GET  /test_recognize` | Test manuel depuis navigateur       |
| `GET  /`               | Dashboard HTML + flux video         |

---

## Depannage

**RC522 non detecte (`version reg = 0x00 ou 0xFF`) :**
- Verifiez que vous utilisez 3.3V (pas 5V) pour le RC522
- Verifiez MOSI=13, MISO=12, SCK=14, SS=15 (et non l'inverse)
- Assurez-vous que la masse est commune entre RC522 et ESP32-CAM

**Servo qui vibre sans tourner :**
- Ajustez les valeurs min/max de `attach()` :
  ```cpp
  doorServo.attach(SERVO_PIN, 500, 2400);  // essayez 544, 2400
  ```
- Verifiez que le servo est alimente en 5V externe (pas depuis l'ESP32)

**Camera echoue a l'initialisation :**
- Alimentation insuffisante : utilisez un cable USB de qualite + 5V/2A minimum
- Verifiez la nappe camera (connecteur fragile)
- GPIO 4 partage avec le flash LED : si le flash est utilise ailleurs, changez `SERVO_PIN`

**Serveur Python inaccessible depuis l'ESP32 :**
- Verifiez que `FACE_SERVER_IP` dans `face_recognition_config.h` est l'IP de votre PC
- Verifiez que `face_server.py` est bien demarre et ecoute sur `0.0.0.0:5000`
- Verifiez que votre pare-feu Windows/Linux n'bloque pas le port 5000 :
  ```
  # Windows (PowerShell admin) :
  netsh advfirewall firewall add rule name="face_server" dir=in action=allow protocol=TCP localport=5000
  # Linux :
  sudo ufw allow 5000
  ```

**Aucun visage detecte par le serveur Python :**
- Photo d'entrainement floue ou trop petite — reprenez une photo nette, lumiere correcte
- Visage trop petit dans le cadre — approchez-vous de la camera
- Consultez `http://localhost:5000/health` pour verifier que le modele est entraine
- Rechargez les visages sans redemarrer : `http://localhost:5000/reload_faces`

**Email Gmail non recu :**
- Utilisez imperativement un mot de passe d'APPLICATION (pas votre mot de passe Gmail)
- La validation en 2 etapes doit etre activee sur le compte expediteur
- Verifiez le dossier spam du destinataire

**Calibration du servo :**
```cpp
#define SERVO_OPEN   90   // Angle "ouvert"  — ajustez entre 45 et 180
#define SERVO_CLOSE   0   // Angle "ferme"   — ajustez entre 0 et 90
```

**Trouver l'UID de votre carte RFID :**
Scannez votre carte — l'UID s'affiche dans le moniteur serie :
```
🔖 Carte detectee : C3:41:E3:0C
🚫 RFID REFUSE
```
Copiez les octets dans `AUTHORIZED_UIDS` :
```cpp
{0xC3, 0x41, 0xE3, 0x0C},
```
