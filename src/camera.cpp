#include "camera.h"

#include "esp_log.h"
#include "esp_system.h"

static const char *TAG = "camera";
static QueueHandle_t xQueueFrameO = NULL;
static TaskHandle_t cameraTaskHandle = NULL;

volatile bool camera_frame_error = false;

#define FRAME_ERROR_THRESHOLD 10

static void task_process_handler(void *arg) {
  uint32_t n = 0, t_last = 0;
  uint8_t consecutive_null = 0;
  uint32_t last_frame_ms = millis();
  while (true) {
    camera_fb_t *frame = esp_camera_fb_get();
    if (frame) {
      consecutive_null = 0;
      last_frame_ms = millis();
      if (camera_frame_error) {
        camera_frame_error = false;  // frames are back, drop the fault code
        Serial.println("[CAP] frames resumed, capture fault cleared");
      }
      n++;
      if (n % 30 == 0) {
        uint32_t now = micros();
        float fps = (t_last == 0) ? 0.0f : 30.0f * 1e6f / (float)(now - t_last);
        t_last = now;
        Serial.printf("[CAP] fps=%.1f\n", fps);
      }
      xQueueSend(xQueueFrameO, &frame, portMAX_DELAY);
      // xQueueOverwrite(xQueueFrameO, &frame);
    } else {
      consecutive_null++;
#if defined(ESP32_S3_CAM)
      // On the S3 the frame buffers sit in the stream queue until a client
      // consumes them, so "no free buffer" while idle is the normal state and
      // cannot be told apart from a dead sensor here. A camera that fails to
      // come up at all is already reported by cameraInit (3 blinks).
      (void)last_frame_ms;
#else
      if (consecutive_null >= FRAME_ERROR_THRESHOLD) {
        camera_frame_error = true;
      }
#endif
      vTaskDelay(pdMS_TO_TICKS(50)); // avoid tight loop on error
    }
  }
}

void camera_stop() {
  if (cameraTaskHandle != NULL) {
    Serial.println("[CAM] Suspending frame task for OTA...");
    vTaskSuspend(cameraTaskHandle);
    Serial.println("[CAM] Camera task suspended");
  }
}

esp_err_t register_camera(const pixformat_t pixel_fromat,
                          const framesize_t frame_size, const uint8_t fb_count,
                          const QueueHandle_t frame_o, const int vflip,
                          const int hflip, const int d0, const int d1,
                          const int d2, const int d3, const int d4,
                          const int d5, const int d6, const int d7,
                          const int xclk, const int pclk, const int vsync,
                          const int href, const int sda, const int scl,
                          const int pwdn, const int reset) {

#if CONFIG_CAMERA_MODULE_ESP_EYE || CONFIG_CAMERA_MODULE_ESP32_CAM_BOARD
  /* IO13, IO14 is designed for JTAG by default,
   * to use it as generalized input,
   * firstly declair it as pullup input */
  gpio_config_t conf;
  conf.mode = GPIO_MODE_INPUT;
  conf.pull_up_en = GPIO_PULLUP_ENABLE;
  conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
  conf.intr_type = GPIO_INTR_DISABLE;
  conf.pin_bit_mask = 1LL << 13;
  gpio_config(&conf);
  conf.pin_bit_mask = 1LL << 14;
  gpio_config(&conf);
#endif

  camera_config_t config;
  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer = LEDC_TIMER_0;
  config.pin_d0 = d0;
  config.pin_d1 = d1;
  config.pin_d2 = d2;
  config.pin_d3 = d3;
  config.pin_d4 = d4;
  config.pin_d5 = d5;
  config.pin_d6 = d6;
  config.pin_d7 = d7;
  config.pin_xclk = xclk;
  config.pin_pclk = pclk;
  config.pin_vsync = vsync;
  config.pin_href = href;
  config.pin_sccb_sda = sda;
  config.pin_sccb_scl = scl;
  config.pin_pwdn = pwdn;
  config.pin_reset = reset;

  config.xclk_freq_hz = XCLK_FREQ_HZ;
  config.pixel_format = pixel_fromat;
  config.frame_size = frame_size;
  config.jpeg_quality = JPEG_QUALITY;
  config.fb_count = fb_count;
  config.fb_location = CAMERA_FB_IN_PSRAM;
  config.grab_mode = CAMERA_GRAB_WHEN_EMPTY;


#if CONFIG_IDF_TARGET_ESP32S3
  config.fb_count = 2;
#endif
#if defined(ESP32_S3_CAM)
  pinMode(13, INPUT_PULLUP);
  pinMode(14, INPUT_PULLUP);
#endif

  // camera init
  esp_err_t err = esp_camera_init(&config);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Camera init failed with error 0x%x", err);
    return err;
  }

  sensor_t *s = esp_camera_sensor_get();
  if (s == NULL) {
    ESP_LOGE(TAG, "Camera sensor not found");
    return ESP_ERR_CAMERA_NOT_DETECTED;
  }

  s->set_hmirror(s, settingsGetCameraHorizontalMirror());
  s->set_vflip(s, settingsGetCameraVerticalFlip());
  s->set_brightness(s, settingsGetCameraBrightness());
  s->set_saturation(s, settingsGetCameraSaturation());
  s->set_sharpness(s, settingsGetCameraSharpness());
  s->set_contrast(s, settingsGetCameraContrast());

#if defined(ESP32_S3_CAM)
  // The stored image tuning targets the OV3660 and gives a green cast on the
  // GC2145 used by the ESP32-S3 CAM, so keep it neutral and let AWB settle.
  if (s->id.PID == 0x2145) {
    s->set_brightness(s, 0);
    s->set_contrast(s, 0);
    s->set_saturation(s, 0);
    s->set_sharpness(s, 0);
    s->set_whitebal(s, 1);
    s->set_awb_gain(s, 1);
  }
#endif

  xQueueFrameO = frame_o;
  // The capture task only grabs frames, but 1 KB is too tight once it logs.
  xTaskCreatePinnedToCore(task_process_handler, TAG, 3 * 1024, NULL, 5,
                          &cameraTaskHandle, 1);
  return ESP_OK;
}
