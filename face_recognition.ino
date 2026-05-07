/*
 * face_recognition.ino — Reconnaissance faciale + Alerte Gmail
 * ═════════════════════════════════════════════════════════════
 * Fichier secondaire du sketch (même dossier que esp32cam_door.ino).
 * Arduino IDE compile automatiquement tous les .ino du même dossier.
 *
 * Deux modes disponibles (réglé dans face_recognition_config.h) :
 *   - FACE_MODE_LOCAL_ESP32   : bibliothèques ESP-WHO embarquées (esp32 <2.0)
 *   - FACE_MODE_PYTHON_SERVER : serveur Python face_server.py sur votre PC
 */

#include <HTTPClient.h>
#include "face_recognition_config.h"

// ─── Détection automatique des librairies ESP-WHO locales ────────────────────
// Ces en-têtes ne sont disponibles qu'avec esp32 board package ≤ 1.0.6
#if __has_include("fd_forward.h") && __has_include("fr_forward.h")
  #include "fd_forward.h"
  #include "fr_forward.h"
  #define LOCAL_FACE_LIBS_AVAILABLE 1
#else
  #define LOCAL_FACE_LIBS_AVAILABLE 0
#endif

// ─── Variables déclarées dans esp32cam_door.ino ───────────────────────────────
extern char lastUID[32];

// =============================================================================
// MODE LOCAL ESP32 (librairies ESP-WHO)
// =============================================================================
#if (FACE_RECOGNITION_MODE == FACE_MODE_LOCAL_ESP32) && LOCAL_FACE_LIBS_AVAILABLE

static mtmn_config_t s_mtmn_config    = {0};
static face_id_list  s_id_list        = {0};
static bool          s_local_ready    = false;
static bool          s_face_enrolled  = false;

static void initLocalFaceRecognition() {
  if (s_local_ready) return;

  s_mtmn_config.type                        = FAST;
  s_mtmn_config.min_face                    = 80;
  s_mtmn_config.pyramid                     = 0.707f;
  s_mtmn_config.pyramid_times               = 4;
  s_mtmn_config.p_threshold.score           = 0.6f;
  s_mtmn_config.p_threshold.nms             = 0.7f;
  s_mtmn_config.p_threshold.candidate_number = 20;
  s_mtmn_config.r_threshold.score           = 0.7f;
  s_mtmn_config.r_threshold.nms             = 0.7f;
  s_mtmn_config.r_threshold.candidate_number = 10;
  s_mtmn_config.o_threshold.score           = 0.7f;
  s_mtmn_config.o_threshold.nms             = 0.7f;
  s_mtmn_config.o_threshold.candidate_number = 1;

  face_id_init(&s_id_list, 7, LOCAL_ENROLL_CONFIRM_TIMES);
  s_local_ready = true;

  Serial.println("🧠 Reconnaissance faciale locale ESP32 activée");
  if (!s_face_enrolled) {
    Serial.printf("ℹ️  Enrollment auto : %d captures nécessaires\n", LOCAL_ENROLL_CONFIRM_TIMES);
  }
}

static bool runLocalFaceRecognition(camera_fb_t* fb) {
  initLocalFaceRecognition();

  dl_matrix3du_t* image_matrix = dl_matrix3du_alloc(1, fb->width, fb->height, 3);
  if (!image_matrix) {
    Serial.println("❌ Mémoire insuffisante (image_matrix)");
    return false;
  }

  bool recognized = false;

  if (!fmt2rgb888(fb->buf, fb->len, fb->format, image_matrix->item)) {
    Serial.println("❌ Conversion RGB888 échouée");
    dl_matrix3du_free(image_matrix);
    return false;
  }

  box_array_t* net_boxes = face_detect(image_matrix, &s_mtmn_config);
  if (!net_boxes) {
    Serial.println("❌ Aucun visage détecté dans l'image");
    dl_matrix3du_free(image_matrix);
    return false;
  }

  dl_matrix3du_t* aligned_face = dl_matrix3du_alloc(1, FACE_WIDTH, FACE_HEIGHT, 3);
  if (!aligned_face) {
    Serial.println("❌ Mémoire insuffisante (aligned_face)");
    dl_lib_free(net_boxes->score);
    dl_lib_free(net_boxes->box);
    if (net_boxes->landmark) dl_lib_free(net_boxes->landmark);
    dl_lib_free(net_boxes);
    dl_matrix3du_free(image_matrix);
    return false;
  }

  if (align_face(net_boxes, image_matrix, aligned_face) == ESP_OK) {
    if (!s_face_enrolled) {
      // Phase d'enrollment : le premier visage présenté devient le visage autorisé
      int8_t left = enroll_face(&s_id_list, aligned_face);
      Serial.printf("📝 Enrollment : %d capture(s) restante(s)\n", left);
      if (left == 0) {
        s_face_enrolled = true;
        Serial.println("✅ Enrollment terminé — visage autorisé enregistré !");
      }
      // On laisse entrer pendant l'enrollment (évite des faux refus)
      recognized = true;
    } else {
      int matched_id = recognize_face(&s_id_list, aligned_face);
      recognized = (matched_id >= 0);
      if (recognized) {
        Serial.printf("✅ Visage reconnu localement (ID=%d)\n", matched_id);
      } else {
        Serial.println("❌ Visage non reconnu (mode local)");
      }
    }
  } else {
    Serial.println("❌ Visage détecté mais alignement échoué");
  }

  // Libération mémoire
  dl_matrix3du_free(aligned_face);
  dl_lib_free(net_boxes->score);
  dl_lib_free(net_boxes->box);
  if (net_boxes->landmark) dl_lib_free(net_boxes->landmark);
  dl_lib_free(net_boxes);
  dl_matrix3du_free(image_matrix);

  return recognized;
}

