/*
 * esp32cam_door.ino — Contrôle d'accès ESP32-CAM
 * ═══════════════════════════════════════════════
 * RFID RC522 + Servo + Reconnaissance faciale (serveur Python OpenCV)
 * + Alerte Gmail en cas d'intrusion
 *
 * ─── Connexions RC522 → ESP32-CAM (AI-Thinker) ───────────────────────────────
 *   RC522 3.3V  → 3.3V
 *   RC522 GND   → GND
 *   RC522 MOSI  → GPIO 13
 *   RC522 MISO  → GPIO 12
 *   RC522 SCK   → GPIO 14
 *   RC522 SDA   → GPIO 15  (CS)
 *   RC522 RST   → GPIO  2
 *
 * ─── Connexions Servo → ESP32-CAM (AI-Thinker) ───────────────────────────────
 *   Servo VCC    → 5V EXTERNE  (ne jamais prendre sur l'ESP32-CAM)
 *   Servo GND    → GND commun avec ESP32-CAM
 *   Servo Signal → GPIO 4  (pin LD2 / flash LED — libre si flash non utilisé)
 *
 * ─── Librairies Arduino requises ─────────────────────────────────────────────
 *   - MFRC522   by GithubCommunity
 *   - ESP32Servo by Kevin Harrington
 *
 * ─── Logique principale ──────────────────────────────────────────────────────
 *  1. Scan RFID autorisé   → reconnaissance faciale lancée (délai 3 s)
 *  2. Visage reconnu       → Servo ouvre la porte (SERVO_OPEN°)
 *  3. 3 échecs consécutifs → Photo + alerte Gmail envoyés via face_server.py
 *  4. Scan RFID (porte ouverte) → Servo ferme la porte (SERVO_CLOSE°)
 *  5. Timeout auth (AUTH_TIMEOUT_MS) → reset automatique
 */

#include "esp_camera.h"
#include <WiFi.h>
#include <SPI.h>
#include <MFRC522.h>
#include <ESP32Servo.h>
#include "img_converters.h"
#include "Arduino.h"
#include "face_recognition_config.h"
#if __has_include("secrets.h")
#include "secrets.h"
#endif

// ─── Modèle caméra ────────────────────────────────────────────────────────────
#define CAMERA_MODEL_AI_THINKER
#include "camera_pins.h"

// ─── WiFi ─────────────────────────────────────────────────────────────────────
#ifndef USE_CUSTOM_SECRETS
// ⚠️ Remplacez par vos identifiants WiFi (ou créez secrets.h)
const char* sta_ssid     = "YOUR_WIFI";
const char* sta_password = "YOUR_PASSWORD";
#else
const char* sta_ssid     = WIFI_SSID;
const char* sta_password = WIFI_PASSWORD;
#endif

// ─── Brochage RC522 ───────────────────────────────────────────────────────────
#define RC522_SS_PIN   15   // SDA / CS
#define RC522_RST_PIN   2   // RST
#define RC522_MOSI     13   // MOSI
#define RC522_MISO     12   // MISO
#define RC522_SCK      14   // SCK

// ─── Brochage Servo ───────────────────────────────────────────────────────────
#define SERVO_PIN      4    // GPIO 4 (LD2 / flash LED, libre si flash non utilisé)
#define SERVO_OPEN    90    // Angle porte ouverte  — ajustez selon votre montage
#define SERVO_CLOSE    0    // Angle porte fermée   — ajustez selon votre montage

// ─── Objets RFID & Servo ──────────────────────────────────────────────────────
MFRC522 rfid(RC522_SS_PIN, RC522_RST_PIN);
Servo   doorServo;

// ─── UIDs RFID autorisés ──────────────────────────────────────────────────────
// Ajoutez vos cartes/badges ici (4 octets par entrée) ou via secrets.h.
#ifndef USE_CUSTOM_SECRETS
const byte AUTHORIZED_UIDS[][4] = {
  {0x00, 0x00, 0x00, 0x00},   // ← Exemple (remplacez par votre carte)
};
const uint8_t NUM_AUTHORIZED = sizeof(AUTHORIZED_UIDS) / sizeof(AUTHORIZED_UIDS[0]);
#endif

