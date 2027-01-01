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

"""CGOTCHI-20 listen reply contract.

The Gotchi's Sound page turns spoken replies on and off and only shows the
volume, its keys bring the level up on the screen, and a tap on Muse's reply
pauses it. What the reply's text holds is in test_muse_chat_session.py.
"""

import pathlib
import unittest

MUSE = pathlib.Path(__file__).resolve().parent.parent / "components" / "muse"
GOTCHI = "#ifdef CONFIG_MUSE_BOARD_CHEEKO_GOTCHI\n"


def function(name, signature):
    """The body of a function in a source file."""
    source = (MUSE / name).read_text()
    body = source[source.index(signature + "\n{"):]
    return body[:body.index("\n}\n")]


class ListenReplyContract(unittest.TestCase):
    def test_volume_key_shows_the_level_not_a_caption(self):
        key = function("muse_input.c", "static void volume_key(int dir)")
        # A caption would take the place of the one that's up, or of the reply.
        # Boards without the pop-up still get one.
        gotchi, others = key[key.index(GOTCHI):].split("#else")
        self.assertIn("muse_state_note_volume_key();", gotchi)
        self.assertNotIn("set_caption", gotchi)
        self.assertIn('muse_state_set_caption("VOLUME %d", v);', others)
        self.assertIn("muse_state_volume_key_secs()", function("muse_volume_ui.c", "void muse_volume_ui_tick(void)"))
        # Ahead of the menu's early return: the keys work there too.
        frame = function("muse_ui.c", "static void frame_tick(lv_timer_t *timer)")
        self.assertLess(frame.index("muse_volume_ui_tick();"), frame.index("if (muse_menu_tick("))

    def test_sound_page(self):
        page = function("muse_settings_ui.c", "static void build_sound_page(lv_obj_t *tile)")
        gotchi = page[page.index(GOTCHI):page.index("#else")]
        self.assertIn('switch_row(list, "Listen reply", muse_settings_speaker_on(), on_speaker_sw)', gotchi)
        self.assertNotIn("slider(", gotchi)
        # The only volume slider is the other boards'.
        self.assertEqual(page.count('slider(list, "Volume"'), 1)
        self.assertGreater(page.index('slider(list, "Volume"'), page.index("#else"))

    def test_tap_on_the_reply_never_locks(self):
        touch = function("muse_ui.c", "static void on_touch_talk(lv_event_t *e)")
        ask = touch.index("if (muse_reply_ui_touch(")
        self.assertLess(ask, touch.index("return;", ask))
        self.assertLess(touch.index("return;", ask), touch.index("muse_input_touch_lock();"))

    def test_press_on_the_reply_never_talks(self):
        # Hold-to-talk begins at 350 ms, and a tap on the reply may be slower than that.
        check = function("muse_ui.c", "static void touch_talk_check(lv_timer_t *t)")
        asks = check.index("bool reply = muse_reply_ui_pressed();")
        self.assertIn("|| reply ||", check)
        self.assertLess(asks, check.index("return;", asks))
        self.assertLess(check.index("return;", asks), check.index("muse_input_touch_talk(true);"))

    def test_touch_on_something_over_the_reply_is_not_its(self):
        covered = function("muse_ui.c", "static bool reply_covered(void)")
        for cover in ("s_image_dsc.data", "muse_menu_is_open()", "!lv_obj_has_flag(s_pair, LV_OBJ_FLAG_HIDDEN)",
                      "lv_tileview_get_tile_active(s_tv) != s_face", "muse_state_recording_locked()"):
            self.assertIn(cover, covered)
        touch = function("muse_ui.c", "static void on_touch_talk(lv_event_t *e)")
        self.assertIn("bool not_its = s_touch_talking || reply_covered();", touch)
        self.assertIn("muse_reply_ui_touch(not_its ? LV_EVENT_PRESS_LOST", touch)

    def test_built_for_the_gotchi_only(self):
        cmake = (MUSE / "CMakeLists.txt").read_text()
        branch = cmake[cmake.index("elseif(CONFIG_MUSE_BOARD_CHEEKO_GOTCHI)"):]
        branch = branch[:branch.index("endif()")]
        for source in ('"muse_reply_ui.c"', '"muse_volume_ui.c"'):
            self.assertIn(source, branch)
            self.assertEqual(cmake.count(source), 1)


if __name__ == "__main__":
    unittest.main()
