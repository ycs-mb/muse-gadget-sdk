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

#include <assert.h>
#include <string.h>

#include "auto_update_policy.h"

static const uint8_t SHA1[32] = { 1 }, SHA2[32] = { 2 };

static au_record_t rec;
static au_runtime_t rt;
static au_inputs_t in;

// A charged, idle, online Gotchi.
static const char *s_reverted;   // what the bootloader gave up on

static void boot(const char *version, const uint8_t *sha, bool crashed)
{
    au_boot(&rec, &rt, version, sha, crashed, s_reverted);
    in = (au_inputs_t){ .wifi = true, .muse = true, .idle = true, .quiet = true,
                        .usb = false, .battery_pct = 80 };
}

// Runs `secs` seconds, returning the first action.
static au_action_t run(uint32_t secs)
{
    for (uint32_t t = 0; t < secs; t += 10) {
        au_action_t a = au_tick(&rec, &rt, &in, 10);
        if (a != AU_NONE) return a;
    }
    return AU_NONE;
}

// Lets `secs` seconds pass, whatever is due.
static void elapse(uint32_t secs)
{
    for (uint32_t t = 0; t < secs; t += 10) au_tick(&rec, &rt, &in, 10);
}

static void fresh(void)
{
    memset(&rec, 0, sizeof(rec));
}

// 1.0 has been healthy for a day, then 2.0 is installed and boots.
static void updated(void)
{
    fresh();
    boot("999.1.0", SHA1, false);
    while (strcmp(rec.stable, "999.1.0") != 0) elapse(3600);
    assert(au_accept(&rec, "999.2.0"));
    boot("999.2.0", SHA2, false);
}

static void test_hourly_check_and_gates(void)
{
    fresh();
    boot("999.1.0", SHA1, false);
    assert(run(110) == AU_NONE);          // settles first
    assert(run(20) == AU_CHECK);
    assert(run(3500) == AU_NONE);         // then hourly
    assert(run(200) == AU_CHECK);

    au_inputs_t good = in;
    in.idle = false;
    assert(run(8000) == AU_NONE);
    in = good; in.wifi = false;
    assert(run(8000) == AU_NONE);
    in = good; in.ble = true;
    assert(run(8000) == AU_NONE);
    in = good; in.battery_pct = 50;       // must be above 50
    assert(run(8000) == AU_NONE);
    in.usb = true;                        // plugged in
    assert(run(20) == AU_CHECK);          // overdue: at once
    in = good; in.battery_pct = -1;       // no battery: on a cable
    assert(run(3700) == AU_CHECK);
}

static void test_healthy_for_a_day_becomes_stable(void)
{
    fresh();
    boot("999.1.0", SHA1, false);
    in.muse = false; in.wifi = false;
    elapse(100000);                       // never reached Muse: not healthy
    assert(!rec.stable[0]);
    in.muse = true; in.wifi = true;
    elapse(23 * 3600);
    assert(!rec.stable[0]);
    boot("999.1.0", SHA1, false);         // the day adds up across restarts
    elapse(2 * 3600);
    assert(strcmp(rec.stable, "999.1.0") == 0);
    assert(memcmp(rec.stable_sha, SHA1, 32) == 0);
}

static void test_two_quick_crashes_roll_back(void)
{
    updated();
    boot("999.2.0", SHA2, true);
    assert(!rec.rollback);
    boot("999.2.0", SHA2, true);
    assert(rec.rollback);
    assert(run(10) == AU_ROLLBACK);       // no hourly wait, no settling
    assert(!au_accept(&rec, "999.2.0"));  // and it won't come back by itself
    assert(au_accept(&rec, "999.3.0"));
}

static void test_crashes_far_apart_do_not(void)
{
    updated();
    boot("999.2.0", SHA2, true);
    elapse(700);
    boot("999.2.0", SHA2, true);
    assert(!rec.rollback);
}

