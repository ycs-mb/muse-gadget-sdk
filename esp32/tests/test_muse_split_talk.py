#!/usr/bin/env python3
# Copyright (c) Meta Platforms, Inc. and affiliates.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""CGOTCHI-17 split-screen talk contract.

Left half tap locks recording up to 30 s (tap again stops and sends); right
half hold stays push-to-talk at the 15 s cap. These checks pin the wiring
between muse_ui (touch zones, corner icons), muse_input (lock event) and
muse_voice (caps, stop events, buffer size), in the style of the other
contract tests.
"""

import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent
MUSE = ROOT / "components" / "muse"


def read(name):
    return (MUSE / name).read_text()


class SplitTalkContract(unittest.TestCase):
    def test_caps(self):
        voice = read("muse_voice.c")
        self.assertRegex(voice, r"#define MAX_SECS 15\b")
        self.assertRegex(voice, r"#define LOCK_MAX_SECS 30\b")
        self.assertIn("locked ? LOCK_MAX_FRAMES : MAX_FRAMES", voice)

    def test_buffer_sized_for_locked(self):
        voice = read("muse_voice.c")
        # The kept-note buffer is allocated for the mode being recorded, in
        # PSRAM, so a 30 s locked note (~960 KB) fits whole.
        self.assertIn("(locked ? LOCK_MAX_FRAMES : MAX_FRAMES) * sizeof(int16_t)", voice)
        self.assertIn("MALLOC_CAP_SPIRAM", voice)

    def test_locked_stop_events(self):
        voice = read("muse_voice.c")
        # Another left tap stops; so does the talk button / right hold, so
        # no single gesture is a trap. Push-to-talk still stops on release.
        self.assertIn("(1u << MUSE_LOCK_TOGGLE) | (1u << MUSE_PTT_DOWN)", voice)
        self.assertIn("(1u << MUSE_PTT_UP)", voice)

    def test_lock_never_starts_asleep(self):
        voice = read("muse_voice.c")
        self.assertIn("ev.type == MUSE_LOCK_TOGGLE && muse_state_asleep()", voice)

    def test_short_locked_note_not_sent(self):
        voice = read("muse_voice.c")
        self.assertIn('"TOO SHORT, NOT SENT"', voice)
        self.assertIn('"HOLD LONGER TO TALK"', voice)

    def test_countdown_caption(self):
        voice = read("muse_voice.c")
        self.assertIn("LOCKED REC %.0fs LEFT - TAP TO SEND", voice)
        self.assertIn("muse_state_set_recording_locked(locked)", voice)
        self.assertIn("muse_state_set_recording_locked(false)", voice)

    def test_input_event(self):
        self.assertIn("MUSE_LOCK_TOGGLE", read("muse_input.h"))
        self.assertIn("void muse_input_touch_lock(void);", read("muse_input.h"))
        self.assertIn("post(MUSE_LOCK_TOGGLE, false)", read("muse_input.c"))

    def test_touch_zones(self):
        ui = read("muse_ui.c")
        # Hold-to-talk only on the right half; left tap toggles the lock.
        self.assertIn("s_touch_start.x < s_w / 2", ui)
        self.assertIn("muse_input_touch_lock();", ui)
        # A swipe or the speaker button must not toggle the lock.
        self.assertIn("moved <= 30 && !on_speaker", ui)
        # On the device, taps lasted over 350 ms, near the old limit of 500.
        self.assertIn("#define TOUCH_LOCK_TAP_MS 1500", ui)

    def test_face_is_the_active_tile_when_built(self):
        ui = read("muse_ui.c")
        # LVGL's active tile is NULL until a scroll, and the zones only work
        # on the face: every build, the one after a turn too, has to set it.
        build = ui[ui.index("static void build_screen(void)\n{"):]
        build = build[:build.index("\n}\n")]
        self.assertLess(build.index("s_settings = lv_tileview_add_tile("),
                        build.index("lv_tileview_set_tile(s_tv, s_face, LV_ANIM_OFF);"))

    def test_waking_tap_does_not_lock(self):
        ui = read("muse_ui.c")
        # The cover only keeps the waking tap from the widgets, not from the
        # input device that the zones watch.
        self.assertIn("s_touch_waking = muse_state_asleep();", ui)
        self.assertIn("LV_EVENT_RELEASED && !s_touch_waking && s_touch_start.x < s_w / 2", ui)

    def test_corner_icons(self):
        ui = read("muse_ui.c")
        self.assertIn("LV_ALIGN_BOTTOM_LEFT", ui)
        self.assertIn("LV_ALIGN_BOTTOM_RIGHT", ui)
        self.assertIn("make_lock(face, 22)", ui)
        self.assertIn("muse_state_recording_locked()", ui)

    def test_gotchi_only(self):
        ui = read("muse_ui.c")
        # Split talk lives inside the gotchi board guard, like touch talk.
        guard = ui.index("#ifdef CONFIG_MUSE_BOARD_CHEEKO_GOTCHI\n/* Touch and hold")
        lock = ui.index("muse_input_touch_lock();")
        self.assertLess(guard, lock)


if __name__ == "__main__":
    unittest.main()
