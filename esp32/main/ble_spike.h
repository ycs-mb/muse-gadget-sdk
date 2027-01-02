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

// SPIKE ONLY (CGOTCHI-24A), not for merge. See ble_spike.c.
#pragma once

#include <stdbool.h>

// Once NVS is up: takes back the relay-boot flag and adds the commands.
void ble_spike_init(void);
// Whether this start is a relay boot. ble_spike_relay_run() then does the
// window before Wi-Fi is joined, and restarts.
bool ble_spike_relay_boot(void);
void ble_spike_relay_run(void);
// From the keeper's loop: stands still while a window has the radio. True if it did.
bool ble_spike_keeper_park(void);
