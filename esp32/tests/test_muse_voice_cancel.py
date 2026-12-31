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

"""CGOTCHI-17 locked recording: the X never sends and tap-to-send never discards.

Compiles the real muse_voice.c against the UI simulator's ESP-IDF shims and
runs its loop on scripted touch events, one 20 ms chunk of audio at a time.
"""

import unittest

from muse_voice_build import VoiceHarnessTest

SENT = "begun=1 sent=1 cancelled=0 locked=0 kept=0 idle=1"
DISCARDED = "begun=1 sent=0 cancelled=1 locked=0 kept=0 idle=1"
NOTHING = "begun=0 sent=0 cancelled=0 locked=0 kept=0 idle=0"


class VoiceCancelTest(VoiceHarnessTest):
    def test_cancel_discards(self) -> None:
        self.assertEqual(self.play("lock@20", "cancel@100"), DISCARDED)
        self.assertEqual(self.play("lock@20", "cancel@22"), DISCARDED)   # before it's long enough to send

    def test_tap_talk_key_and_time_limit_send(self) -> None:
        self.assertEqual(self.play("lock@20", "lock@100"), SENT)
        self.assertEqual(self.play("lock@20", "down@100", "up@102"), SENT)
        self.assertEqual(self.play("lock@20"), SENT)   # 30 s up

    def test_cancel_beats_a_send_it_can_still_stop(self) -> None:
        self.assertEqual(self.play("lock@20", "lock@100", "cancel@100"), DISCARDED)
        self.assertEqual(self.play("lock@20", "cancel@100", "lock@100"), DISCARDED)
        self.assertEqual(self.play("lock@20", "lock@100", "cancel@103"), DISCARDED)   # in the 120 ms tail

    def test_late_or_stray_cancel_does_nothing(self) -> None:
        self.assertEqual(self.play("cancel@20"), NOTHING)
        self.assertEqual(self.play("lock@20", "lock@100", "cancel@120"), SENT)
        self.assertEqual(self.play("cancel@20", "lock@21", "lock@100"), SENT)

    def test_cancel_is_only_for_locked(self) -> None:
        self.assertEqual(self.play("down@20", "cancel@60", "up@100"), SENT)


if __name__ == "__main__":
    unittest.main()
