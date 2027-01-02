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

"""SPIKE ONLY (CGOTCHI-24A): tools/spike24a/gotchi_spike.py against a pretend flash, esptool and Gotchi."""

from __future__ import annotations

import hashlib
import importlib.util
import json
import os
import pty
import struct
import subprocess
import sys
import tempfile
import termios
import threading
import time
import unittest
from pathlib import Path


TOOL = Path(__file__).resolve().parents[1] / "tools/spike24a/gotchi_spike.py"
spec = importlib.util.spec_from_file_location("gotchi_spike", TOOL)
gs = importlib.util.module_from_spec(spec)
sys.modules["gotchi_spike"] = gs
spec.loader.exec_module(gs)

PARTS = (("nvs", 0x11000, 0xC000), ("otadata", 0x1D000, 0x2000), ("phy_init", 0x1F000, 0x1000),
         ("ota_0", 0x20000, gs.SLOT), ("ota_1", 0x420000, gs.SLOT), ("notes", 0x830000, gs.SLOT))

FAKE_ESPTOOL = r"""
import os, sys
a = sys.argv[1:]
flash = os.environ["FAKE_FLASH"]
if a == ["version"]:
    print("esptool v5.1.0"); print("5.1.0"); sys.exit(0)
open(flash + ".log", "a").write(" ".join(a) + "\n")
i = next(i for i, x in enumerate(a) if x.endswith("-flash"))
at = int(a[i + 1], 16)
with open(flash, "r+b") as f:
    f.seek(at)
    if a[i] == "read-flash":
        open(a[i + 3], "wb").write(f.read(int(a[i + 2], 16)))
    else:
        f.write(open(a[i + 2], "rb").read())
"""


def image(version: str, size: int = 0x3000, name: str = "muse-gadget") -> bytes:
    desc = struct.pack("<I12x32s32s", 0xABCD5432, version.encode(), name.encode())
    return (b"\xe9" + bytes(31) + desc).ljust(size, b"S" if version == gs.SPIKE else b"R")


def table() -> bytes:
    return b"".join(struct.pack("<HBBII16sI", 0x50AA, 0, 0, at, size, name.encode(), 0) for name, at, size in PARTS)


def flash(slots: tuple[str, str], otadata: bytes) -> bytes:
    f = bytearray(b"\xff" * gs.FLASH)
    f[gs.TABLE:gs.TABLE + len(table())] = table()
    f[gs.OTADATA:gs.OTADATA + 2 * gs.SECTOR] = otadata
    for at, v in zip(gs.SLOTS, slots):
        if v:
            f[at:at + 0x3000] = image(v)
    f[0x11000:0x11010] = b"secret wifi data"
    return bytes(f)


BLANK = b"\xff" * gs.SECTOR


class PlanTest(unittest.TestCase):
    def after(self, otadata: bytes, p: dict) -> bytes:
        f = bytearray(otadata)
        for at, sector in p["writes"].items():
            f[at - gs.OTADATA:at - gs.OTADATA + gs.SECTOR] = sector
        return bytes(f)

    def rolled_back(self, otadata: bytes) -> bytes:
        """What the bootloader does to a firmware that restarted unconfirmed."""
        f = bytearray(otadata)
        for i in range(2):
            if gs.entries(otadata)[i]["state"] == gs.NEW:
                f[i * gs.SECTOR + 24:i * gs.SECTOR + 28] = struct.pack("<I", gs.ABORTED)
        return bytes(f)

    def test_every_starting_point_starts_the_spike_and_falls_back(self) -> None:
        # A known otadata entry from ESP-IDF: sequence 1 has this checksum.
        self.assertEqual(gs.crc(1), 0x4743989A)
        for seqs in ((1, None), (1, 2), (3, 2), (7, 8), (None, None)):
            otadata = b"".join(gs.entry(s, gs.VALID) if s else BLANK for s in seqs)
            slot, _ = gs.active(otadata)
            versions = (gs.RELEASE, "1.9") if slot == 0 else ("1.9", gs.RELEASE)
            p = gs.plan(table(), otadata, versions)
            self.assertEqual((p["keep"], p["slot"]), (slot, 1 - slot), seqs)
            new = self.after(otadata, p)
            self.assertEqual(gs.active(new)[0], 1 - slot, seqs)
            self.assertEqual(gs.active(self.rolled_back(new))[0], slot, seqs)

    def test_refuses_anything_unexpected(self) -> None:
        ok = gs.entry(1, gs.VALID) + BLANK
        with self.assertRaisesRegex(ValueError, "holds 999.1.9"):
            gs.plan(table(), ok, ("999.1.9", ""))
        with self.assertRaisesRegex(ValueError, "isn't confirmed"):
            gs.plan(table(), gs.entry(1, gs.PENDING) + BLANK, (gs.RELEASE, ""))
        with self.assertRaisesRegex(ValueError, "partition table"):
            gs.plan(b"\xff" * 64, ok, (gs.RELEASE, ""))

    def test_a_damaged_or_rolled_back_entry_is_ignored(self) -> None:
        bad = bytearray(gs.entry(9, gs.VALID))
        bad[28] ^= 1
        self.assertEqual(gs.active(bytes(bad) + gs.entry(2, gs.VALID)), (1, 1))
        self.assertEqual(gs.active(gs.entry(3, gs.ABORTED) + gs.entry(2, gs.VALID)), (1, 1))


