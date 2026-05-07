/*
 * app_httpd.cpp — Serveur HTTP ESP32-CAM
 * ═══════════════════════════════════════
 * Routes :
 *   GET /            → Interface web caméra (HTML gzip)
 *   GET /status      → État complet JSON (caméra + porte + RFID)
 *   GET /control     → Réglages caméra (?var=...&val=...)
 *   GET /capture     → Photo JPEG instantanée
 *   GET /stream      → Flux MJPEG (port 81)
 *   GET /door_status → État porte + RFID (JSON)
 *   GET /open_door   → Ouverture manuelle (protégée RFID)
 *   GET /close_door  → Fermeture manuelle (protégée RFID)
 */

#include "esp_http_server.h"
#include "esp_timer.h"
#include "esp_camera.h"
#include "img_converters.h"
#include "fb_gfx.h"
#include "driver/ledc.h"
#include "sdkconfig.h"
#include "camera_index.h"
#include "Arduino.h"

#if defined(ARDUINO_ARCH_ESP32) && defined(CONFIG_ARDUHAL_ESP_LOG)
  #include "esp32-hal-log.h"
  #define TAG ""
#else
  #include "esp_log.h"
  static const char* TAG = "camera_httpd";
#endif

// ─── Variables d'état déclarées dans esp32cam_door.ino ───────────────────────
extern bool           rfidAuthenticated;
extern uint32_t       authTimestamp;
extern const uint32_t AUTH_TIMEOUT_MS;
extern char           lastUID[32];
extern bool           doorIsOpen;
extern bool           faceCheckActive;
extern int            faceFailCount;
extern void           openDoor();
extern void           closeDoor();

// ─── Types internes ───────────────────────────────────────────────────────────
typedef struct { httpd_req_t* req; size_t len; } jpg_chunking_t;

#define PART_BOUNDARY "123456789000000000000987654321"
static const char* _STREAM_CONTENT_TYPE =
    "multipart/x-mixed-replace;boundary=" PART_BOUNDARY;
static const char* _STREAM_BOUNDARY = "\r\n--" PART_BOUNDARY "\r\n";
static const char* _STREAM_PART =
    "Content-Type: image/jpeg\r\nContent-Length: %u\r\nX-Timestamp: %d.%06d\r\n\r\n";

// ─── Handles serveurs ─────────────────────────────────────────────────────────
httpd_handle_t stream_httpd = NULL;
httpd_handle_t camera_httpd = NULL;

// ─── Filtre moyenne glissante (fps) ──────────────────────────────────────────
typedef struct {
  size_t size; size_t index; size_t count; int sum; int* values;
} ra_filter_t;
static ra_filter_t ra_filter;

static ra_filter_t* ra_filter_init(ra_filter_t* filter, size_t sample_size) {
  memset(filter, 0, sizeof(ra_filter_t));
  filter->values = (int*)malloc(sample_size * sizeof(int));
  if (!filter->values) return NULL;
  memset(filter->values, 0, sample_size * sizeof(int));
  filter->size = sample_size;
  return filter;
}

static int ra_filter_run(ra_filter_t* filter, int value) {
  if (!filter->values) return value;
  filter->sum -= filter->values[filter->index];
  filter->values[filter->index] = value;
  filter->sum += filter->values[filter->index];
  filter->index = (filter->index + 1) % filter->size;
  if (filter->count < filter->size) filter->count++;
  return filter->sum / filter->count;
}

// ─── Macro : vérifie l'authentification RFID ─────────────────────────────────
// Utilisée pour les routes sensibles (open_door, close_door).
#define REQUIRE_RFID_AUTH(req)                                                \
  do {                                                                        \
    bool _expired = (millis() - authTimestamp) > AUTH_TIMEOUT_MS;            \
    if (!rfidAuthenticated || _expired) {                                     \
      rfidAuthenticated = false;                                              \
      httpd_resp_set_status(req, "401 Unauthorized");                         \
      httpd_resp_set_type(req,   "application/json");                         \
      httpd_resp_set_hdr(req,    "Access-Control-Allow-Origin", "*");         \
      httpd_resp_sendstr(req,                                                 \
        "{\"error\":\"auth_required\","                                       \
        "\"message\":\"Scannez une carte RFID autorisee\"}");                 \
      return ESP_OK;                                                          \
    }                                                                         \
  } while (0)

// ─── Helper : encoder frame en JPEG par chunks ───────────────────────────────
static size_t jpg_encode_stream(void* arg, size_t index, const void* data, size_t len) {
  jpg_chunking_t* j = (jpg_chunking_t*)arg;
  if (!index) j->len = 0;
  if (httpd_resp_send_chunk(j->req, (const char*)data, len) != ESP_OK) return 0;
  j->len += len;
  return len;
}

