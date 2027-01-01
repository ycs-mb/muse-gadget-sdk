/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#pragma once

#include "freertos/FreeRTOS.h"

typedef int *TaskHandle_t;

#define vTaskDelay(ticks) ((void)(ticks))
#define uxTaskGetStackHighWaterMark(task) 0

uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t ticks);
BaseType_t xTaskNotifyGive(TaskHandle_t task);
BaseType_t xTaskCreatePinnedToCoreWithCaps(void (*body)(void *), const char *name, uint32_t stack, void *arg,
                                           UBaseType_t priority, TaskHandle_t *out, int core, uint32_t caps);
