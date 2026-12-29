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

/* Feeds sense-pin readings to boards/cheeko_gotchi_battery.h: one a line, in mV. */
#include <stdio.h>

#include "boards/cheeko_gotchi_battery.h"

int main(void)
{
    int filtered = 0, sense;
    while (scanf("%d", &sense) == 1) {
        muse_power_t p = { .battery_pct = -1 };
        gotchi_battery_update(&filtered, sense, &p);
        printf("%d %d\n", p.battery_pct, p.battery_mv);
    }
    return 0;
}
