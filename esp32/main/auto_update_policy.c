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

static bool on_probation(const au_record_t *rec, const au_runtime_t *rt)
{
    return strcmp(rec->stable, rt->version) != 0;
}

static void start_rollback(au_record_t *rec, au_runtime_t *rt)
{
    if (!rec->stable[0] || !on_probation(rec, rt) || rec->rollback) return;
    rec->rollback = true;
    copy(rec->bad, rt->version);
    rt->tried = false;   // at once, not after the hour
}

void au_boot(au_record_t *rec, au_runtime_t *rt, const char *version, const uint8_t *sha,
             bool crashed, const char *reverted)
{
    memset(rt, 0, sizeof(*rt));
    copy(rt->version, version);
    memcpy(rt->sha, sha, AU_SHA_LEN);

    // Not stable's own image: a rollback has to stay able to install it.
    if (reverted && strcmp(reverted, rt->version) != 0 && strcmp(reverted, rec->stable) != 0) {
        copy(rec->bad, reverted);
    }

    if (strcmp(rec->current, rt->version) != 0) {
        copy(rec->current, rt->version);
        rec->healthy_s = 0;
        rec->crashes = 0;
        rec->rollback = false;
        // A new release gets its own three tries. Going between stable and the
        // bad one doesn't, or a rollback that keeps being undone never ends.
        if (on_probation(rec, rt) && strcmp(rec->bad, rt->version) != 0) rec->rollback_tries = 0;
    } else if (crashed && on_probation(rec, rt)) {
        if (rec->crashes < AU_MAX_CRASHES) rec->crashes++;
        if (rec->crashes >= AU_MAX_CRASHES) start_rollback(rec, rt);
    }
}

static bool powered(const au_inputs_t *in)
{
    return in->usb || in->battery_pct < 0 || in->battery_pct > 50;
}

au_action_t au_tick(au_record_t *rec, au_runtime_t *rt, const au_inputs_t *in, uint32_t dt_s)
{
    rt->uptime_s += dt_s;
    if (rt->uptime_s >= AU_CRASH_WINDOW_S) rec->crashes = 0;
    if (in->muse) rt->muse_seen = true;

    if (on_probation(rec, rt) && !rec->rollback) {
        if (!rt->muse_seen) {
            if (in->wifi) rt->no_muse_s += dt_s;
            if (rt->no_muse_s >= AU_NO_MUSE_S) start_rollback(rec, rt);
        } else {
            rec->healthy_s += dt_s;
            if (rec->healthy_s >= AU_HEALTHY_S) {
                copy(rec->stable, rt->version);
                memcpy(rec->stable_sha, rt->sha, AU_SHA_LEN);
                rec->rollback_tries = 0;
            }
        }
    }

    if (!in->wifi || in->ble || !powered(in)) return AU_NONE;
    bool due = !rt->tried || rt->uptime_s - rt->last_try_s >= AU_PERIOD_S;

    if (rec->rollback && rec->rollback_tries < AU_MAX_TRIES) {
        // A broken build may never look idle, so only talking holds this back.
        return due && in->quiet ? AU_ROLLBACK : AU_NONE;
    }
    if (!due || !in->idle || rt->uptime_s < AU_SETTLE_S) return AU_NONE;
    rt->tried = true;
    rt->last_try_s = rt->uptime_s;
    return AU_CHECK;
}

bool au_accept(const au_record_t *rec, const char *version)
{
    if (strcmp(rec->bad, version) == 0) return false;
    return strcmp(rec->failed, version) != 0 || rec->failures < AU_MAX_TRIES;
}

void au_failed(au_record_t *rec, const char *version)
{
    if (strcmp(rec->failed, version) != 0) {
        copy(rec->failed, version);
        rec->failures = 0;
    }
    if (rec->failures < AU_MAX_TRIES) rec->failures++;
}

// Counted when it starts: a download that installs and is then reverted must
// not go round for ever.
void au_rollback_started(au_record_t *rec, au_runtime_t *rt)
{
    if (rec->rollback_tries < AU_MAX_TRIES) rec->rollback_tries++;
    rt->tried = true;
    rt->last_try_s = rt->uptime_s;
}
