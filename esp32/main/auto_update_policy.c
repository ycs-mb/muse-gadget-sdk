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

#include "auto_update_policy.h"

#include <stdio.h>
#include <string.h>

static void copy(char *to, const char *from)
{
    snprintf(to, AU_VERSION_MAX + 1, "%s", from);
}

void au_reset(au_record_t *rec)
{
    memset(rec, 0, sizeof(*rec));
    rec->format = AU_FORMAT;
}

// Ends in its buffer, and safe in a URL.
static bool version_ok(const char *v)
{
    const char *end = memchr(v, '\0', AU_VERSION_MAX + 1);
    return end && strspn(v, "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz.+-_")
                      == (size_t)(end - v);
}

static bool sha_set(const uint8_t *sha)
{
    static const uint8_t none[AU_SHA_LEN];
    return memcmp(sha, none, AU_SHA_LEN) != 0;
}

bool au_valid(const au_record_t *rec)
{
    return rec->format == AU_FORMAT && version_ok(rec->stable) && version_ok(rec->current)
           && version_ok(rec->bad) && version_ok(rec->tried)
           && (rec->stable[0] != '\0') == sha_set(rec->stable_sha)
           && (rec->current[0] != '\0') == sha_set(rec->current_sha)
           && rec->healthy_s <= AU_HEALTHY_S && rec->tries <= AU_MAX_TRIES
           && rec->unreached <= AU_MAX_TRIES && rec->crashes <= AU_MAX_CRASHES
           && rec->rollback <= (rec->stable[0] ? 1 : 0) && rec->rollback_tries <= AU_MAX_TRIES;
}

// The version alone doesn't name a build: the same number can be built twice.
static bool same_image(const char *version, const uint8_t *sha, const char *version2, const uint8_t *sha2)
{
    return strcmp(version, version2) == 0 && memcmp(sha, sha2, AU_SHA_LEN) == 0;
}

static bool on_probation(const au_record_t *rec)
{
    return !same_image(rec->stable, rec->stable_sha, rec->current, rec->current_sha);
}

static void start_rollback(au_record_t *rec, au_runtime_t *rt, const char *bad)
{
    if (!rec->stable[0] || !on_probation(rec) || rec->rollback) return;
    copy(rec->bad, bad);
    rec->rollback = 1;
    rt->tried = false;   // at once, not after the hour
}

void au_boot(au_record_t *rec, au_runtime_t *rt, const char *version, const uint8_t *sha,
             bool crashed, const char *reverted)
{
    memset(rt, 0, sizeof(*rt));

    // The bootloader takes back an image that dies before it gets here.
    bool taken_back = reverted && version_ok(reverted) && strcmp(reverted, version) != 0
                      && strcmp(reverted, rec->stable) != 0 && strcmp(reverted, rec->bad) != 0;
    if (taken_back) copy(rec->bad, reverted);

    if (!same_image(rec->current, rec->current_sha, version, sha)) {
        copy(rec->current, version);
        memcpy(rec->current_sha, sha, AU_SHA_LEN);
        rec->healthy_s = 0;
        rec->crashes = 0;
        rec->rollback = 0;
        // A new release gets its own three tries. Going between stable and the
        // bad one doesn't, or a rollback that keeps being undone never ends.
        if (on_probation(rec) && strcmp(rec->bad, version) != 0) rec->rollback_tries = 0;
    } else if (crashed && !taken_back && on_probation(rec)) {   // else that one's crash
        if (rec->crashes < AU_MAX_CRASHES) rec->crashes++;
        if (rec->crashes >= AU_MAX_CRASHES) start_rollback(rec, rt, version);
    }
    // It put back whatever the other slot held. Unless that is the stable image
    // itself, go on to that one.
    if (taken_back) start_rollback(rec, rt, reverted);
}

// An unknown level may be a nearly empty battery.
static bool powered(const au_inputs_t *in)
{
    return in->usb || in->battery_pct > 50;
}

au_action_t au_tick(au_record_t *rec, au_runtime_t *rt, const au_inputs_t *in, uint32_t dt_s)
{
    rt->uptime_s += dt_s;
    if (rt->uptime_s >= AU_CRASH_WINDOW_S) rec->crashes = 0;

    if (on_probation(rec) && !rec->rollback) {
        if (in->muse) {
            rec->healthy_s += dt_s;
            if (rec->healthy_s >= AU_HEALTHY_S) {
                rec->healthy_s = AU_HEALTHY_S;
                copy(rec->stable, rec->current);
                memcpy(rec->stable_sha, rec->current_sha, AU_SHA_LEN);
                rec->rollback_tries = 0;
            }
        }
        // Once connected, this release is known to work with Muse.
        if (in->wifi && in->muse_unusable && rec->healthy_s == 0) {
            rt->unusable_s += dt_s;
        } else {
            rt->unusable_s = 0;
        }
        if (rt->unusable_s >= AU_UNUSABLE_S) start_rollback(rec, rt, rec->current);
    }

    if (!in->wifi || in->ble || !powered(in)) return AU_NONE;
    bool going_back = rec->rollback && rec->rollback_tries < AU_MAX_TRIES;
    uint32_t period = !going_back && rec->unreached >= AU_MAX_TRIES ? AU_UNREACHED_S : AU_PERIOD_S;
    bool due = !rt->tried || rt->uptime_s - rt->last_try_s >= period;

    if (going_back) {
        // A broken build may never look idle, so only talking holds this back.
        return due && in->quiet ? AU_ROLLBACK : AU_NONE;
    }
    // With no stable release yet, a bad new one would leave nothing to go back to.
    if (!rec->stable[0]) return AU_NONE;
    if (!due || !in->idle || rt->uptime_s < AU_SETTLE_S) return AU_NONE;
    rt->tried = true;
    rt->last_try_s = rt->uptime_s;
    return AU_CHECK;
}

bool au_accept(au_record_t *rec, const char *version)
{
    if (!version_ok(version) || strcmp(rec->bad, version) == 0) return false;
    if (strcmp(rec->tried, version) != 0) {
        copy(rec->tried, version);
        rec->tries = 0;
    }
    if (rec->tries >= AU_MAX_TRIES) return false;
    rec->tries++;
    return true;
}

void au_checked(au_record_t *rec, bool reached)
{
    if (reached) {
        rec->unreached = 0;
    } else if (rec->unreached < AU_MAX_TRIES) {
        rec->unreached++;
    }
}

// Counted when it starts: a download that installs and is then undone must not
// go round for ever.
void au_rollback_started(au_record_t *rec, au_runtime_t *rt)
{
    if (rec->rollback_tries < AU_MAX_TRIES) rec->rollback_tries++;
    rt->tried = true;
    rt->last_try_s = rt->uptime_s;
}

bool au_may_restart(const au_inputs_t *in, bool rollback)
{
    // As above, a build being rolled back may never look idle.
    return (rollback ? in->quiet : in->idle) && !in->ble && powered(in);
}
