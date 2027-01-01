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

#include <stddef.h>

#include "freertos/FreeRTOS.h"

typedef struct fake_stream *StreamBufferHandle_t;

StreamBufferHandle_t xStreamBufferCreateWithCaps(size_t cap, size_t trigger, uint32_t caps);
size_t xStreamBufferSpacesAvailable(StreamBufferHandle_t s);
size_t xStreamBufferSend(StreamBufferHandle_t s, const void *data, size_t n, TickType_t ticks);
size_t xStreamBufferReceive(StreamBufferHandle_t s, void *out, size_t n, TickType_t ticks);
