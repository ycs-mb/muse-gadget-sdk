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


if __name__ == "__main__":
    unittest.main()
