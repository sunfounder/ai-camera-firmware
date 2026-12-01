#include "camera_server.h"

#include "camera.h"
#include "esp_http_server.h"
#include "esp_timer.h"
#include "fb_gfx.h"
#include "img_converters.h"
#include "sdkconfig.h"

#include "esp_heap_caps.h"
#include "esp_jpeg_enc.h"

#if defined(ARDUINO_ARCH_ESP32) && defined(CONFIG_ARDUHAL_ESP_LOG)
#include "esp32-hal-log.h"
#define TAG ""
#else
#include "esp_log.h"
static const char *TAG = "camera_server";
#endif

static QueueHandle_t xQueueFrameI = NULL;
static QueueHandle_t xQueueFrameO = NULL;
static bool gReturnFB = true;

static int8_t detection_enabled = 0;
static int8_t recognition_enabled = 0;
static int8_t is_enrolling = 0;

#define PART_BOUNDARY "123456789000000000000987654321"
static const char *_STREAM_CONTENT_TYPE =
    "multipart/x-mixed-replace;boundary=" PART_BOUNDARY;
static const char *_STREAM_BOUNDARY = "\r\n--" PART_BOUNDARY "\r\n";
static const char *_STREAM_PART =
    "Content-Type: image/jpeg\r\nContent-Length: %u\r\nX-Timestamp: "
    "%d.%06d\r\n\r\n";

httpd_handle_t stream_httpd = NULL;
httpd_handle_t mjpg_httpd = NULL;
httpd_handle_t camera_httpd = NULL;

typedef struct {
  httpd_req_t *req;
  size_t len;
} jpg_chunking_t;

static size_t jpg_encode_stream(void *arg, size_t index, const void *data,
                                size_t len) {
  jpg_chunking_t *j = (jpg_chunking_t *)arg;
  if (!index) {
    j->len = 0;
  }
  if (httpd_resp_send_chunk(j->req, (const char *)data, len) != ESP_OK) {
    return 0;
  }
  j->len += len;
  return len;
}

/* ---- esp_new_jpeg encoder for raw sensors such as the GC2145 ---- */
static jpeg_enc_handle_t s_enc = NULL;
static uint8_t *s_jpg = NULL;
static size_t s_jpg_cap = 0;
static int s_enc_w = 0, s_enc_h = 0;
static uint8_t s_jpeg_quality = 60;  // raised/lowered by the board bring-up code
static uint32_t s_n = 0, s_t_last = 0;  // streaming fps diagnostics

static uint8_t *s_scl = NULL;   // downscaled YUV422 buffer
static size_t s_scl_cap = 0;
static int s_out_w = 0, s_out_h = 0;  // 0 = stream the frame as captured

void camera_server_set_output_size(int w, int h) {
  s_out_w = w;
  s_out_h = h;
}

void camera_server_set_jpeg_quality(uint8_t q) {
  if (q < 10) q = 10;
  if (q > 90) q = 90;
  s_jpeg_quality = q;
  if (s_enc) {  // reopen on next frame so the new quality takes effect
    jpeg_enc_close(s_enc);
    s_enc = NULL;
  }
}

static bool ensure_encoder(int w, int h) {
  if (s_enc && s_enc_w == w && s_enc_h == h) {
    return true;
  }
  if (s_enc) {
    jpeg_enc_close(s_enc);
    s_enc = NULL;
  }
  if (!s_jpg) {
    s_jpg_cap = 256 * 1024;
    s_jpg = (uint8_t *)heap_caps_aligned_alloc(16, s_jpg_cap, MALLOC_CAP_SPIRAM);
    if (!s_jpg) {  // boards without PSRAM
      s_jpg = (uint8_t *)heap_caps_aligned_alloc(16, s_jpg_cap, MALLOC_CAP_8BIT);
    }
  }
  if (!s_jpg) {
    return false;
  }
  jpeg_enc_config_t cfg = DEFAULT_JPEG_ENC_CONFIG();
  cfg.width = w;
  cfg.height = h;
#if defined(ESP32_S3_CAM)
  cfg.src_type = JPEG_PIXEL_FORMAT_YCbYCr;  // GC2145 YUV422 (YUYV)
#else
  cfg.src_type = JPEG_PIXEL_FORMAT_RGB565_BE;  // classic ESP32: RGB565 from GC2145
#endif
  cfg.subsampling = JPEG_SUBSAMPLE_420;
  cfg.quality = s_jpeg_quality;
#if defined(ESP32_S3_CAM)
  cfg.task_enable = true;
  cfg.hfm_task_priority = 5;
  cfg.hfm_task_core = 0;  // camera capture task lives on core 1
#else
  cfg.task_enable = false;  // extra encoder task is unstable on the classic ESP32
#endif
  if (jpeg_enc_open(&cfg, &s_enc) != JPEG_ERR_OK) {
    s_enc = NULL;
    return false;
  }
  s_enc_w = w;
  s_enc_h = h;
  ESP_LOGI(TAG, "esp_new_jpeg ready %dx%d", w, h);
  return true;
}

