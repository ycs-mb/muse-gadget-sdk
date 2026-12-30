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

/* Feeds sensor readings to boards/cheeko_gotchi_motion.h: one a line, as the
 * time in ms and the six data bytes in hex. Prints the axes in mg and whether
 * the picture is flipped. */
#include <stdio.h>

#include "boards/cheeko_gotchi_motion.h"

int main(void)
{
    gotchi_flip_t flip = { 0 };
    long long now;
    unsigned b[6];
    while (scanf("%lld %2x%2x%2x%2x%2x%2x", &now, &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) == 7) {
        uint8_t d[6];
        int mg[3];
        for (int i = 0; i < 6; i++) {
            d[i] = (uint8_t)b[i];
        }
        gotchi_motion_decode(d, mg);
        bool flipped = gotchi_flip_update(&flip, mg, now);
        printf("%d %d %d %d\n", mg[0], mg[1], mg[2], flipped);
    }
    return 0;
}
