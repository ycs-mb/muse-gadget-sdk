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

"""CGOTCHI-21: when a voice note counts as uploaded, and so mustn't be sent again.
CGOTCHI-20: the reply's whole text, for the screen, spoken or not.

Compiles the real muse_chat_session.cpp against fakes of the network under it.
"""

import os
import shlex
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MUSE = ROOT / "components" / "muse"
SIM = ROOT / "simulator"
READ = "read:33792"
CUT_NOTE = "... (the rest is in the Muse app)"


class ChatSessionTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cc = shlex.split(os.environ.get("CC", "cc"))
        cxx = shlex.split(os.environ.get("CXX", "c++"))
        if not cc or not cxx or shutil.which(cc[0]) is None or shutil.which(cxx[0]) is None:
            raise unittest.SkipTest("C and C++ compilers not available")
        cls.tmp = tempfile.TemporaryDirectory()
        tmp = Path(cls.tmp.name)
        cls.binary = tmp / "muse_chat_session_harness"
        includes = [f"-I{d}" for d in (
            ROOT / "tests" / "chat_fakes", SIM / "compat", SIM / "src", MUSE,
            ROOT / "components" / "noise_core" / "include", ROOT / "components" / "minimp3" / "include")]
        objects = []
        commands = []
        for source in (SIM / "src" / "sim_platform.c", MUSE / "muse_chat_text.c", MUSE / "muse_text.c",
                       MUSE / "muse_state.c"):
            objects.append(str(tmp / f"{source.stem}.o"))
            commands.append([*cc, "-std=gnu11", "-D_GNU_SOURCE", *includes[1:], "-c", str(source), "-o", objects[-1]])
        commands.append([*cxx, "-std=gnu++20", "-Wno-format", *includes,
                         str(ROOT / "tests" / "muse_chat_session_harness.cpp"),
                         str(ROOT / "components" / "noise_core" / "src" / "Status.cpp"), *objects,
                         "-o", str(cls.binary), "-lm", "-lpthread"])
        for command in commands:
            proc = subprocess.run(command, text=True, capture_output=True)
            if proc.returncode:
                raise AssertionError(proc.stdout + proc.stderr)

    @classmethod
    def tearDownClass(cls) -> None:
        cls.tmp.cleanup()

    def note(self, what: str) -> str:
        proc = subprocess.run([str(self.binary), what], text=True, capture_output=True, check=True, timeout=20)
        return proc.stdout.strip()

    def reply(self, *steps: str) -> list[str]:
        """What each "read" and "speak" step prints, after a first "ask"."""
        proc = subprocess.run([str(self.binary), "reply", "ask", *steps], text=True, capture_output=True, check=True,
                              timeout=20)
        return proc.stdout.split("\0")[:-1]

    def test_uploaded_once_the_last_chunk_is_up(self) -> None:
        self.assertEqual(self.note("talking"), "ended=0 uploaded=0 event=none secs=0")
        self.assertEqual(self.note("released"), "ended=1 uploaded=1 event=none secs=2")
        self.assertEqual(self.note("ack"), "ended=1 uploaded=1 event=sent secs=2")

    def test_losing_the_ack_leaves_it_uploaded(self) -> None:
        self.assertEqual(self.note("drop-late"), "ended=1 uploaded=1 event=error secs=2")
        self.assertEqual(self.note("reset-late"), "ended=1 uploaded=1 event=error secs=2")

    def test_refused_note_is_not_uploaded(self) -> None:
        self.assertEqual(self.note("refuse-late"), "ended=1 uploaded=0 event=error secs=2")
        self.assertEqual(self.note("refuse-early"), "ended=0 uploaded=0 event=error secs=0")

    def test_unfinished_note_is_not_uploaded(self) -> None:
        self.assertEqual(self.note("drop-early"), "ended=0 uploaded=0 event=error secs=0")
        self.assertEqual(self.note("break-last"), "ended=0 uploaded=0 event=error secs=0")

    def test_cancel_and_upload_agree(self) -> None:
        self.assertEqual(self.note("cancel-early"), "ended=0 uploaded=0 event=none secs=0")
        self.assertEqual(self.note("cancel-last"), "ended=1 uploaded=1 event=none secs=2")

    def test_next_note_starts_over(self) -> None:
        self.assertEqual(self.note("next").splitlines()[1], "uploaded=0")

    def test_locked_recording_goes_up_whole(self) -> None:
        self.assertEqual(self.note("long"), "ended=1 uploaded=1 event=none secs=30")

    def test_streamed_reply_comes_back_whole(self) -> None:
        # The done event repeats the text; it must neither double it nor count as more.
        self.assertEqual(self.reply(READ, "start:a", "text:a:Hello", READ, READ, "text:a: there.", READ,
                                    "done:a:Hello there.", READ),
                         ["none yet", "Hello", "no change", "Hello there.", "no change"])

    def test_messages_in_order_a_blank_line_apart(self) -> None:
        self.assertEqual(self.reply("start:a", "start:b", "text:b:Second.", READ, "text:a:First.", READ),
                         ["Second.", "First.\n\nSecond."])

    def test_reply_only_in_the_final_event(self) -> None:
        for final in ("done", "assistant"):
            self.assertEqual(self.reply("start:a", f"{final}:a:All at once.", READ), ["All at once."])

    def test_final_event_fills_in_a_missed_piece(self) -> None:
        self.assertEqual(self.reply("text:a:Hello", "done:a:Hello there.", READ), ["Hello there."])

    def test_final_event_corrects_the_text(self) -> None:
        for streamed in ("It's at 9:30.", "It's at 10:00, or so I think."):   # the same length, and longer
            self.assertEqual(self.reply(f"text:a:{streamed}", READ, "done:a:It's at 9:45.", READ),
                             [streamed, "It's at 9:45."])
        # With nothing in it, or the same again past what's kept, it changes nothing.
        self.assertEqual(self.reply("text:a:Hello.", READ, "done:a:", READ), ["Hello.", "no change"])
        self.assertEqual(self.reply("text:a:" + "x" * 6000, "read:100", "done:a:" + "x" * 6000, "read:100"),
                         ["x" * 99, "no change"])

    def test_readers_never_see_a_message_half_changed(self) -> None:
        self.assertEqual(self.reply("race"), ["ok"])

    def test_overlong_message_says_it_was_cut(self) -> None:
        piece = "0123456789" * 100
        text, = self.reply(*[f"text:a:{piece}"] * 6, "text:b:Next.", READ)
        first, _, second = text.partition("\n\n")
        self.assertTrue(first.endswith(CUT_NOTE))
        self.assertTrue((piece * 6).startswith(first[:-len(CUT_NOTE)]))
        self.assertGreater(len(first), 2 * len(piece))
        self.assertEqual(second, "Next.")

    def test_reader_gets_no_more_than_it_has_room_for(self) -> None:
        self.assertEqual(self.reply("text:a:Hello", "text:b:there", "read:10"), ["Hello\n\nth"])
        self.assertEqual(self.reply("text:a:" + "x" * 6000, "read:100"), ["x" * 99])
        self.assertEqual(self.reply("text:a:Hello", "read:0"), ["no change"])

    def test_next_turn_replaces_the_reply(self) -> None:
        # A message with no text yet shows nothing, the last turn's least of all.
        self.assertEqual(self.reply("text:a:Old one.", "text:b:More.", READ, "ask", "start:c", READ, "text:d:New.", READ),
                         ["Old one.\n\nMore.", "none yet", "New."])

    def test_speaker_only_decides_whether_it_is_spoken(self) -> None:
        for speaker, requests in (("on", "1"), ("off", "0")):
            self.assertEqual(self.reply(f"speaker:{speaker}", "text:a:Hello.", "done:a:Hello.", "speak", READ),
                             [requests, "Hello."])


if __name__ == "__main__":
    unittest.main()
