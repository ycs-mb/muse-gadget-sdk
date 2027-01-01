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

/* An encoder whose packets say which frame they are; the real one is tested by ear. */
#pragma once

#include <stdint.h>

typedef int32_t opus_int32;
typedef struct OpusEncoder OpusEncoder;

#define OPUS_OK 0
#define OPUS_ALLOC_FAIL (-7)
#define OPUS_APPLICATION_VOIP 2048
#define OPUS_SIGNAL_VOICE 3001
#define OPUS_RESET_STATE 4028
#define OPUS_SET_BITRATE(x) 4002, (x)
#define OPUS_SET_COMPLEXITY(x) 4010, (x)
#define OPUS_SET_SIGNAL(x) 4024, (x)
#define OPUS_GET_LOOKAHEAD(x) 4027, (x)

OpusEncoder *opus_encoder_create(opus_int32 rate, int channels, int application, int *error);
int opus_encoder_ctl(OpusEncoder *e, int request, ...);
opus_int32 opus_encode(OpusEncoder *e, const int16_t *pcm, int frames, unsigned char *out, opus_int32 max);
const char *opus_strerror(int error);
