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

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

/*
 * Which way up the CGotchi is held, from its accelerometer: an SC7A20 or the
 * register-compatible LIS2DH12. The scale and axes are the vendor's (Cgotchi
 * repo, branch store-public-deploy, sc7a20htr.cpp and
 * boards/cheeko-gotchi/sensor_peripheral.cpp).
 */

/* The six bytes from OUT_X_L to mg as the landscape picture sees them: X right,
 * Y up, Z out of the screen. An axis pointing up reads +1000. */
static inline void gotchi_motion_decode(const uint8_t d[6], int mg[3])
{
    int raw[3];
    for (int i = 0; i < 3; i++) {
        raw[i] = (int16_t)(d[2 * i + 1] << 8 | d[2 * i]) >> 4;   /* 12 bits, 1 mg each */
    }
    mg[0] = -raw[1];
    mg[1] = -raw[0];
    mg[2] = -raw[2];
}

#define GOTCHI_FLIP_HOLD_MS 500
#define GOTCHI_FLIP_MIN_MG 500   /* nearer to flat than 30 degrees, the direction is noise */

typedef struct {
    bool flipped;       /* what to show: upside down from the keys-on-top landscape */
    bool turning;       /* held the other way up since since_ms */
    int64_t since_ms;
    int64_t last_ms;
} gotchi_flip_t;

/* Takes a reading and returns whether to show the picture flipped. It turns
 * once the other way up has been held for a while within 30 degrees of
 * upright: on its side or lying flat it keeps the last one. */
static inline bool gotchi_flip_update(gotchi_flip_t *f, const int mg[3], int64_t now_ms)
{
    int up = f->flipped ? mg[1] : -mg[1];   /* how much the other way is up */
    bool turned = up >= GOTCHI_FLIP_MIN_MG && abs(mg[0]) * 1000 <= up * 577;   /* tan 30 */
    bool gap = now_ms - f->last_ms > GOTCHI_FLIP_HOLD_MS;   /* wasn't read: held since when? */
    f->last_ms = now_ms;
    if (!turned || !f->turning || gap) {
        f->turning = turned;
        f->since_ms = now_ms;
    } else if (now_ms - f->since_ms >= GOTCHI_FLIP_HOLD_MS) {
        f->flipped = !f->flipped;
        f->turning = false;
    }
    return f->flipped;
}
