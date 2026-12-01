#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

void register_httpd(const QueueHandle_t frame_i, const QueueHandle_t frame_o,
                    const bool return_fb);

/* Rescale YUV422 frames to w x h before encoding (keeps the full field of
 * view). Pass 0, 0 to encode the captured frame as-is. */
void camera_server_set_output_size(int w, int h);