/* Preallocated 16-byte aligned input buffer (reused every frame). */
static uint8_t *s_in = NULL;
static size_t s_in_cap = 0;

static const uint8_t *aligned_input(const uint8_t *in, size_t len) {
  if ((((uintptr_t)in) & 15) == 0) {
    return in;
  }
  if (!s_in || s_in_cap < len) {
    if (s_in) {
      free(s_in);
    }
    s_in_cap = len;
    s_in = (uint8_t *)heap_caps_aligned_alloc(16, s_in_cap, MALLOC_CAP_SPIRAM);
    if (!s_in) {
      s_in = (uint8_t *)heap_caps_aligned_alloc(16, s_in_cap, MALLOC_CAP_8BIT);
    }
  }
  if (!s_in) {
    return NULL;
  }
  memcpy(s_in, in, len);
  return s_in;
}

/* Nearest-neighbour downscale of a YUV422 (YUYV) frame. The GC2145 reports
 * cropped images for smaller sensor windows, so the board captures VGA and
 * reduces the frame here instead. */
static const uint8_t *downscale_yuv422(const camera_fb_t *frame, int *ow,
                                       int *oh, size_t *olen) {
  int w = s_out_w;
  int h = s_out_h;
  *ow = w;
  *oh = h;
  size_t need = (size_t)w * h * 2;
  if (!s_scl || s_scl_cap < need) {
    if (s_scl) {
      free(s_scl);
    }
    s_scl_cap = need;
    s_scl = (uint8_t *)heap_caps_aligned_alloc(16, s_scl_cap, MALLOC_CAP_SPIRAM);
    if (!s_scl) {
      s_scl = (uint8_t *)heap_caps_aligned_alloc(16, s_scl_cap, MALLOC_CAP_8BIT);
    }
  }
  if (!s_scl) {
    return NULL;
  }
  *olen = need;
  const uint8_t *src = frame->buf;
  for (int y = 0; y < h; y++) {
    int sy = (int)((long)y * frame->height / h);
    const uint8_t *srow = src + (size_t)sy * frame->width * 2;
    uint8_t *drow = s_scl + (size_t)y * w * 2;
    // YUYV: Y0 U Y1 V - keep both chroma samples so the colours survive
    for (int x = 0; x < w; x += 2) {
      int sx0 = (int)((long)x * frame->width / w);
      int sx1 = (int)((long)(x + 1) * frame->width / w);
      const uint8_t *p0 = srow + (size_t)(sx0 & ~1) * 2;
      const uint8_t *p1 = srow + (size_t)(sx1 & ~1) * 2;
      drow[x * 2] = p0[0];      // Y0
      drow[x * 2 + 1] = p0[1];  // U
      drow[x * 2 + 2] = p1[2];  // Y1
      drow[x * 2 + 3] = p1[3];  // V
    }
  }
  return s_scl;
}

/* Encodes one non-JPEG frame; returns JPEG length or -1 on failure. */
static int encode_frame(const camera_fb_t *frame, uint8_t **out) {
  const uint8_t *in;
  size_t in_len = frame->len;
  int ew = frame->width, eh = frame->height;
  if (s_out_w > 0 && s_out_h > 0 &&
      (s_out_w != frame->width || s_out_h != frame->height) &&
      frame->format == PIXFORMAT_YUV422) {
    in = downscale_yuv422(frame, &ew, &eh, &in_len);
  } else {
    in = aligned_input(frame->buf, frame->len);
  }
  if (!in) {
    return -1;
  }
  if (!ensure_encoder(ew, eh)) {
    return -1;
  }
  int out_len = 0;
  jpeg_error_t err = jpeg_enc_process(s_enc, in, in_len, s_jpg,
                                      (int)s_jpg_cap, &out_len);
  if (err != JPEG_ERR_OK) {
    return -1;
  }
  *out = s_jpg;
  return out_len;
}

static esp_err_t capture_handler(httpd_req_t *req) {
  camera_fb_t *frame = NULL;
  esp_err_t res = ESP_OK;

  if (xQueueReceive(xQueueFrameI, &frame, portMAX_DELAY)) {
    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Content-Disposition",
                       "inline; filename=capture.jpg");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");

    char ts[32];
    snprintf(ts, 32, "%ld.%06ld", frame->timestamp.tv_sec,
             frame->timestamp.tv_usec);
    httpd_resp_set_hdr(req, "X-Timestamp", (const char *)ts);

    // size_t fb_len = 0;
    if (frame->format == PIXFORMAT_JPEG) {
      // fb_len = frame->len;
      res = httpd_resp_send(req, (const char *)frame->buf, frame->len);
    }
#if defined(ESP32_S3_CAM)
    else {
      uint8_t *jpg = NULL;
      int jpg_len = encode_frame(frame, &jpg);
      if (jpg_len > 0) {
        res = httpd_resp_send(req, (const char *)jpg, jpg_len);
      } else {
        ESP_LOGE(TAG, "JPEG encode failed");
        res = ESP_FAIL;
      }
    }
#else
    else {
      // The prebuilt esp_new_jpeg archive is unstable on the classic ESP32, so
      // keep using esp32-camera's own encoder there.
      jpg_chunking_t jchunk = {req, 0};
      res = frame2jpg_cb(frame, 80, jpg_encode_stream, &jchunk) ? ESP_OK
                                                                : ESP_FAIL;
      httpd_resp_send_chunk(req, NULL, 0);
    }
#endif

    if (xQueueFrameO) {
      xQueueSend(xQueueFrameO, &frame, portMAX_DELAY);
    } else if (gReturnFB) {
      esp_camera_fb_return(frame);
    } else {
      free(frame);
    }
  } else {
    ESP_LOGE(TAG, "Camera capture failed");
    httpd_resp_send_500(req);
    return ESP_FAIL;
  }

  return res;
}