class LogTest(unittest.TestCase):
    def test_keeps_nothing_private(self) -> None:
        g = gs.Gotchi()
        for line in (
            'I (1) wifi: connected to "HomeNet 5G" at 192.168.1.20',
            '@spike {"ev":"x","why":"HomeNet/5G \\u0041"}',
            '@spike {"ev":"x","ssid":["a"]}',
            "I (9) muse_notes: note 0a1b2c3d, 812 bytes: delivered (ESP_OK, HTTP 200) after 40 ms",
            "E (9) link.ble: nimble_port_init: ESP_ERR_NO_MEM",
            "I (5) link.vm: connected to VM very-private-host in 812 ms",
        ):
            g.handle(line)
        kept = json.dumps([w for _, _, w in g.seen])
        for private in ("HomeNet", "192.168", "private-host", "0a1b2c3d"):
            self.assertNotIn(private, kept)
        self.assertIn("812 delivered 200", kept)
        self.assertIn("nomemory", [k for _, k, _ in g.seen])


class FakeGotchi(threading.Thread):
    """Answers as ble_spike.c does, over a terminal pair. Times are SPEED times quicker."""

    def __init__(self, speed: float, breaks: str = "") -> None:
        super().__init__(daemon=True)
        self.fd, self.slave = pty.openpty()
        a = termios.tcgetattr(self.slave)
        a[0] = a[1] = a[3] = 0
        termios.tcsetattr(self.slave, termios.TCSANOW, a)
        self.path, self.speed, self.breaks = os.ttyname(self.slave), speed, breaks
        self.rec = self.note = self.held = self.relay = self.squeezed = False
        self.n, self.t0, self.busy, self.lock = 0, time.monotonic(), False, threading.Lock()

    def ms(self) -> int:
        return int((time.monotonic() - self.t0) * self.speed * 1000)

    def nap(self, secs: float) -> None:
        time.sleep(secs / self.speed)

    def out(self, line: str) -> None:
        with self.lock:
            os.write(self.fd, (line + "\r\n").encode())

    def ev(self, ev: str, **kw) -> None:
        self.out("@spike " + json.dumps({"ev": ev, **kw}))

    def stage(self, at: str, ms: int = 100, big: int = 44) -> None:
        big = 11 if self.squeezed else big
        self.ev("s", n=self.n, at=at, ms=ms, i=90 * 1024, ib=big * 1024, d=60 * 1024, db=40 * 1024, il=50 * 1024,
                dl=30 * 1024, p=4000000)

    def why(self) -> str:
        return "recording" if self.rec and self.note else "ask-muse-held" if self.held else "in-turn" if self.rec else ""

    def beat(self) -> None:
        while True:
            self.nap(5)
            if not self.relay:
                self.out("I (1) link.heartbeat: hb t=%ds setup=done wifi=up ws=up raw=up ble=off "
                         "int=90K/44K dma=60K/40K psram=4000K tun" % (self.ms() // 1000))

    def window(self, mode: int, hold: int, press: int, away: int) -> None:
        self.n += 1
        self.stage("before")
        if self.breaks == "crash" and self.n == 3:
            self.out("assert failed: block_trim_free heap_tlsf.c:502 (x)")
            self.out("Backtrace: 0x40376b2e:0x3fcb0000 0x4037c1c1:0x3fcb0020")
            self.busy = False
            return
        for s in ("closed", "wifi_off"):
            self.stage(s)
        refused, start, cut = self.squeezed and not mode & 2, 0, press >= 0
        if refused or self.squeezed:
            start = 259 if refused else 257
        else:
            self.stage("ble_on", 400)
            end = self.ms() + hold
            while self.ms() < end and not cut:
                self.nap(0.05)
                cut = self.rec
            self.stage("ble_held", hold)
            self.stage("ble_off", 200)
        self.stage("wifi_on")
        if press >= 0:
            self.ev("press", n=self.n, stage=press, recorded=True, ms=40, lost=0)
        if away:
            self.nap(away / 1000)
        for s in ("joined", "link", "muse", "after"):
            self.stage(s)
        self.busy = False
        self.ev("win", n=self.n, mode=mode, failed=None, off=0, refused=refused, start=start, adv=start == 0, cut=cut,
                cut_ms=350 if cut else -1, stop=0 if start == 0 else 259, on=0, joined=True, join_ms=2100, link=True,
                link_ms=1500, muse=True, muse_ms=2500, heap_ok=True, stack=3000, ms=9000)
        if self.held:
            self.nap(1)
            self.held = False
            self.out("I (1) muse_chat_session: turn done: 1 message(s) in 2.0s")

    def boot(self, hold: int, crash: bool) -> None:
        self.ev("restart", relay=1)
        self.relay, self.t0 = True, time.monotonic()
        for s in ("relay_boot", "relay_wifi_off", "relay_ble_on"):
            self.stage(s, 300)
        if crash:
            self.out("abort() was called at PC 0x42001234 on core 0")
            self.out("Backtrace: 0x40376b2e:0x3fcb0000")
        else:
            end = self.ms() + hold
            while self.ms() < end and not self.rec:
                self.nap(0.05)
            self.ev("relay", off=0, start=0, adv=True, cut=self.rec, stop=0, up_ms=self.ms())
            if self.rec:
                self.ev("relay_wait", why="recording")
            while self.rec:
                self.nap(0.05)
            self.ev("restart", relay=0)
        self.relay, self.t0, self.busy = False, time.monotonic(), False

    def toggle(self) -> None:
        self.rec = not self.rec
        if not self.rec:
            if self.note:
                self.out("I (1) muse_notes: note saved: 3.2 s, encoder 9% of a core, flash 1 ms, 0 samples lost, 9 bytes")
                self.out("I (1) muse_notes: note 0a1b2c3d, 812 bytes: delivered (ESP_OK, HTTP 200) after 40 ms")
            else:
                self.held = True

    def line(self, text: str) -> None:
        go = lambda f, *a: threading.Thread(target=f, args=a, daemon=True).start()
        if text == "spike?":
            self.ev("hello", ver=gs.SPIKE, up_ms=self.ms(), reset=3, relay=self.relay, n=self.n, busy=False,
                    note_mode=self.note)
        elif text == "spike.mem":
            self.stage("mem")
        elif text == "spike.safe":
            self.ev("safe", safe=not self.why(), why=self.why())
        elif text.startswith("spike.win=") or text.startswith("spike.relay="):
            if self.busy:
                return self.ev("busy")
            a = [int(x) for x in text.split("=")[1].split(",")]
            if "relay" in text and self.why():
                return self.ev("kept", why=self.why())
            self.busy = True
            go(self.window, *a) if "win" in text else go(self.boot, a[0], bool(a[1]))
        elif text == "spike.rec":
            self.toggle()
        elif text.startswith("spike.mode="):
            self.note = text.endswith("note")
        elif text.startswith("spike.squeeze="):
            self.squeezed = not text.endswith("=0")
            self.stage("squeezed", big=11 if self.squeezed else 44)
        elif text == "spike.end":
            self.ev("end", ok=True)

    def run(self) -> None:
        threading.Thread(target=self.beat, daemon=True).start()
        buf = None
        while True:
            for c in os.read(self.fd, 1024).decode():
                if buf is not None:
                    if c == "\n":
                        self.line(buf)
                        buf = None
                    else:
                        buf += c
                elif c == ">":
                    buf = ""
                elif c == "u":
                    self.out("I (1) muse_voice: recorded 2.50s: rms")
                    self.out("I (1) muse_chat_session: turn done: 1 message(s) in 2.0s")
                    self.out("I (1) muse_voice: muse reply: 1.2s of audio")


class CommandTest(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        d = self.dir = Path(self.tmp.name)
        (d / "esptool.py").write_text(FAKE_ESPTOOL)
        self.flash = d / "flash"
        self.before = flash((gs.RELEASE, "999.1.9"), gs.entry(1, gs.VALID) + BLANK)
        self.flash.write_bytes(self.before)
        (d / "gotchi_spike.py").write_bytes(TOOL.read_bytes())
        spike = image(gs.SPIKE, 0x5000)
        (d / "cgotchi24a-spike.bin").write_bytes(spike)
        (d / "SHA256SUMS").write_text(hashlib.sha256(spike).hexdigest() + "  cgotchi24a-spike.bin\n")
        (d / "port").touch()
        self.env = {**os.environ, "SPIKE_HOME": str(d / "home"), "SPIKE_PORTS": str(d / "port"), "SPIKE_SPEED": "40",
                    "ESPTOOL": f"{sys.executable} {d / 'esptool.py'}", "FAKE_FLASH": str(self.flash)}

    def tool(self, *args: str) -> subprocess.CompletedProcess:
        return subprocess.run([sys.executable, str(self.dir / "gotchi_spike.py"), *args], env=self.env, text=True,
                              capture_output=True, timeout=170)

    def test_backup_flash_and_back(self) -> None:
        self.assertIn("no backup yet", self.tool("flash", "--go").stderr)
        p = self.tool("backup")
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual((self.dir / "home/backup.bin").stat().st_mode & 0o777, 0o600)
        self.assertEqual(self.flash.read_bytes(), self.before)
        self.assertIn("explicit go", self.tool("flash").stderr)
        self.assertEqual(self.flash.read_bytes(), self.before)

        p = self.tool("flash", "--go")
        self.assertEqual(p.returncode, 0, p.stderr)
        now = self.flash.read_bytes()
        changed = {i // gs.SECTOR * gs.SECTOR for i in range(0, gs.FLASH, gs.SECTOR)
                   if now[i:i + gs.SECTOR] != self.before[i:i + gs.SECTOR]}
        self.assertEqual(changed, {0x1E000, *range(0x420000, 0x425000, gs.SECTOR)})
        self.assertEqual(gs.active(now[gs.OTADATA:gs.OTADATA + 2 * gs.SECTOR]), (1, 1))
        self.assertNotIn("secret", p.stdout + p.stderr)

        # A note recorded meanwhile stays.
        with self.flash.open("r+b") as f:
            f.seek(0x830000)
            f.write(b"a new note")
        # The script says it can't see the Gotchi's log here, but the flash is back.
        pipe = subprocess.Popen([sys.executable, str(self.dir / "gotchi_spike.py"), "back"], env=self.env, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        out, err = pipe.communicate(timeout=60)
        self.assertEqual(pipe.returncode, 0, err)
        self.assertIn(f"starts {gs.RELEASE} again", out)
        now = self.flash.read_bytes()
        self.assertEqual(now[:0x830000], self.before[:0x830000])
        self.assertEqual(now[0x830000:0x83000A], b"a new note")

    def test_refuses_a_changed_gotchi_or_a_wrong_file(self) -> None:
        self.assertEqual(self.tool("backup").returncode, 0)
        self.assertIn("there is a backup already", self.tool("backup").stderr)
        (self.dir / "cgotchi24a-spike.bin").write_bytes(image(gs.SPIKE, 0x6000))
        self.assertIn("isn't the file", self.tool("flash", "--go").stderr)
        spike = image(gs.SPIKE, 0x5000)
        (self.dir / "cgotchi24a-spike.bin").write_bytes(spike)
        with self.flash.open("r+b") as f:
            f.seek(0x1E000)
            f.write(gs.entry(2, gs.VALID))
        was = self.flash.read_bytes()
        self.assertIn("not as in the backup", self.tool("flash", "--go").stderr)
        self.assertEqual(self.flash.read_bytes(), was)

    def run_with(self, breaks: str, *args: str) -> str:
        fake = FakeGotchi(40, breaks)
        fake.start()
        self.env["SPIKE_PORTS"] = fake.path
        p = self.tool("run", *args)
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        return p.stdout

    def test_whole_run(self) -> None:
        out = self.run_with("", "--windows", "20", "--deinit", "2")
        self.assertNotIn("FAIL", out)
        self.assertNotIn("STOPPED", out)
        self.assertGreaterEqual(out.split("RESULT")[1].count("PASS"), 20, out)
        self.assertIn("Spike settings removed: True", out)

    def test_a_crash_is_reported_and_the_rest_goes_on(self) -> None:
        out = self.run_with("crash", "--windows", "4", "--deinit", "1")
        self.assertIn("assert failed: block_trim_free heap_tlsf.c:502", out)
        self.assertRegex(out, r"FAIL +R1/R5 Wi-Fi stopped: Bluetooth starts: 3 of 4")
        self.assertIn("Relay boot that crashes", out)


if __name__ == "__main__":
    unittest.main()
