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

"""CGOTCHI-21: a voice note that went up whole is never sent twice.

Runs muse_voice.c's own loop against a scripted Hatch (muse_voice_harness.c).
`begun` counts the times a note started going up, `kept` the notes still saved
after two minutes.
"""

import unittest

from muse_voice_build import VoiceHarnessTest

NOTE = ("down@20", "up@100")


class VoiceResendTest(VoiceHarnessTest):
    def sends(self, *script: str) -> tuple[int, int]:
        fields = dict(f.split("=") for f in self.play(*script).split())
        return int(fields["begun"]), int(fields["kept"])

    def test_uploaded_note_without_an_ack_is_not_resent(self) -> None:
        self.assertEqual(self.sends(*NOTE, "lost"), (1, 0))

    def test_unfinished_or_refused_note_is_resent(self) -> None:
        self.assertEqual(self.sends(*NOTE, "failed"), (2, 0))

    def test_saved_note_is_resent_only_until_it_is_up(self) -> None:
        self.assertEqual(self.sends(*NOTE, "failed", "lost"), (2, 0))
        self.assertEqual(self.sends(*NOTE, "failed", "failed", "lost"), (3, 0))

    def test_asleep_saved_note_is_resent_only_until_it_is_up(self) -> None:
        self.assertEqual(self.sends(*NOTE, "sleep@200", "failed", "lost"), (2, 0))
        self.assertEqual(self.sends(*NOTE, "sleep@200", "failed", "quiet"), (2, 0))
        self.assertEqual(self.sends(*NOTE, "sleep@200", "failed", "stuck"), (3, 0))

    def test_press_while_waiting_for_the_reply_does_not_resend(self) -> None:
        self.assertEqual(self.sends(*NOTE, "down@200", "up@300", "quiet"), (2, 0))   # the two notes, once each

    def test_press_before_the_note_is_up_keeps_it(self) -> None:
        self.assertEqual(self.sends(*NOTE, "down@200", "up@300", "stuck"), (3, 0))   # the first one twice
        # The same for a saved note on its second try, 15 s later.
        self.assertEqual(self.sends(*NOTE, "down@1000", "up@1100", "failed", "stuck"), (4, 0))


if __name__ == "__main__":
    unittest.main()