static esp_err_t stream_handler(httpd_req_t *req) {
  camera_fb_t *frame = NULL;
  struct timeval _timestamp;
  esp_err_t res = ESP_OK;
  size_t _jpg_buf_len = 0;
  uint8_t *_jpg_buf = NULL;
  char *part_buf[128];

  res = httpd_resp_set_type(req, _STREAM_CONTENT_TYPE);
  if (res != ESP_OK) {
    return res;
  }

  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  httpd_resp_set_hdr(req, "X-Framerate", "60");

  while (true) {
    if (xQueueReceive(xQueueFrameI, &frame, portMAX_DELAY)) {
      _timestamp.tv_sec = frame->timestamp.tv_sec;
      _timestamp.tv_usec = frame->timestamp.tv_usec;

      if (frame->format == PIXFORMAT_JPEG) {
        _jpg_buf = frame->buf;
        _jpg_buf_len = frame->len;
      }
#if defined(ESP32_S3_CAM)
      else {
        uint8_t *jpg = NULL;
        int t0 = (int)micros();
        int jpg_len = encode_frame(frame, &jpg);
        int enc_us = (int)micros() - t0;
        if (jpg_len <= 0) {
          ESP_LOGE(TAG, "JPEG encode failed");
          res = ESP_FAIL;
        } else {
          _jpg_buf = jpg;
          _jpg_buf_len = (size_t)jpg_len;
          s_n++;
          if (s_n % 30 == 0) {
            uint32_t now = micros();
            float fps = (s_t_last == 0) ? 0.0f : 30.0f * 1e6f / (float)(now - s_t_last);
            s_t_last = now;
            Serial.printf("[STAT] fps=%.1f enc=%dms jpg=%u\n", fps,
                          enc_us / 1000, (unsigned)jpg_len);
          }
        }
      }
#else
      else if (!frame2jpg(frame, 80, &_jpg_buf, &_jpg_buf_len)) {
        // Stable path on the classic ESP32: esp32-camera's own encoder.
        ESP_LOGE(TAG, "JPEG compression failed");
        res = ESP_FAIL;
      }
#endif
    } else {
      res = ESP_FAIL;
    }

    if (res == ESP_OK) {
      res = httpd_resp_send_chunk(req, _STREAM_BOUNDARY,
                                  strlen(_STREAM_BOUNDARY));
    }

    if (res == ESP_OK) {
      size_t hlen = snprintf((char *)part_buf, 128, _STREAM_PART, _jpg_buf_len,
                             _timestamp.tv_sec, _timestamp.tv_usec);
      res = httpd_resp_send_chunk(req, (const char *)part_buf, hlen);
    }

    if (res == ESP_OK) {
      res = httpd_resp_send_chunk(req, (const char *)_jpg_buf, _jpg_buf_len);
    }

#if !defined(ESP32_S3_CAM)
    if (frame->format != PIXFORMAT_JPEG) {
      free(_jpg_buf);
      _jpg_buf = NULL;
    }
#endif

    if (xQueueFrameO) {
      xQueueSend(xQueueFrameO, &frame, portMAX_DELAY);
    } else if (gReturnFB) {
      esp_camera_fb_return(frame);
    } else {
      free(frame);
    }

    if (res != ESP_OK) {
      break;
    }
  }

  return res;
}

void register_httpd(const QueueHandle_t frame_i, const QueueHandle_t frame_o,
                    const bool return_fb) {
  xQueueFrameI = frame_i;
  xQueueFrameO = frame_o;
  gReturnFB = return_fb;

  httpd_config_t config = HTTPD_DEFAULT_CONFIG();
  config.max_uri_handlers = 12;

  httpd_uri_t capture_uri = {.uri = "/capture",
                             .method = HTTP_GET,
                             .handler = capture_handler,
                             .user_ctx = NULL};

  httpd_uri_t mjpg_uri = {.uri = "/mjpg",
                          .method = HTTP_GET,
                          .handler = stream_handler,
                          .user_ctx = NULL};

  config.server_port = 9000;
  config.ctrl_port = 9000;
  ESP_LOGI(TAG, "Starting mjpg server on port: '%d'", config.server_port);
  if (httpd_start(&mjpg_httpd, &config) == ESP_OK) {
    httpd_register_uri_handler(mjpg_httpd, &mjpg_uri);
    httpd_register_uri_handler(mjpg_httpd, &capture_uri);
  }
}
