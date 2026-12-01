#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

void register_httpd(const QueueHandle_t frame_i, const QueueHandle_t frame_o,
                    const bool return_fb);

/* JPEG encoder quality for software-encoded raw sensors (GC2145 ...). */
void camera_server_set_jpeg_quality(uint8_t q);

/* Capture-to-stream downscale factor for YUV422 frames (1 = no scaling). */
void camera_server_set_downscale(uint8_t f);
