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

"""The talk controls in dictaphone mode: what ends up in a note, and that Muse
never hears of it. With the mode off, everything is as without it.
"""

import re
import unittest

from muse_voice_build import VoiceHarnessTest

PRE_MS = 320    # from before the press
TAIL_MS = 120   # and after the release


class VoiceDictateTest(VoiceHarnessTest):
    FLAGS = ("-DCONFIG_MUSE_DICTAPHONE=1",)

    def note(self, *script: str) -> dict:
        out = self.play("dictate", *script)
        m = re.fullmatch(r"kept=(\d+) dropped=(\d+) ms=(\d+) hatch=(\d+) locked=(\d) idle=(\d) \[(.*)\] \[(.*)\]", out)
        self.assertTrue(m, out)
        self.assertEqual(m[4], "0", "Muse was called")
        self.assertEqual(m[5], "0", "still shown as locked")
        return {"kept": int(m[1]), "dropped": int(m[2]), "ms": int(m[3]), "idle": m[6] == "1",
                "recording": m[7], "after": m[8]}

    def test_held(self) -> None:
        n = self.note("down@20", "up@200")
        self.assertEqual((n["kept"], n["dropped"], n["idle"], n["after"]), (1, 0, True, ""))
        self.assertAlmostEqual(n["ms"], PRE_MS + 180 * 20 + TAIL_MS, delta=40)
        self.assertRegex(n["recording"], r"^REC 4:5\d LEFT - LET GO TO SAVE$")

    def test_locked(self) -> None:
        for stop in (["lock@200"], ["down@200", "up@202"]):
            n = self.note("lock@20", *stop)
            self.assertEqual((n["kept"], n["dropped"], n["idle"]), (1, 0, True))
            self.assertRegex(n["recording"], r"^REC 4:5\d LEFT - TAP SAVE / X CANCEL$")

    def test_five_minutes(self) -> None:
        for start in ("lock@20", "down@20"):
            n = self.note(start)
            self.assertEqual((n["kept"], n["ms"], n["idle"]), (1, 5 * 60 * 1000, True))
            self.assertIn("REC 0:00 LEFT", n["recording"])

    def test_cancel(self) -> None:
        for script in (["cancel@200"], ["lock@200", "cancel@203"]):
            n = self.note("lock@20", *script)
            self.assertEqual((n["kept"], n["dropped"], n["after"]), (0, 1, "CANCELLED, NOT SAVED"))
        self.assertEqual(self.note("down@20", "cancel@60", "up@100")["kept"], 1)   # the X is for locked ones

    def test_too_short(self) -> None:
        self.assertEqual(self.note("down@20", "up@24")["after"], "HOLD LONGER TO RECORD")
        n = self.note("lock@20", "lock@24")
        self.assertEqual((n["kept"], n["dropped"], n["after"]), (0, 1, "TOO SHORT, NOT SAVED"))

    def test_the_microphone_fails(self) -> None:
        for start in ("lock@20", "down@20"):
            n = self.note(start, "deaf@200")
            self.assertEqual((n["kept"], n["idle"], n["after"]), (1, True, "ONLY PART OF THE NOTE WAS SAVED"))

    def test_nowhere_to_keep_it(self) -> None:
        n = self.note("nowhere", "down@20", "up@200")
        self.assertEqual((n["kept"], n["dropped"], n["after"]), (0, 0, "NO PLACE FOR NOTES"))

    def test_one_after_another(self) -> None:
        self.assertEqual(self.note("down@20", "up@100", "lock@200", "lock@300", "down@400", "up@500")["kept"], 3)

    def test_asking_muse_is_as_before(self) -> None:
        self.assertEqual(self.play("down@20", "up@100"), "begun=1 sent=1 cancelled=0 locked=0 kept=0 idle=1")
        self.assertEqual(self.play("lock@20"), "begun=1 sent=1 cancelled=0 locked=0 kept=0 idle=1")


if __name__ == "__main__":
    unittest.main()