// ─── Variables d'état globales (accédées aussi par app_httpd.cpp) ─────────────
bool          rfidAuthenticated = false;
uint32_t      authTimestamp     = 0;
bool          doorIsOpen        = false;
bool          faceCheckActive   = false;
int           faceFailCount     = 0;
char          lastUID[32]       = "aucune";

// Timeout = délai attente (3s) + HTTP serveur (8s) × nb tentatives (3) + marge
// 3 + (3+8)×3 + 5 = ~41 s → on prend 45 s pour être confortable
extern const uint32_t AUTH_TIMEOUT_MS = 45000;  // 45 secondes
const int      MAX_FACE_FAILURES = 3;
const uint32_t FACE_WAIT_MS      = 3000;   // délai avant capture (ms)

// ─── Prototypes (définis ici ou dans face_recognition.ino) ───────────────────
void   startCameraServer();         // app_httpd.cpp
bool   checkUID(byte* uid, byte size);
String uidToString(byte* uid, byte size);
void   openDoor();
void   closeDoor();
void   captureAndSendAlert();       // face_recognition.ino
bool   performFaceRecognition();    // face_recognition.ino

// =============================================================================
// SETUP
// =============================================================================
void setup() {
  Serial.begin(115200);
  Serial.setDebugOutput(true);
  delay(3000);
  Serial.println("\n=== ESP32-CAM DOOR SYSTEM ===");

  // ── Init Servo ──────────────────────────────────────────────────────────────
  ESP32PWM::allocateTimer(0);
  doorServo.setPeriodHertz(50);           // Standard servo : 50 Hz
  doorServo.attach(SERVO_PIN, 500, 2400); // Impulsions min/max en µs
  doorServo.write(SERVO_CLOSE);           // Porte fermée au démarrage
  Serial.println("✅ Servo initialisé — Porte fermée");

  // ── Init RC522 (SPI) ────────────────────────────────────────────────────────
  // Note : SPI.begin(SCK, MISO, MOSI, SS)
  SPI.begin(RC522_SCK, RC522_MISO, RC522_MOSI, RC522_SS_PIN);
  rfid.PCD_Init();
  delay(50);
  byte v = rfid.PCD_ReadRegister(MFRC522::VersionReg);
  if (v == 0x00 || v == 0xFF) {
    Serial.println("❌ RC522 non détecté — vérifiez le câblage");
  } else {
    Serial.printf("✅ RC522 OK (version reg = 0x%02X)\n", v);
  }

  // ── Cycle d'alimentation caméra (power-down → wake) ─────────────────────────
  pinMode(PWDN_GPIO_NUM, OUTPUT);
  digitalWrite(PWDN_GPIO_NUM, HIGH);
  delay(500);
  digitalWrite(PWDN_GPIO_NUM, LOW);
  delay(500);

  // ── Configuration caméra ────────────────────────────────────────────────────
  camera_config_t config;
  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer   = LEDC_TIMER_0;
  config.pin_d0 = Y2_GPIO_NUM; config.pin_d1 = Y3_GPIO_NUM;
  config.pin_d2 = Y4_GPIO_NUM; config.pin_d3 = Y5_GPIO_NUM;
  config.pin_d4 = Y6_GPIO_NUM; config.pin_d5 = Y7_GPIO_NUM;
  config.pin_d6 = Y8_GPIO_NUM; config.pin_d7 = Y9_GPIO_NUM;
  config.pin_xclk     = XCLK_GPIO_NUM;
  config.pin_pclk     = PCLK_GPIO_NUM;
  config.pin_vsync    = VSYNC_GPIO_NUM;
  config.pin_href     = HREF_GPIO_NUM;
  config.pin_sscb_sda = SIOD_GPIO_NUM;
  config.pin_sscb_scl = SIOC_GPIO_NUM;
  config.pin_pwdn     = PWDN_GPIO_NUM;
  config.pin_reset    = RESET_GPIO_NUM;
  config.xclk_freq_hz = 20000000;    // 20 MHz
  config.pixel_format = PIXFORMAT_JPEG;

  if (psramFound()) {
    config.frame_size   = FRAMESIZE_UXGA;
    config.jpeg_quality = 10;
    config.fb_count     = 2;
    Serial.println("✅ PSRAM détectée — qualité maximale");
  } else {
    config.frame_size   = FRAMESIZE_SVGA;
    config.jpeg_quality = 12;
    config.fb_count     = 1;
    Serial.println("⚠️  Pas de PSRAM — résolution réduite");
  }

  esp_err_t err = esp_camera_init(&config);
  if (err != ESP_OK) {
    Serial.printf("❌ Camera init failed: 0x%x\n", err);
    while (true) delay(1000);
  }
  Serial.println("✅ Caméra initialisée");

  // Test de capture pour vérifier que la caméra fonctionne
  delay(1000);
  camera_fb_t* fb = esp_camera_fb_get();
  if (!fb) {
    Serial.println("⚠️  Capture JPEG échouée → tentative GRAYSCALE...");
    esp_camera_deinit();
    delay(300);
    config.pixel_format = PIXFORMAT_GRAYSCALE;
    config.frame_size   = FRAMESIZE_QVGA;
    config.fb_count     = 1;
    err = esp_camera_init(&config);
    if (err != ESP_OK) {
      Serial.printf("❌ Fallback caméra échoué: 0x%x\n", err);
      while (true) delay(1000);
    }
    delay(500);
    fb = esp_camera_fb_get();
    if (!fb) {
      Serial.println("❌ Aucune capture — vérifiez nappe & alimentation 5V/2A");
      while (true) delay(1000);
    }
    Serial.printf("✅ Caméra Grayscale OK — %d bytes\n", fb->len);
  } else {
    Serial.printf("✅ Caméra JPEG OK — %d bytes\n", fb->len);
  }
  esp_camera_fb_return(fb);

  // Réglages capteur OV2640 / OV3660
  sensor_t* s = esp_camera_sensor_get();
  if (s->id.PID == OV3660_PID) {
    s->set_vflip(s, 1);
    s->set_brightness(s, 1);
    s->set_saturation(s, -2);
  }
  // Réduire la résolution pour un meilleur framerate (reconnaissance faciale)
  s->set_framesize(s, FRAMESIZE_QVGA);

  // ── Connexion WiFi ──────────────────────────────────────────────────────────
  Serial.printf("Connexion WiFi : %s ...", sta_ssid);
  WiFi.begin(sta_ssid, sta_password);
  uint8_t attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 40) {
    delay(500);
    Serial.print(".");
    attempts++;
  }
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("\n❌ WiFi échoué — vérifiez SSID/mot de passe");
    // Continue sans WiFi (RFID + Servo fonctionneront, pas la reconnaissance)
  } else {
    Serial.printf("\n✅ WiFi connecté — IP: %s\n", WiFi.localIP().toString().c_str());
  }

  // ── Démarrage du serveur HTTP caméra ────────────────────────────────────────
  startCameraServer();

  Serial.printf("🌐 Interface web : http://%s\n", WiFi.localIP().toString().c_str());
  Serial.printf("🌐 Stream vidéo  : http://%s:81/stream\n", WiFi.localIP().toString().c_str());
  Serial.println("══════════════════════════════════════════");
  Serial.println("✅ Système prêt — Scannez une carte RFID !");
  Serial.println("══════════════════════════════════════════");
}

