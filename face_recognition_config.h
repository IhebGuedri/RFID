#ifndef FACE_RECOGNITION_CONFIG_H
#define FACE_RECOGNITION_CONFIG_H

/*
 * face_recognition_config.h — Configuration reconnaissance faciale
 * ═════════════════════════════════════════════════════════════════
 *
 * DEUX MODES DISPONIBLES :
 * ────────────────────────
 *
 * A) FACE_MODE_LOCAL_ESP32  (ESP-WHO embarqué)
 *    Requiert esp32 board package ≤ 1.0.6 (Arduino IDE 1.x)
 *    Avantage  : fonctionne hors ligne
 *    Inconvénient : précision limitée, enrollment manuel au 1er lancement
 *
 * B) FACE_MODE_PYTHON_SERVER (recommandé)
 *    L'ESP32 envoie la photo au serveur Python face_server.py (OpenCV LBPH)
 *    Avantage  : plus précis, photos pré-enregistrées, alerte Gmail intégrée
 *    Requiert : WiFi + face_server.py en cours d'exécution sur votre PC
 */

#define FACE_MODE_LOCAL_ESP32    1
#define FACE_MODE_PYTHON_SERVER  2

// ── Mode actif ────────────────────────────────────────────────────────────────
// Changez ici pour basculer entre mode local et serveur Python.
#define FACE_RECOGNITION_MODE FACE_MODE_PYTHON_SERVER

// ── Enrollment local (utilisé uniquement en mode FACE_MODE_LOCAL_ESP32) ───────
// Nombre de captures nécessaires pour enregistrer un nouveau visage (1–5).
#define LOCAL_ENROLL_CONFIRM_TIMES 3

// ── Serveur Python face_server.py ─────────────────────────────────────────────
// Remplacez par l'IP de votre PC sur le réseau WiFi (commande : ipconfig / ip addr)
#define FACE_SERVER_IP    "192.168.1.100"   // ← IP de votre PC
#define FACE_SERVER_PORT  5000
#define FACE_SERVER_PATH  "/recognize"

// Seuil de confiance (0.0–1.0) — utilisé côté serveur Python (CONFIDENCE_THRESHOLD)
// Ici pour référence uniquement ; la décision est prise par face_server.py.
#define FACE_CONFIDENCE_THRESHOLD 0.6f

#endif // FACE_RECOGNITION_CONFIG_H
