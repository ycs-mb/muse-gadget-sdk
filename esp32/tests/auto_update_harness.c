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
    au_reset(&rec);
}

// 1.0 has been connected for a day.
static void stable(void)
{
    fresh();
    boot("999.1.0", SHA1, false);
    elapse(AU_HEALTHY_S);
    assert(strcmp(rec.stable, "999.1.0") == 0 && memcmp(rec.stable_sha, SHA1, 32) == 0);
    boot("999.1.0", SHA1, false);
}

// Then 2.0 is installed and boots.
static void updated(void)
{
    stable();
    assert(au_accept(&rec, "999.2.0"));
    boot("999.2.0", SHA2, false);
    assert(!rec.rollback && rec.healthy_s == 0);
}

static void never_connected(void)
{
    in.muse = false;
    in.idle = false;                      // no hourly checks in the way
}

static void test_hourly_check_and_gates(void)
{
    stable();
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
    in = good; in.battery_pct = -1;       // unknown: could be nearly empty
    assert(run(8000) == AU_NONE);
    in.usb = true;
    assert(run(20) == AU_CHECK);
}

// Otherwise a bad first update would have nothing to go back to.
static void test_no_check_before_a_stable_release(void)
{
    fresh();
    boot("999.1.0", SHA1, false);
    assert(run(AU_HEALTHY_S - 10) == AU_NONE);
    assert(run(10) == AU_CHECK);
}

static void test_connected_for_a_day_becomes_stable(void)
{
    fresh();
    boot("999.1.0", SHA1, false);
    elapse(60);
    in.muse = false;                      // one short connection, then offline
    elapse(3 * AU_HEALTHY_S);
    in.wifi = false;
    elapse(3 * AU_HEALTHY_S);
    assert(!rec.stable[0] && rec.healthy_s == 60);
    in.muse = true; in.wifi = true;
    elapse(23 * 3600);
    assert(!rec.stable[0]);
    boot("999.1.0", SHA1, false);         // the day adds up across restarts
    elapse(3600 - 70);
    assert(!rec.stable[0]);
    elapse(10);
    assert(strcmp(rec.stable, "999.1.0") == 0);
    assert(memcmp(rec.stable_sha, SHA1, 32) == 0);
}

