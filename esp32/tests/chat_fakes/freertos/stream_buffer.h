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

/* A stream buffer used from one thread. */
#pragma once

#include <deque>

#include "freertos/FreeRTOS.h"

struct fake_stream_t {
    std::deque<uint8_t> bytes;
    size_t cap;
};
typedef fake_stream_t *StreamBufferHandle_t;

static inline StreamBufferHandle_t xStreamBufferCreateWithCaps(size_t cap, size_t, uint32_t)
{
    return new fake_stream_t{ {}, cap };
}

static inline size_t xStreamBufferSpacesAvailable(StreamBufferHandle_t s)
{
    return s->cap - s->bytes.size();
}

static inline size_t xStreamBufferSend(StreamBufferHandle_t s, const void *data, size_t n, TickType_t)
{
    size_t room = xStreamBufferSpacesAvailable(s);
    n = n < room ? n : room;
    const uint8_t *p = static_cast<const uint8_t *>(data);
    s->bytes.insert(s->bytes.end(), p, p + n);
    return n;
}

static inline size_t xStreamBufferReceive(StreamBufferHandle_t s, void *out, size_t n, TickType_t)
{
    n = n < s->bytes.size() ? n : s->bytes.size();
    for (size_t i = 0; i < n; i++) {
        static_cast<uint8_t *>(out)[i] = s->bytes.front();
        s->bytes.pop_front();
    }
    return n;
}

static inline void xStreamBufferReset(StreamBufferHandle_t s)
{
    s->bytes.clear();
}
