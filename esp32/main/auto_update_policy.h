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
 * A release is on probation until it has been connected to Muse for
 * AU_HEALTHY_S in all, counted across restarts; then it is "stable". While on
 * probation, two crashes with less than AU_CRASH_WINDOW_S of running between
 * them, or AU_UNUSABLE_S of Muse answering a release that has never got a
 * session out of it, send the device back to the last stable release. That one
 * is downloaded again. What the other app slot holds is never relied on.
 *
 * Muse not answering is an outage, not a bad release. A release that can't reach
 * Muse at all still checks for a newer one.
 */

#define AU_VERSION_MAX      32
#define AU_SHA_LEN          32
#define AU_SETTLE_S         120u
#define AU_PERIOD_S         3600u
#define AU_UNREACHED_S      (24u * 3600u)   // between checks once AU_MAX_TRIES reached no release
#define AU_HEALTHY_S        (24u * 3600u)
#define AU_CRASH_WINDOW_S   600u
#define AU_UNUSABLE_S       300u
#define AU_MAX_CRASHES      2
#define AU_MAX_TRIES        3
#define AU_FORMAT           1u              // of au_record_t: raise it when that changes

// Kept in flash, so checked with au_valid() when read back. The flags are bytes
// because any byte can come back.
typedef struct {
    uint32_t format;
    uint32_t healthy_s;                 // `current` has been connected this long
    char stable[AU_VERSION_MAX + 1];    // last release healthy for a day
    char current[AU_VERSION_MAX + 1];   // the release on the device
    char bad[AU_VERSION_MAX + 1];       // never install this one by itself again
    char tried[AU_VERSION_MAX + 1];     // the release last downloaded by itself
    uint8_t stable_sha[AU_SHA_LEN];     // ELF SHA-256 of its app
    uint8_t current_sha[AU_SHA_LEN];
    uint8_t tries;                      // downloads of `tried`
    uint8_t unreached;                  // checks in a row that got to no release
    uint8_t crashes;
    uint8_t rollback;                   // 1: going back to stable
    uint8_t rollback_tries;
} au_record_t;

// For this boot only.
typedef struct {
    uint32_t uptime_s;
    uint32_t unusable_s;
    uint32_t last_try_s;
    bool tried;                         // an hourly check or a rollback this boot
} au_runtime_t;

typedef struct {
    bool wifi;          // has an address
    bool muse;          // the control session is up
    bool muse_unusable; // Muse answers, but no session comes of it
    bool quiet;         // not recording, waiting for a reply or speaking
    bool idle;          // quiet, out of Settings and the menu, untouched a while
    bool ble;           // phone setup Bluetooth is on: no memory for an update
    bool usb;           // a computer is on the USB port
    int battery_pct;    // -1: unknown
} au_inputs_t;

typedef enum {
    AU_NONE,
    AU_CHECK,       // install the latest release if au_accept() takes it
    AU_ROLLBACK,    // install exactly the stable release
} au_action_t;

// An empty record: nothing known yet.
void au_reset(au_record_t *rec);
// Whether a record read from flash can be used.
bool au_valid(const au_record_t *rec);

// Each of these leaves `rec` for the caller to save if it changed.
// `reverted` is the version the bootloader last gave up on, or NULL.
void au_boot(au_record_t *rec, au_runtime_t *rt, const char *version, const uint8_t *sha,
             bool crashed, const char *reverted);
au_action_t au_tick(au_record_t *rec, au_runtime_t *rt, const au_inputs_t *in, uint32_t dt_s);
// Whether an hourly check may download `version`. Yes uses up one of its tries,
// counted here so that a download that crashes the device counts too.
bool au_accept(au_record_t *rec, const char *version);
// How an hourly check went: whether it got as far as a release's version.
void au_checked(au_record_t *rec, bool reached);
void au_rollback_started(au_record_t *rec, au_runtime_t *rt);
// Whether to restart now into what was installed.
bool au_may_restart(const au_inputs_t *in, bool rollback);