#endif  // LOCAL_FACE_LIBS_AVAILABLE

// =============================================================================
// HELPER : Conversion frame → JPEG + envoi HTTP POST
// =============================================================================
static bool frameToJpegAndPost(camera_fb_t* fb, const String& url,
                                const char* contentType,
                                const char* extraHeaderKey,
                                const char* extraHeaderVal,
                                String& responseOut,
                                int timeoutMs = 8000) {
  uint8_t* jpeg_buf = nullptr;
  size_t   jpeg_len = 0;
  bool     allocated = false;

  if (fb->format == PIXFORMAT_JPEG) {
    jpeg_buf = fb->buf;
    jpeg_len = fb->len;
  } else {
    if (!frame2jpg(fb, 80, &jpeg_buf, &jpeg_len)) {
      Serial.println("❌ Conversion JPEG échouée");
      return false;
    }
    allocated = true;
  }

  Serial.printf("📤 Envoi POST %s — %d bytes\n", url.c_str(), (int)jpeg_len);

  HTTPClient http;
  http.begin(url);
  http.addHeader("Content-Type", contentType);
  if (extraHeaderKey && extraHeaderVal) {
    http.addHeader(extraHeaderKey, extraHeaderVal);
  }
  http.setTimeout(timeoutMs);

  int httpCode = http.POST(jpeg_buf, jpeg_len);

  if (httpCode == 200) {
    responseOut = http.getString();
  } else {
    Serial.printf("❌ Erreur HTTP: %d\n", httpCode);
  }

  http.end();
  if (allocated && jpeg_buf) free(jpeg_buf);

  return (httpCode == 200);
}

// =============================================================================
// performFaceRecognition()
// Capture une image et tente la reconnaissance.
// Retourne true si un visage autorisé est identifié.
// =============================================================================
bool performFaceRecognition() {
  camera_fb_t* fb = esp_camera_fb_get();
  if (!fb) {
    Serial.println("❌ Erreur de capture caméra pour la reconnaissance");
    return false;
  }

#if (FACE_RECOGNITION_MODE == FACE_MODE_LOCAL_ESP32) && LOCAL_FACE_LIBS_AVAILABLE
  // ── Mode local embarqué ─────────────────────────────────────────────────────
  bool result = runLocalFaceRecognition(fb);
  esp_camera_fb_return(fb);
  return result;

#else
  // ── Mode serveur Python (ou fallback si librairies locales manquantes) ───────
  #if (FACE_RECOGNITION_MODE == FACE_MODE_LOCAL_ESP32) && !LOCAL_FACE_LIBS_AVAILABLE
    Serial.println("⚠️  Librairies ESP-WHO non disponibles → fallback serveur Python");
  #endif

  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("❌ WiFi non connecté — reconnaissance impossible");
    esp_camera_fb_return(fb);
    return false;
  }

  String url = "http://";
  url += FACE_SERVER_IP;
  url += ":";
  url += FACE_SERVER_PORT;
  url += FACE_SERVER_PATH;

  String response;
  bool ok = frameToJpegAndPost(fb, url, "image/jpeg", nullptr, nullptr, response, 8000);
  esp_camera_fb_return(fb);

  if (!ok) {
    Serial.println("   → Vérifiez que face_server.py est bien démarré sur votre PC");
    return false;
  }

  Serial.printf("🔍 Réponse serveur: %s\n", response.c_str());

  // Parsing robuste : cherche "recognized" suivi de true (insensible aux espaces)
  // Exemples valides : {"recognized": true} {"recognized":true}
  bool recognized = false;
  int idx = response.indexOf("\"recognized\"");
  if (idx >= 0) {
    // Cherche "true" dans les 20 chars après "recognized"
    String sub = response.substring(idx, idx + 25);
    sub.toLowerCase();
    recognized = (sub.indexOf("true") >= 0);
  }

  if (recognized) {
    Serial.println("✅ Visage autorisé détecté !");
  } else {
    Serial.println("❌ Visage inconnu ou non autorisé");
  }
  return recognized;
#endif
}

// =============================================================================
// captureAndSendAlert()
// Capture une image et l'envoie au serveur Python qui envoie l'email Gmail.
// =============================================================================
void captureAndSendAlert() {
  Serial.println("📸 Capture de l'intrus pour alerte...");

  camera_fb_t* fb = esp_camera_fb_get();
  if (!fb) {
    Serial.println("❌ Erreur capture pour alerte");
    return;
  }

  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("❌ WiFi non connecté — alerte impossible");
    esp_camera_fb_return(fb);
    return;
  }

  String url = "http://";
  url += FACE_SERVER_IP;
  url += ":";
  url += FACE_SERVER_PORT;
  url += "/alert";

  Serial.printf("📧 Envoi alerte à %s ...\n", url.c_str());

  String response;
  bool ok = frameToJpegAndPost(fb, url, "image/jpeg",
                                "X-Alert-UID", lastUID,
                                response, 15000);
  esp_camera_fb_return(fb);

  if (ok) {
    Serial.println("✅ Alerte Gmail envoyée avec succès !");
    Serial.printf("   Réponse: %s\n", response.c_str());
  } else {
    Serial.println("❌ Échec envoi alerte Gmail");
    Serial.printf("   Image récupérable manuellement : http://%s/capture\n",
                  WiFi.localIP().toString().c_str());
  }
}
