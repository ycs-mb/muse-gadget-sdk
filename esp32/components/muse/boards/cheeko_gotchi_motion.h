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

#define GOTCHI_TURN_HOLD_MS 500
#define GOTCHI_TURN_MIN_MG 500   /* nearer to flat than 30 degrees, the direction is noise */

/* The edge of the landscape picture that's up; the keys are along the top one. */
typedef enum { GOTCHI_TOP_UP, GOTCHI_BOTTOM_UP, GOTCHI_RIGHT_UP, GOTCHI_LEFT_UP } gotchi_edge_t;

typedef struct {
    gotchi_edge_t up;     /* the way to show the picture */
    gotchi_edge_t next;   /* the one held since since_ms */
    int64_t since_ms, last_ms;
} gotchi_turn_t;

/* The edge within 30 degrees of straight up, or `none`: lying flat, or too near a diagonal. */
static inline gotchi_edge_t gotchi_edge_up(const int mg[3], gotchi_edge_t none)
{
    int x = mg[0], y = mg[1];
    bool sideways = abs(x) > abs(y);
    int up = sideways ? abs(x) : abs(y), across = sideways ? abs(y) : abs(x);
    if (up < GOTCHI_TURN_MIN_MG || across * 1000 > up * 577) {   /* tan 30 */
        return none;
    }
    return sideways ? (x > 0 ? GOTCHI_RIGHT_UP : GOTCHI_LEFT_UP) : (y > 0 ? GOTCHI_TOP_UP : GOTCHI_BOTTOM_UP);
}

/* Takes a reading and returns the edge to show as the top: another one once
 * it has been up for a while, and until then the last. */
static inline gotchi_edge_t gotchi_turn_update(gotchi_turn_t *t, const int mg[3], int64_t now_ms)
{
    gotchi_edge_t edge = gotchi_edge_up(mg, t->up);
    bool gap = now_ms - t->last_ms > GOTCHI_TURN_HOLD_MS;   /* wasn't read: held since when? */
    t->last_ms = now_ms;
    if (edge != t->next || gap) {
        t->next = edge;
        t->since_ms = now_ms;
    } else if (now_ms - t->since_ms >= GOTCHI_TURN_HOLD_MS) {
        t->up = edge;
    }
    return t->up;
}