static void test_same_number_another_build(void)
{
    stable();
    boot("999.1.0", SHA2, false);         // not the image that earned it
    assert(rec.healthy_s == 0);
    boot("999.1.0", SHA2, true);
    boot("999.1.0", SHA2, true);
    assert(rec.rollback);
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

static void test_muse_outage_does_not_roll_back(void)
{
    updated();
    never_connected();
    elapse(AU_HEALTHY_S);                 // Wi-Fi, but nothing from Muse
    assert(!rec.rollback);
    boot("999.2.0", SHA2, false);         // nor across restarts
    never_connected();
    elapse(AU_HEALTHY_S);
    assert(!rec.rollback);
    in.idle = true;                       // and a fixed release can still come
    assert(run(10) == AU_CHECK);
}

static void test_unusable_answers_roll_back(void)
{
    updated();
    never_connected();
    in.muse_unusable = true;
    in.wifi = false;
    elapse(1000);                         // away from Wi-Fi isn't the build's fault
    assert(!rec.rollback);
    in.wifi = true;
    assert(run(290) == AU_NONE);
    in.muse_unusable = false;             // an attempt that failed otherwise
    elapse(10);
    in.muse_unusable = true;
    assert(run(290) == AU_NONE);          // has to go on for five minutes
    assert(run(10) == AU_ROLLBACK);
    assert(!au_accept(&rec, "999.2.0"));
}

static void test_a_release_that_has_connected_does_not(void)
{
    updated();
    elapse(60);
    never_connected();
    in.muse_unusable = true;
    elapse(1000);
    assert(!rec.rollback);
    boot("999.2.0", SHA2, false);         // remembered across restarts
    never_connected();
    in.muse_unusable = true;
    elapse(1000);
    assert(!rec.rollback);
}

static void test_stable_never_rolls_back(void)
{
    stable();
    boot("999.1.0", SHA1, true);
    boot("999.1.0", SHA1, true);
    never_connected();
    in.muse_unusable = true;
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
    in.battery_pct = -1;
    assert(run(100) == AU_NONE);          // or an unknown one
    in.battery_pct = 80;
    for (int i = 0; i < 3; i++) {
        assert(run(3700) == AU_ROLLBACK);
        au_rollback_started(&rec, &rt);
        assert(run(3500) == AU_NONE || i == 2);
    }
    assert(run(20000) != AU_ROLLBACK);
}

// Even if the stable image never survives its first moments, so the bootloader
// keeps bringing the bad one back: three downloads in all.
static void test_rollback_does_not_go_round_for_ever(void)
{
    updated();
    boot("999.2.0", SHA2, true);
    boot("999.2.0", SHA2, true);
    int downloads = 0;
    for (int round = 0; round < 6; round++) {
        in.idle = false;
        if (run(400) != AU_ROLLBACK) break;
        au_rollback_started(&rec, &rt);
        downloads++;
        if (round % 2) boot("999.1.0", SHA1, false);
        s_reverted = "999.1.0";
        for (int i = 0; i < 3; i++) boot("999.2.0", SHA2, true);
        s_reverted = NULL;
        assert(rec.rollback);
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

// 3.0 dies before it can do anything, and the bootloader puts back 2.0, which was
// in the other slot but isn't the stable release: go on to the one that is.
static void test_bootloader_revert_goes_on_to_stable(void)
{
    updated();
    elapse(3600);
    s_reverted = "999.3.0";
    boot("999.2.0", SHA2, true);
    assert(rec.crashes == 0);             // 3.0's crash, not this one's
    assert(!au_accept(&rec, "999.3.0"));
    assert(run(10) == AU_ROLLBACK);
    au_rollback_started(&rec, &rt);
    boot("999.2.0", SHA2, false);         // still in the other slot: old news
    assert(rec.rollback && rec.rollback_tries == 1);
    s_reverted = NULL;
    boot("999.1.0", SHA1, false);
    assert(!rec.rollback);
    assert(!au_accept(&rec, "999.3.0"));
}

static void test_bootloader_revert_to_stable_is_enough(void)
{
    stable();
    s_reverted = "999.2.0";
    boot("999.1.0", SHA1, true);
    s_reverted = NULL;
    assert(!rec.rollback);
    assert(!au_accept(&rec, "999.2.0"));
}

static void test_three_downloads_per_version(void)
{
    fresh();
    for (int i = 0; i < 3; i++) assert(au_accept(&rec, "999.2.0"));
    assert(!au_accept(&rec, "999.2.0"));
    assert(au_accept(&rec, "999.3.0"));
    assert(!au_accept(&rec, "999.4.0/../evil"));
}

// No version to count against, so these slow down instead: three hourly, then daily.
static void test_checks_that_reach_no_release(void)
{
    stable();
    assert(run(120) == AU_CHECK);
    au_checked(&rec, false);
    for (int i = 0; i < 2; i++) {
        assert(run(3590) == AU_NONE);
        assert(run(10) == AU_CHECK);
        au_checked(&rec, false);
    }
    for (int i = 0; i < 2; i++) {
        assert(run(AU_UNREACHED_S - 10) == AU_NONE);
        assert(run(10) == AU_CHECK);
        au_checked(&rec, false);
    }
    assert(au_valid(&rec));
    au_checked(&rec, true);               // back to hourly
    assert(run(3600) == AU_CHECK);
}

static void test_restart_guards(void)
{
    stable();
    const au_inputs_t good = in;
    assert(au_may_restart(&in, false));
    in.idle = false;                      // in Settings, or just touched
    assert(!au_may_restart(&in, false));
    assert(au_may_restart(&in, true));    // a broken build may never look idle
    in.quiet = false;
    assert(!au_may_restart(&in, true));   // but is never cut off
    for (int rollback = 0; rollback <= 1; rollback++) {
        in = good; in.ble = true;
        assert(!au_may_restart(&in, rollback));
        in = good; in.battery_pct = 50;
        assert(!au_may_restart(&in, rollback));
        in.battery_pct = -1;
        assert(!au_may_restart(&in, rollback));
        in.usb = true;
        assert(au_may_restart(&in, rollback));
        in = good; in.wifi = false;       // not needed any more
        assert(au_may_restart(&in, rollback));
    }
}

static void test_record_from_flash(void)
{
    fresh();
    assert(au_valid(&rec));
    updated();
    boot("999.2.0", SHA2, true);
    boot("999.2.0", SHA2, true);
    assert(rec.rollback && au_valid(&rec));
    const au_record_t good = rec;
#define BAD(change) do { rec = good; change; assert(!au_valid(&rec)); } while (0)
    BAD(rec.format++);
    BAD(memset(rec.stable, '9', sizeof(rec.stable)));   // no end
    BAD(rec.stable[0] = '/');
    BAD(rec.bad[3] = '\n');
    BAD(rec.tried[0] = (char)0xff);
    BAD(memset(rec.stable_sha, 0, 32));
    BAD(memset(rec.current_sha, 0, 32));
    BAD(rec.stable[0] = '\0');
    BAD(rec.healthy_s = AU_HEALTHY_S + 1);
    BAD(rec.crashes = AU_MAX_CRASHES + 1);
    BAD(rec.rollback = 2);
    BAD(rec.rollback_tries = AU_MAX_TRIES + 1);
    BAD(rec.tries = AU_MAX_TRIES + 1);
    BAD(rec.unreached = AU_MAX_TRIES + 1);
    memset(&rec, 0, sizeof(rec));
    assert(!au_valid(&rec));
    memset(&rec, 0xff, sizeof(rec));
    assert(!au_valid(&rec));
}

int main(void)
{
    test_hourly_check_and_gates();
    test_no_check_before_a_stable_release();
    test_connected_for_a_day_becomes_stable();
    test_same_number_another_build();
    test_two_quick_crashes_roll_back();
    test_crashes_far_apart_do_not();
    test_muse_outage_does_not_roll_back();
    test_unusable_answers_roll_back();
    test_a_release_that_has_connected_does_not();
    test_stable_never_rolls_back();
    test_nothing_to_roll_back_to();
    test_rollback_tries_three_times_hourly();
    test_rollback_does_not_go_round_for_ever();
    test_rolled_back();
    test_bootloader_revert_goes_on_to_stable();
    test_bootloader_revert_to_stable_is_enough();
    test_three_downloads_per_version();
    test_checks_that_reach_no_release();
    test_restart_guards();
    test_record_from_flash();
    return 0;
}