// =============================================================================
// LOOP
// =============================================================================
void loop() {
  static uint32_t waitFaceStart = 0;  // Déclaré ici pour être accessible partout dans loop()

  // ── Expiration du jeton d'authentification ──────────────────────────────────
  if (rfidAuthenticated && (millis() - authTimestamp) > AUTH_TIMEOUT_MS) {
    rfidAuthenticated = false;
    faceCheckActive   = false;
    faceFailCount     = 0;
    Serial.println("⏱️  Authentification expirée — réscannez votre carte");
  }

  // ── Lecture RFID ────────────────────────────────────────────────────────────
  if (rfid.PICC_IsNewCardPresent() && rfid.PICC_ReadCardSerial()) {
    String uid = uidToString(rfid.uid.uidByte, rfid.uid.size);
    Serial.printf("\n🔖 Carte détectée : %s\n", uid.c_str());

    if (checkUID(rfid.uid.uidByte, rfid.uid.size)) {
      uid.toCharArray(lastUID, sizeof(lastUID));

      if (doorIsOpen) {
        // RFID valide + porte ouverte → fermeture
        Serial.println("✅ RFID OK — Fermeture de la porte");
        closeDoor();
        rfidAuthenticated = false;
        faceCheckActive   = false;
        faceFailCount     = 0;
      } else {
        // RFID valide + porte fermée → lancement reconnaisance faciale
        Serial.println("✅ RFID OK — Préparez-vous pour la reconnaissance faciale...");
        rfidAuthenticated = true;
        authTimestamp     = millis();
        faceCheckActive   = true;
        faceFailCount     = 0;
        waitFaceStart     = 0;  // ← Force le redémarrage du compteur 3 s
      }
    } else {
      Serial.println("🚫 RFID REFUSÉ — carte non autorisée");
    }

    rfid.PICC_HaltA();
    rfid.PCD_StopCrypto1();
  }

  // ── Reconnaissance faciale ───────────────────────────────────────────────────

  if (faceCheckActive && !doorIsOpen && rfidAuthenticated) {
    if (waitFaceStart == 0) {
      waitFaceStart = millis();
      Serial.printf("👁️  Placez-vous face à la caméra — capture dans %d secondes...\n",
                    FACE_WAIT_MS / 1000);
    } else if (millis() - waitFaceStart >= FACE_WAIT_MS) {
      Serial.println("📸 Capture en cours !");

      // Vider le tampon caméra pour avoir une image fraîche
      camera_fb_t* stale = esp_camera_fb_get();
      if (stale) esp_camera_fb_return(stale);

      bool faceOk = performFaceRecognition();

      if (faceOk) {
        Serial.println("✅ Visage reconnu — Ouverture de la porte !");
        openDoor();
        faceCheckActive   = false;
        faceFailCount     = 0;
        rfidAuthenticated = false;  // Réinitialise après ouverture réussie
      } else {
        faceFailCount++;
        Serial.printf("❌ Visage non reconnu (%d/%d)\n", faceFailCount, MAX_FACE_FAILURES);
        if (faceFailCount >= MAX_FACE_FAILURES) {
          Serial.println("🚨 ALERTE INTRUSION — envoi Gmail...");
          captureAndSendAlert();
          faceCheckActive   = false;
          rfidAuthenticated = false;
          faceFailCount     = 0;
        } else {
          // Délai de 2 s avant la prochaine tentative pour que l'utilisateur
          // se repositionne et que la caméra se stabilise
          Serial.println("   → Repositionnez-vous, nouvelle tentative dans 2 s...");
          delay(2000);
        }
      }
      waitFaceStart = 0;  // Réinitialise pour le prochain essai
    }
  } else if (!faceCheckActive || doorIsOpen) {
    waitFaceStart = 0;
  }
}

// =============================================================================
// SERVO
// =============================================================================
void openDoor() {
  Serial.println("🔓 Servo → OUVERT");
  doorServo.write(SERVO_OPEN);
  doorIsOpen = true;
  delay(500);
}

void closeDoor() {
  Serial.println("🔒 Servo → FERMÉ");
  doorServo.write(SERVO_CLOSE);
  doorIsOpen = false;
  delay(500);
}

// =============================================================================
// RFID
// =============================================================================
bool checkUID(byte* uid, byte size) {
  if (size != 4) return false;
  for (uint8_t i = 0; i < NUM_AUTHORIZED; i++) {
    bool match = true;
    for (uint8_t j = 0; j < 4; j++) {
      if (uid[j] != AUTHORIZED_UIDS[i][j]) { match = false; break; }
    }
    if (match) return true;
  }
  return false;
}

String uidToString(byte* uid, byte size) {
  String s = "";
  for (byte i = 0; i < size; i++) {
    if (uid[i] < 0x10) s += "0";
    s += String(uid[i], HEX);
    if (i < size - 1) s += ":";
  }
  s.toUpperCase();
  return s;
}