// =============================================================================
// GET /capture — Photo JPEG instantanée
// (pas protégée RFID : utile pour le serveur Python /test_recognize)
// =============================================================================
static esp_err_t capture_handler(httpd_req_t* req) {
  camera_fb_t* fb  = NULL;
  esp_err_t    res = ESP_OK;
  int64_t fr_start = esp_timer_get_time();

  fb = esp_camera_fb_get();
  if (!fb) { httpd_resp_send_500(req); return ESP_FAIL; }

  httpd_resp_set_type(req, "image/jpeg");
  httpd_resp_set_hdr(req, "Content-Disposition", "inline; filename=capture.jpg");
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  httpd_resp_set_hdr(req, "X-RFID-UID",  lastUID);
  httpd_resp_set_hdr(req, "X-Door-Open", doorIsOpen ? "true" : "false");

  char ts[32];
  snprintf(ts, sizeof(ts), "%ld.%06ld", fb->timestamp.tv_sec, fb->timestamp.tv_usec);
  httpd_resp_set_hdr(req, "X-Timestamp", ts);

  size_t fb_len = 0;
  if (fb->format == PIXFORMAT_JPEG) {
    fb_len = fb->len;
    res    = httpd_resp_send(req, (const char*)fb->buf, fb->len);
  } else {
    jpg_chunking_t jchunk = {req, 0};
    res    = frame2jpg_cb(fb, 80, jpg_encode_stream, &jchunk) ? ESP_OK : ESP_FAIL;
    httpd_resp_send_chunk(req, NULL, 0);
    fb_len = jchunk.len;
  }

  esp_camera_fb_return(fb);
  ESP_LOGI(TAG, "JPG: %uB %ums", (uint32_t)fb_len,
           (uint32_t)((esp_timer_get_time() - fr_start) / 1000));
  return res;
}

// =============================================================================
// GET /stream — Flux MJPEG continu (port 81)
// =============================================================================
static esp_err_t stream_handler(httpd_req_t* req) {
  camera_fb_t* fb     = NULL;
  struct timeval _ts;
  esp_err_t    res    = ESP_OK;
  size_t  _jpg_len    = 0;
  uint8_t* _jpg_buf   = NULL;
  char part_buf[128];

  static int64_t last_frame = 0;
  if (!last_frame) last_frame = esp_timer_get_time();

  res = httpd_resp_set_type(req, _STREAM_CONTENT_TYPE);
  if (res != ESP_OK) return res;
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  httpd_resp_set_hdr(req, "X-Framerate", "60");

  while (true) {
    fb = esp_camera_fb_get();
    if (!fb) { res = ESP_FAIL; break; }

    _ts.tv_sec  = fb->timestamp.tv_sec;
    _ts.tv_usec = fb->timestamp.tv_usec;

    if (fb->format != PIXFORMAT_JPEG) {
      bool ok = frame2jpg(fb, 80, &_jpg_buf, &_jpg_len);
      esp_camera_fb_return(fb); fb = NULL;
      if (!ok) { res = ESP_FAIL; break; }
    } else {
      _jpg_len = fb->len;
      _jpg_buf = fb->buf;
    }

    if (res == ESP_OK)
      res = httpd_resp_send_chunk(req, _STREAM_BOUNDARY, strlen(_STREAM_BOUNDARY));
    if (res == ESP_OK) {
      size_t hlen = snprintf(part_buf, sizeof(part_buf), _STREAM_PART,
                             _jpg_len, _ts.tv_sec, _ts.tv_usec);
      res = httpd_resp_send_chunk(req, part_buf, hlen);
    }
    if (res == ESP_OK)
      res = httpd_resp_send_chunk(req, (const char*)_jpg_buf, _jpg_len);

    if (fb) { esp_camera_fb_return(fb); fb = NULL; _jpg_buf = NULL; }
    else if (_jpg_buf) { free(_jpg_buf); _jpg_buf = NULL; }

    if (res != ESP_OK) break;

    int64_t fr_end    = esp_timer_get_time();
    int64_t frame_time = (fr_end - last_frame) / 1000;
    last_frame = fr_end;
    uint32_t avg = ra_filter_run(&ra_filter, (int)frame_time);
    ESP_LOGI(TAG, "MJPG: %uB %ums (%.1ffps) AVG %ums",
             (uint32_t)_jpg_len, (uint32_t)frame_time,
             1000.0f / (float)frame_time, avg);
  }

  last_frame = 0;
  return res;
}

