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

/*
 * The rules of automatic updates (CGOTCHI-18), with no hardware in them.
 *
 * A release is on probation until it has run healthy for AU_HEALTHY_S in all,
 * counted across restarts in boots that reached Muse; then it is "stable".
 * While on probation two crashes with less than AU_CRASH_WINDOW_S of running
 * between them, or AU_NO_MUSE_S of Wi-Fi in a boot that never reaches Muse,
 * send the device back to the last stable release.
 */

#define AU_VERSION_MAX      32
#define AU_SHA_LEN          32
#define AU_SETTLE_S         120u
#define AU_PERIOD_S         3600u
#define AU_HEALTHY_S        (24u * 3600u)
#define AU_CRASH_WINDOW_S   600u
#define AU_NO_MUSE_S        300u
#define AU_MAX_CRASHES      2
#define AU_MAX_TRIES        3

// Kept in flash. All zero is a valid empty record.
typedef struct {
    char stable[AU_VERSION_MAX + 1];    // last release healthy for a day
    uint8_t stable_sha[AU_SHA_LEN];     // its app's ELF SHA-256
    char current[AU_VERSION_MAX + 1];   // the release healthy_s counts for
    uint32_t healthy_s;
    uint8_t crashes;
    bool rollback;                      // going back to stable
    uint8_t rollback_tries;
    char bad[AU_VERSION_MAX + 1];       // never install this one by itself again
    char failed[AU_VERSION_MAX + 1];
    uint8_t failures;
} au_record_t;

// For this boot only.
typedef struct {
    char version[AU_VERSION_MAX + 1];
    uint8_t sha[AU_SHA_LEN];
    uint32_t uptime_s;
    uint32_t no_muse_s;
    bool muse_seen;
    bool tried;                         // an hourly check or a rollback this boot
    uint32_t last_try_s;
} au_runtime_t;

typedef struct {
    bool wifi;          // has an address
    bool muse;          // the control session is up
    bool quiet;         // not recording, waiting for a reply or speaking
    bool idle;          // quiet, out of Settings and the menu, untouched a while
    bool ble;           // phone setup Bluetooth is on: no memory for an update
    bool usb;           // a computer is on the USB port
    int battery_pct;    // -1: no battery
} au_inputs_t;

typedef enum {
    AU_NONE,
    AU_CHECK,       // install the latest release if au_accept() takes it
    AU_ROLLBACK,    // install exactly the stable release
} au_action_t;

// Each returns or leaves `rec` for the caller to save if it changed.
// `reverted` is the version the bootloader last gave up on, or NULL.
void au_boot(au_record_t *rec, au_runtime_t *rt, const char *version, const uint8_t *sha,
             bool crashed, const char *reverted);
au_action_t au_tick(au_record_t *rec, au_runtime_t *rt, const au_inputs_t *in, uint32_t dt_s);
// Whether an hourly check may install `version`.
bool au_accept(const au_record_t *rec, const char *version);
void au_failed(au_record_t *rec, const char *version);
void au_rollback_started(au_record_t *rec, au_runtime_t *rt);
