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

/* The task calls muse_chat_session.cpp makes (tests/muse_chat_session_harness.cpp, which runs its steps itself). */
#pragma once

#include "freertos/FreeRTOS.h"

typedef void *TaskHandle_t;

#define vTaskDelay(ticks) ((void)(ticks))
#define vTaskSuspend(task) ((void)(task))
#define vTaskDeleteWithCaps(task) ((void)(task))
#define xTaskNotifyGive(task) ((void)(task))
#define ulTaskNotifyTake(clear, ticks) ((void)(ticks))
#define xTaskGetCurrentTaskHandle() ((TaskHandle_t)nullptr)
#define xTaskCreatePinnedToCoreWithCaps(fn, name, stack, arg, prio, task, core, caps) ((void)(fn), pdPASS)