// =============================================================================
// GET /door_status — État porte + RFID (JSON)
// =============================================================================
static esp_err_t door_status_handler(httpd_req_t* req) {
  char json[320];
  bool     auth      = rfidAuthenticated && ((millis() - authTimestamp) <= AUTH_TIMEOUT_MS);
  int32_t  remaining = auth ? (int32_t)(AUTH_TIMEOUT_MS - (millis() - authTimestamp)) : 0;

  snprintf(json, sizeof(json),
    "{"
    "\"door_open\":%s,"
    "\"rfid_auth\":%s,"
    "\"rfid_uid\":\"%s\","
    "\"rfid_remaining_ms\":%d,"
    "\"face_check_active\":%s,"
    "\"face_fail_count\":%d,"
    "\"max_face_failures\":%d"
    "}",
    doorIsOpen      ? "true" : "false",
    auth            ? "true" : "false",
    lastUID,
    remaining,
    faceCheckActive ? "true" : "false",
    faceFailCount,
    3
  );

  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  return httpd_resp_sendstr(req, json);
}

// =============================================================================
// GET /open_door — Ouverture manuelle (protégée RFID)
// =============================================================================
static esp_err_t open_door_handler(httpd_req_t* req) {
  REQUIRE_RFID_AUTH(req);
  openDoor();
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  return httpd_resp_sendstr(req, "{\"status\":\"door_opened\"}");
}

// =============================================================================
// GET /close_door — Fermeture manuelle (protégée RFID)
// =============================================================================
static esp_err_t close_door_handler(httpd_req_t* req) {
  REQUIRE_RFID_AUTH(req);
  closeDoor();
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  return httpd_resp_sendstr(req, "{\"status\":\"door_closed\"}");
}

// =============================================================================
// GET /status — État complet caméra + porte + RFID (JSON)
// =============================================================================
static esp_err_t status_handler(httpd_req_t* req) {
  static char json_response[1400];
  sensor_t* s = esp_camera_sensor_get();
  if (!s) { httpd_resp_send_500(req); return ESP_FAIL; }

  char* p = json_response;
  *p++ = '{';

  bool    auth      = rfidAuthenticated && ((millis() - authTimestamp) <= AUTH_TIMEOUT_MS);
  int32_t remaining = auth ? (int32_t)(AUTH_TIMEOUT_MS - (millis() - authTimestamp)) : 0;

  p += sprintf(p, "\"rfid_auth\":%s,",         auth            ? "true" : "false");
  p += sprintf(p, "\"rfid_uid\":\"%s\",",       lastUID);
  p += sprintf(p, "\"rfid_remaining_ms\":%d,",  remaining);
  p += sprintf(p, "\"door_open\":%s,",           doorIsOpen      ? "true" : "false");
  p += sprintf(p, "\"face_check_active\":%s,",   faceCheckActive ? "true" : "false");
  p += sprintf(p, "\"face_fail_count\":%d,",     faceFailCount);
  p += sprintf(p, "\"xclk\":%u,",               s->xclk_freq_hz / 1000000);
  p += sprintf(p, "\"pixformat\":%u,",           s->pixformat);
  p += sprintf(p, "\"framesize\":%u,",           s->status.framesize);
  p += sprintf(p, "\"quality\":%u,",             s->status.quality);
  p += sprintf(p, "\"brightness\":%d,",          s->status.brightness);
  p += sprintf(p, "\"contrast\":%d,",            s->status.contrast);
  p += sprintf(p, "\"saturation\":%d,",          s->status.saturation);
  p += sprintf(p, "\"awb\":%u,",                 s->status.awb);
  p += sprintf(p, "\"agc\":%u,",                 s->status.agc);
  p += sprintf(p, "\"aec\":%u,",                 s->status.aec);
  p += sprintf(p, "\"hmirror\":%u,",             s->status.hmirror);
  p += sprintf(p, "\"vflip\":%u,",               s->status.vflip);
  p += sprintf(p, "\"led_intensity\":%d",        -1);
  *p++ = '}';
  *p   = '\0';

  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  return httpd_resp_send(req, json_response, strlen(json_response));
}

// =============================================================================
// GET /control — Réglages caméra (?var=brightness&val=1 etc.)
// =============================================================================
static esp_err_t parse_get(httpd_req_t* req, char** obuf) {
  size_t buf_len = httpd_req_get_url_query_len(req) + 1;
  if (buf_len > 1) {
    char* buf = (char*)malloc(buf_len);
    if (!buf) { httpd_resp_send_500(req); return ESP_FAIL; }
    if (httpd_req_get_url_query_str(req, buf, buf_len) == ESP_OK) {
      *obuf = buf;
      return ESP_OK;
    }
    free(buf);
  }
  httpd_resp_send_404(req);
  return ESP_FAIL;
}

