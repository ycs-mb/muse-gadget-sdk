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

"""The dictaphone: muse_notes.c and muse_settings.c against a scripted receiver,
and tools/muse/note_setup.py against the same limits."""

from __future__ import annotations

import base64
import http.client
import json
import os
import re
import shlex
import shutil
import socket
import ssl
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
MUSE = ROOT / "components" / "muse"
sys.path.insert(0, str(ROOT / "tools" / "muse"))

import chat  # noqa: E402
import note_setup  # noqa: E402


class NotesTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cc = shlex.split(os.environ.get("CC", "cc"))
        if not cc or shutil.which(cc[0]) is None:
            raise unittest.SkipTest("C compiler not available")
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.binary = Path(cls.tmp.name) / "muse_notes_harness"
        includes = [ROOT / "tests" / "notes_fakes", ROOT / "simulator" / "compat", MUSE, ROOT / "tests" / "link_fakes"]
        sources = [ROOT / "tests" / "muse_notes_harness.c", ROOT / "tests" / "link_fakes" / "cJSON.c",
                   *(MUSE / f for f in ("muse_note_store.c", "muse_ogg.c", "muse_settings.c"))]
        command = [*cc, "-g", "-O1", "-std=gnu11", "-D_GNU_SOURCE", "-DCONFIG_MUSE_DICTAPHONE=1", "-Wall",
                   *(f"-I{d}" for d in includes), *map(str, sources), "-lm", "-lpthread", "-o", str(cls.binary)]
        # Without the sanitizers' runtimes, plain.
        proc = subprocess.run([*command, "-fsanitize=address,undefined", "-fno-sanitize-recover=all"],
                              text=True, capture_output=True)
        if proc.returncode:
            proc = subprocess.run(command, text=True, capture_output=True)
        if proc.returncode:
            raise AssertionError(f"C harness failed to compile:\n{proc.stdout}\n{proc.stderr}")

    def run_test(self, name: str) -> str:
        proc = subprocess.run([str(self.binary), name], text=True, capture_output=True, timeout=60,
                              env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0"})
        self.assertEqual(proc.returncode, 0, proc.stderr)
        return proc.stdout

    def test_note(self) -> None:
        """A note goes out whole, with the headers DICTAPHONE.md promises, and is then deleted."""
        self.run_test("note")

    def test_answers(self) -> None:
        """Only the receiver naming the note deletes it."""
        self.run_test("answers")

    def test_waits(self) -> None:
        self.run_test("waits")

    def test_order(self) -> None:
        """A note that's refused doesn't hold up the others."""
        self.run_test("order")

    def test_replaced_while_sending(self) -> None:
        self.run_test("replaced")

    def test_recording(self) -> None:
        self.run_test("recording")

    def test_settings(self) -> None:
        """A new receiver comes into use all at once, or not at all."""
        self.run_test("settings")

    def test_full(self) -> None:
        """A cancelled recording costs no other note, also with the storage full."""
        self.run_test("full")

    def test_stuck(self) -> None:
        """Delivered is what the flash has let go of; the rest is deleted later, not sent again."""
        self.run_test("stuck")

    def test_home_only(self) -> None:
        self.run_test("home_only")

    def test_no_room(self) -> None:
        self.run_test("no_room")

    def test_real_receiver(self) -> None:
        """What the firmware sends, over TLS to the Mac's receiver, and what it makes of the answers."""
        script = Path(os.environ.get("DICTAPHONE_RECEIVER",
                                     ROOT.parent / "tools" / "dictaphone-receiver" / "receiver.py"))
        if not script.exists():
            self.skipTest("the receiver (CGOTCHI-22B) isn't in this checkout")
        if not shutil.which("openssl"):
            self.skipTest("openssl not available")
        tmp = Path(tempfile.mkdtemp(dir=self.tmp.name))
        cert, key, notes = tmp / "cert.pem", tmp / "key.pem", tmp / "notes"
        # As DICTAPHONE.md has it.
        subprocess.run(["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1",
                        "-nodes", "-days", "3650", "-subj", "/CN=cgotchi-notes", "-keyout", key, "-out", cert],
                       check=True, capture_output=True)
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            port = s.getsockname()[1]
        env = {k: v for k, v in os.environ.items() if not k.startswith("DICTAPHONE_")}
        receiver = subprocess.Popen(
            [sys.executable, str(script)], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True,
            env={**env, "DICTAPHONE_TOKEN": "test-token", "DICTAPHONE_DIR": str(notes), "DICTAPHONE_HOST": "127.0.0.1",
                 "DICTAPHONE_PORT": str(port), "DICTAPHONE_TLS_CERT": str(cert), "DICTAPHONE_TLS_KEY": str(key)})
        self.addCleanup(receiver.stdout.close)
        self.addCleanup(receiver.wait)
        self.addCleanup(receiver.kill)
        self.assertIn("https://", receiver.stdout.readline())

        pinned = ssl.create_default_context(cafile=str(cert))
        pinned.check_hostname = False
        board = subprocess.Popen([str(self.binary), "wire"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                 stderr=subprocess.PIPE, env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0"})
        sent, answers = [], []
        while line := board.stdout.readline():
            headers = {}
            while line.strip():
                name, _, value = line.decode().strip().partition(": ")
                headers[name] = value
                line = board.stdout.readline()
            body = board.stdout.read(int(headers["Content-Length"]))
            sent.append((headers, body))
            if len(sent) == 5:
                headers = {**headers, "Authorization": "Bearer another"}
            c = http.client.HTTPSConnection("127.0.0.1", port, context=pinned, timeout=10)
            c.request("POST", "/notes", body, headers)
            r = c.getresponse()
            answers.append((r.status, json.loads(r.read())))
            c.close()
            lost = len(sent) == 2
            board.stdin.write(b"-1\n" if lost else f"{r.status} {json.dumps(answers[-1][1])}\n".encode())
            board.stdin.flush()
        err = board.stderr.read().decode()
        for f in (board.stdin, board.stdout, board.stderr):
            f.close()
        self.assertEqual(board.wait(), 0, err)

        self.assertEqual([a[0] for a in answers], [201, 201, 200, 201, 401])
        self.assertEqual(answers[2][1]["status"], "duplicate")
        self.assertEqual(sent[1], sent[2])
        # Each note is there once, as it was sent.
        stored = {p.stem: p for p in notes.glob("*/*.opus")}
        self.assertEqual(set(stored), {h["X-Note-Id"] for h, _ in sent[:4]})
        for headers, body in sent[:4]:
            self.assertEqual(stored[headers["X-Note-Id"]].read_bytes(), body)
        first = stored[sent[0][0]["X-Note-Id"]]
        self.assertEqual(first.parent.name, "2027-01-01")   # the day it was recorded
        self.assertEqual(int(json.loads(first.with_suffix(".json").read_text())["timestamp"]), 1798803960)
        self.assertEqual([h.get("X-Note-Partial") for h, _ in sent], [None, None, None, "1", None])

    def test_start_with_an_old_partition_table(self) -> None:
        """What the firmware claims itself is what partitions_muse.csv gives a device flashed over USB."""
        label, subtype, offset, size = self.run_test("start").split("\n")[0].split()
        row = re.search(r"^notes,\s*data,\s*(\S+),\s*(\S+),\s*(\d+)M,", (ROOT / "partitions_muse.csv").read_text(), re.M)
        self.assertEqual((label, subtype, offset), ("notes", row[1], row[2].lower()))
        self.assertEqual(int(size), int(row[3]) << 20)
        self.assertLessEqual(int(offset, 16) + int(size), 16 << 20)


class FakeBoard:
    """Takes commands as muse_ble.c's run_command does."""

    def __init__(self, known: bool = True) -> None:
        self.known = known
        self.typed: list[str] = []
        self.values: dict[str, str] = {}
        self.last = "ready"

    def write_line(self, line: str) -> None:
        self.typed.append(line)
        name, _, value = line.partition("=")
        if not self.known:
            self.last = f"{name}: error: unknown command or bad value"
        elif name.endswith("+"):
            self.values[name[:-1]] += value
            self.last = f"{name}: ok"
        else:
            self.values[name] = value
            self.last = f"{name}: ok"

    def status(self) -> dict:
        return {"device": {"last": self.last}}


class NoteSetupTest(unittest.TestCase):
    DER = bytes(range(256)) * 4
    BODY = base64.encodebytes(DER).decode()
    PEM = f"-----BEGIN CERTIFICATE-----\n{BODY}-----END CERTIFICATE-----\n"
    URL = "https://mac.local:8443/notes"

    def test_board_gets_it_whole(self) -> None:
        board = FakeBoard()
        for line in note_setup.commands(self.URL, "secret", note_setup.cert_base64(self.PEM)):
            self.assertLessEqual(len(line), 600)   # CMD_MAX
            note_setup.send(board, line)
        self.assertEqual(base64.b64decode(board.values["note.cert"]), self.DER)
        self.assertEqual(board.values["note.token"], "secret")
        self.assertEqual(board.typed[-1], "note.url=" + self.URL)

    def test_firmware_without_it(self) -> None:
        with self.assertRaisesRegex(chat.BoardError, "no dictaphone"):
            note_setup.send(FakeBoard(known=False), "note.url=" + self.URL)

    def test_bad_input(self) -> None:
        for call, value in (
            (note_setup.check_url, "http://mac.local/notes"),
            (note_setup.check_url, "https://mac.local/my notes"),
            (note_setup.check_url, "https://" + "m" * 120),
            (note_setup.check_token, ""),
            (note_setup.check_token, "two words"),
            (note_setup.check_token, "two\nlines"),
            (note_setup.check_token, "t" * 128),
            (note_setup.cert_base64, ""),
            (note_setup.cert_base64, self.PEM * 2),
            (note_setup.cert_base64, self.PEM.replace("A", "*", 1)),
            (note_setup.cert_base64, self.PEM.replace(self.BODY, self.BODY + self.BODY.replace("=", ""))),
            (note_setup.cert_base64, self.PEM + "-----BEGIN PRIVATE KEY-----\n"),
        ):
            with self.subTest(call=call.__name__, value=value[:40]), self.assertRaises(chat.BoardError) as e:
                call(value)
            if call is note_setup.check_token and value:
                self.assertNotIn(value, str(e.exception))
        self.assertEqual(note_setup.check_token("secret\n"), "secret")

    def test_limits_match_the_firmware(self) -> None:
        header = (MUSE / "muse_settings.h").read_text()
        for name, value in (("URL", note_setup.URL_MAX), ("TOKEN", note_setup.TOKEN_MAX), ("CERT", note_setup.CERT_MAX)):
            self.assertIn(f"#define MUSE_NOTE_{name}_MAX {value}", header)

    def test_every_state_is_explained(self) -> None:
        source = (MUSE / "muse_input.c").read_text()
        states = re.findall(r"\[MUSE_NOTES_\w+\] = \"([^\"]+)\"", source)
        self.assertEqual(set(states), set(note_setup.STATES))
        text = note_setup.describe({"storage": True, "set_up": True, "send": "denied", "waiting": 3, "waiting_ms": 90000,
                                    "partial": 1, "used_pct": 12, "delivered": 4, "replaced": 0})
        self.assertIn("3 notes waiting (1.5 min), 1 of them incomplete, storage 12% full", text)
        self.assertIn("token", text)


if __name__ == "__main__":
    unittest.main()
