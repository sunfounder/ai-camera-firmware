#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

void register_httpd(const QueueHandle_t frame_i, const QueueHandle_t frame_o,
                    const bool return_fb);

/* JPEG encoder quality for software-encoded raw sensors (GC2145 ...). */
void camera_server_set_jpeg_quality(uint8_t q);

/* Stream size for YUV422 frames: the frame is rescaled to w x h while keeping
 * the full sensor field of view (0, 0 = stream the frame as captured). */
void camera_server_set_output_size(int w, int h);