static void test_wifi_without_muse_rolls_back(void)
{
    updated();
    in.muse = false;
    in.wifi = false;
    in.idle = false;                      // no hourly checks in the way
    elapse(1000);                         // away from Wi-Fi isn't the build's fault
    assert(!rec.rollback);
    in.wifi = true;
    assert(run(290) == AU_NONE);
    assert(run(20) == AU_ROLLBACK);
}

static void test_muse_dropping_later_does_not(void)
{
    updated();
    elapse(60);
    in.muse = false;
    elapse(1000);
    assert(!rec.rollback);
}

static void test_stable_never_rolls_back(void)
{
    fresh();
    boot("999.1.0", SHA1, false);
    while (!rec.stable[0]) elapse(3600);
    boot("999.1.0", SHA1, true);
    boot("999.1.0", SHA1, true);
    in.muse = false;
    elapse(1000);
    assert(!rec.rollback);
}

static void test_nothing_to_roll_back_to(void)
{
    fresh();
    boot("999.1.0", SHA1, false);
    boot("999.1.0", SHA1, true);
    boot("999.1.0", SHA1, true);
    assert(!rec.rollback);
}

static void test_rollback_tries_three_times_hourly(void)
{
    updated();
    boot("999.2.0", SHA2, true);
    boot("999.2.0", SHA2, true);
    in.quiet = false;
    assert(run(100) == AU_NONE);          // not while talking
    in.quiet = true; in.battery_pct = 20;
    assert(run(100) == AU_NONE);          // nor on a low battery
    in.battery_pct = 80;
    for (int i = 0; i < 3; i++) {
        assert(run(3700) == AU_ROLLBACK);
        au_rollback_started(&rec, &rt);
        assert(run(3500) == AU_NONE || i == 2);
    }
    assert(run(20000) != AU_ROLLBACK);
}

// Muse is down: the bootloader takes each downloaded stable image back, and the
// bad one asks for it again. Three downloads in all, not three each time.
static void test_rollback_does_not_go_round_for_ever(void)
{
    updated();
    int downloads = 0;
    for (int round = 0; round < 6; round++) {
        in.muse = false;
        in.idle = false;
        if (run(400) != AU_ROLLBACK) break;
        au_rollback_started(&rec, &rt);
        downloads++;
        boot("999.1.0", SHA1, false);
        s_reverted = "999.1.0";
        boot("999.2.0", SHA2, false);
        s_reverted = NULL;
    }
    assert(downloads == 3);
}

static void test_rolled_back(void)
{
    updated();
    boot("999.2.0", SHA2, true);
    boot("999.2.0", SHA2, true);
    au_rollback_started(&rec, &rt);
    boot("999.1.0", SHA1, false);
    assert(!rec.rollback);
    assert(!au_accept(&rec, "999.2.0"));
}

static void test_bootloader_revert_blocks_the_version(void)
{
    fresh();
    boot("999.1.0", SHA1, false);
    s_reverted = "999.2.0";               // the new one never ran long enough
    boot("999.1.0", SHA1, false);
    s_reverted = NULL;
    assert(!au_accept(&rec, "999.2.0"));
}

static void test_failed_downloads(void)
{
    fresh();
    for (int i = 0; i < 3; i++) {
        assert(au_accept(&rec, "999.2.0"));
        au_failed(&rec, "999.2.0");
    }
    assert(!au_accept(&rec, "999.2.0"));
    assert(au_accept(&rec, "999.3.0"));
}

int main(void)
{
    test_hourly_check_and_gates();
    test_healthy_for_a_day_becomes_stable();
    test_two_quick_crashes_roll_back();
    test_crashes_far_apart_do_not();
    test_wifi_without_muse_rolls_back();
    test_muse_dropping_later_does_not();
    test_stable_never_rolls_back();
    test_nothing_to_roll_back_to();
    test_rollback_tries_three_times_hourly();
    test_rolled_back();
    test_rollback_does_not_go_round_for_ever();
    test_bootloader_revert_blocks_the_version();
    test_failed_downloads();
    return 0;
}