static esp_err_t cmd_handler(httpd_req_t* req) {
  char* buf = NULL;
  char  variable[32], value[32];

  if (parse_get(req, &buf) != ESP_OK) return ESP_FAIL;

  if (httpd_query_key_value(buf, "var", variable, sizeof(variable)) != ESP_OK ||
      httpd_query_key_value(buf, "val", value,    sizeof(value))    != ESP_OK) {
    free(buf);
    httpd_resp_send_404(req);
    return ESP_FAIL;
  }
  free(buf);

  int      val = atoi(value);
  sensor_t* s  = esp_camera_sensor_get();
  int       res = 0;

  if      (!strcmp(variable, "framesize"))  { if (s->pixformat == PIXFORMAT_JPEG) res = s->set_framesize(s, (framesize_t)val); }
  else if (!strcmp(variable, "quality"))    res = s->set_quality(s, val);
  else if (!strcmp(variable, "contrast"))   res = s->set_contrast(s, val);
  else if (!strcmp(variable, "brightness")) res = s->set_brightness(s, val);
  else if (!strcmp(variable, "saturation")) res = s->set_saturation(s, val);
  else if (!strcmp(variable, "awb"))        res = s->set_whitebal(s, val);
  else if (!strcmp(variable, "agc"))        res = s->set_gain_ctrl(s, val);
  else if (!strcmp(variable, "aec"))        res = s->set_exposure_ctrl(s, val);
  else if (!strcmp(variable, "hmirror"))    res = s->set_hmirror(s, val);
  else if (!strcmp(variable, "vflip"))      res = s->set_vflip(s, val);
  else                                      res = -1;

  if (res < 0) return httpd_resp_send_500(req);

  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  return httpd_resp_send(req, NULL, 0);
}

// =============================================================================
// GET / — Interface web principale (HTML gzip selon capteur)
// =============================================================================
static esp_err_t index_handler(httpd_req_t* req) {
  httpd_resp_set_type(req, "text/html");
  httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
  sensor_t* s = esp_camera_sensor_get();
  if (!s) return httpd_resp_send_500(req);

  if      (s->id.PID == OV3660_PID)
    return httpd_resp_send(req, (const char*)index_ov3660_html_gz, index_ov3660_html_gz_len);
  else if (s->id.PID == OV5640_PID)
    return httpd_resp_send(req, (const char*)index_ov5640_html_gz, index_ov5640_html_gz_len);
  else
    return httpd_resp_send(req, (const char*)index_ov2640_html_gz, index_ov2640_html_gz_len);
}

// =============================================================================
// startCameraServer() — Démarrage des deux serveurs HTTP
// =============================================================================
void startCameraServer() {
  ra_filter_init(&ra_filter, 20);

  // ── Serveur principal (port 80) ─────────────────────────────────────────────
  httpd_config_t config      = HTTPD_DEFAULT_CONFIG();
  config.max_uri_handlers    = 16;
  config.stack_size          = 8192;

  httpd_uri_t index_uri       = { "/",            HTTP_GET, index_handler,       NULL };
  httpd_uri_t status_uri      = { "/status",       HTTP_GET, status_handler,      NULL };
  httpd_uri_t cmd_uri         = { "/control",      HTTP_GET, cmd_handler,         NULL };
  httpd_uri_t capture_uri     = { "/capture",      HTTP_GET, capture_handler,     NULL };
  httpd_uri_t door_status_uri = { "/door_status",  HTTP_GET, door_status_handler, NULL };
  httpd_uri_t open_door_uri   = { "/open_door",    HTTP_GET, open_door_handler,   NULL };
  httpd_uri_t close_door_uri  = { "/close_door",   HTTP_GET, close_door_handler,  NULL };

  if (httpd_start(&camera_httpd, &config) == ESP_OK) {
    httpd_register_uri_handler(camera_httpd, &index_uri);
    httpd_register_uri_handler(camera_httpd, &status_uri);
    httpd_register_uri_handler(camera_httpd, &cmd_uri);
    httpd_register_uri_handler(camera_httpd, &capture_uri);
    httpd_register_uri_handler(camera_httpd, &door_status_uri);
    httpd_register_uri_handler(camera_httpd, &open_door_uri);
    httpd_register_uri_handler(camera_httpd, &close_door_uri);
    ESP_LOGI(TAG, "Serveur caméra démarré (port %d)", config.server_port);
  } else {
    ESP_LOGE(TAG, "Échec démarrage serveur caméra");
  }

  // ── Serveur stream MJPEG (port 81) ──────────────────────────────────────────
  config.server_port += 1;
  config.ctrl_port   += 1;

  httpd_uri_t stream_uri = { "/stream", HTTP_GET, stream_handler, NULL };

  if (httpd_start(&stream_httpd, &config) == ESP_OK) {
    httpd_register_uri_handler(stream_httpd, &stream_uri);
    ESP_LOGI(TAG, "Serveur stream démarré (port %d)", config.server_port);
  } else {
    ESP_LOGE(TAG, "Échec démarrage serveur stream");
  }
}
