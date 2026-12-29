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

#include "muse_state.h"

/*
 * CGotchi V2's battery level. There's no fuel gauge: a 470k/470k divider puts
 * half the pack voltage on an ADC pin. The divider, the 3.0-4.5 V window, the
 * smoothing and the curve are the vendor's (Cgotchi repo, branch
 * store-public-deploy, boards/cheeko-gotchi/battery_peripheral.cpp), so Muse
 * shows the level the stock firmware does.
 */

/* sense_mv is the pin's voltage; *filtered_mv is kept between calls, 0 at first. */
static inline void gotchi_battery_update(int *filtered_mv, int sense_mv, muse_power_t *out)
{
    static const struct {
        int mv, pct;
    } curve[] = { { 3300, 0 },  { 3450, 5 },  { 3550, 10 }, { 3650, 20 }, { 3720, 30 }, { 3770, 40 },
                  { 3810, 50 }, { 3870, 60 }, { 3950, 70 }, { 4050, 85 }, { 4150, 100 } };
    enum { N = sizeof(curve) / sizeof(curve[0]) };

    int mv = sense_mv * 2;
    if (mv < 3000 || mv > 4500) {   /* a floating pin or no pack */
        *filtered_mv = 0;
        out->battery_pct = -1;
        out->battery_mv = 0;
        return;
    }
    /* A slow average, so the level doesn't jump with the speaker's load. */
    mv = *filtered_mv ? (*filtered_mv * 3 + mv + 2) / 4 : mv;
    *filtered_mv = mv;
    out->battery_mv = mv;
    out->battery_pct = mv <= curve[0].mv ? 0 : 100;
    for (size_t i = 1; i < N; i++) {
        if (mv > curve[i - 1].mv && mv <= curve[i].mv) {
            out->battery_pct = curve[i - 1].pct + (mv - curve[i - 1].mv) * (curve[i].pct - curve[i - 1].pct) /
                                                      (curve[i].mv - curve[i - 1].mv);
        }
    }
}
