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

"""SPIKE ONLY (CGOTCHI-24A R1 and R5). Backs up, flashes, tests and restores a CGotchi V2 over USB.

    gotchi_spike.py backup          reads the whole flash and checks that the plan below fits it
    gotchi_spike.py flash --go      the ONLY step that writes the spike. Needs Yash's go right before
    gotchi_spike.py run             about 35 minutes of tests; stops by itself
    gotchi_spike.py back            1.10 as it was, from the backup
    gotchi_spike.py status          what is on the Gotchi, from its flash

What flashing touches: the app slot that isn't in use, and the one otadata sector that
names the slot to start. The bootloader, the partition table, the settings (pairing, Wi-Fi,
note address), the notes and the slot with 1.10 stay as they are. The spike starts as an
unconfirmed update, so the bootloader goes back to 1.10 if it restarts before reaching Muse.

Everything is kept in ~/gotchi-spike, readable by this user only. backup.bin holds the
Wi-Fi password and keys: it never leaves this Mac. result-*.txt holds only numbers and
fixed words, and is safe to share.
"""

from __future__ import annotations

import argparse
import binascii
import fcntl
import glob
import hashlib
import json
import os
import re
import shutil
import statistics
import struct
import subprocess
import sys
import termios
import time
from pathlib import Path

HOME = Path(os.environ.get("SPIKE_HOME", "~/gotchi-spike")).expanduser()
PORTS = os.environ.get("SPIKE_PORTS", "/dev/cu.usbmodem*")
SPEED = float(os.environ.get("SPIKE_SPEED", "1"))   # tests run the clock faster
BACKUP = HOME / "backup.bin"
STATE = HOME / "state.json"

RELEASE = "999.1.10"
SPIKE = "999.0.24"
FLASH = 16 * 1024 * 1024
TABLE = 0x10000
OTADATA, SECTOR = 0x1D000, 0x1000
SLOTS = (0x20000, 0x420000)
SLOT = 4 * 1024 * 1024
NEW, PENDING, VALID, INVALID, ABORTED, UNSET = 0, 1, 2, 3, 4, 0xFFFFFFFF
STATES = {NEW: "new", PENDING: "unconfirmed", VALID: "confirmed", INVALID: "invalid", ABORTED: "rolled back",
          UNSET: "not set"}


def die(why: str) -> None:
    sys.exit("STOPPED: " + why)


# ---- The flash ----------------------------------------------------------------------


def partitions(table: bytes) -> dict[str, tuple[int, int]]:
    found = {}
    for at in range(0, len(table) - 31, 32):
        magic, _, _, offset, size, name, _ = struct.unpack("<HBBII16sI", table[at:at + 32])
        if magic != 0x50AA:
            break
        found[name.split(b"\0")[0].decode("ascii", "replace")] = (offset, size)
    return found


def crc(seq: int) -> int:
    return binascii.crc32(struct.pack("<I", seq), 0xFFFFFFFF) & 0xFFFFFFFF


def entry(seq: int, state: int) -> bytes:
    """One otadata sector: esp_ota_select_entry_t, then erased."""
    return struct.pack("<I20sII", seq, b"\xff" * 20, state, crc(seq)).ljust(SECTOR, b"\xff")


def entries(otadata: bytes) -> list[dict]:
    out = []
    for i in range(2):
        seq, _, state, sum_ = struct.unpack("<I20sII", otadata[i * SECTOR:i * SECTOR + 32])
        ok = seq not in (0, UNSET) and sum_ == crc(seq)
        out.append({"seq": seq, "state": state, "ok": ok, "boots": ok and state not in (INVALID, ABORTED)})
    return out


def active(otadata: bytes) -> tuple[int, int | None]:
    """(slot, sector) the bootloader would start; sector None while otadata is blank."""
    es = entries(otadata)
    good = [i for i in range(2) if es[i]["boots"]]
    if not good:
        return 0, None
    i = max(good, key=lambda j: es[j]["seq"])
    return (es[i]["seq"] - 1) % 2, i


def app(image: bytes) -> tuple[str, str]:
    """(version, project) from an app image, or empty."""
    if len(image) < 0x120 or image[0] != 0xE9 or struct.unpack("<I", image[32:36])[0] != 0xABCD5432:
        return "", ""
    return tuple(image[a:a + 32].split(b"\0")[0].decode("ascii", "replace") for a in (48, 80))


def plan(table: bytes, otadata: bytes, versions: tuple[str, str], release: str = RELEASE) -> dict:
    """Where the spike goes, as {offset: bytes} writes besides the app. Raises if anything is unexpected."""
    parts = partitions(table)
    want = {"otadata": (OTADATA, 2 * SECTOR), "ota_0": (SLOTS[0], SLOT), "ota_1": (SLOTS[1], SLOT)}
    for name, place in want.items():
        if parts.get(name) != place:
            raise ValueError(f"the partition table has {name} at {parts.get(name)}, not {place}")
    slot, sector = active(otadata)
    if versions[slot] != release:
        raise ValueError(f"the slot in use holds {versions[slot] or 'no firmware'}, not {release}")
    other = 1 - slot
    if sector is None:
        # Never updated: name today's slot too, so that there is something to go back to.
        seq = slot + 1
        writes = {OTADATA: entry(seq, VALID), OTADATA + SECTOR: entry(seq + 1, NEW)}
    else:
        now = entries(otadata)[sector]
        if now["state"] in (NEW, PENDING):
            raise ValueError("the firmware in use isn't confirmed yet: let it run with Muse connected first")
        writes = {OTADATA + (1 - sector) * SECTOR: entry(now["seq"] + 1, NEW)}
    return {"keep": slot, "slot": other, "at": SLOTS[other], "writes": writes}


# ---- esptool ------------------------------------------------------------------------


def find_esptool() -> list[str]:
    if os.environ.get("ESPTOOL"):
        return os.environ["ESPTOOL"].split()
    for c in [HOME / "venv/bin/esptool", HOME / "venv/bin/esptool.py"]:
        if c.exists():
            return [str(c)]
    for name in ("esptool", "esptool.py"):
        if shutil.which(name):
            return [name]
    for py in [sys.executable, *glob.glob(os.path.expanduser("~/.espressif/python_env/*/bin/python")),
               *glob.glob(os.path.expanduser("~/gotchi-setup/*/bin/python")), "/opt/homebrew/bin/python3"]:
        if os.path.exists(py) and not subprocess.run([py, "-m", "esptool", "version"], capture_output=True).returncode:
            return [py, "-m", "esptool"]
    die("no esptool on this Mac. Installing it is Yash's choice: python3 -m venv ~/gotchi-spike/venv && "
        "~/gotchi-spike/venv/bin/pip install 'esptool==5.1.0'")


def port() -> str:
    ports = sorted(glob.glob(PORTS))
    if len(ports) != 1:
        die(f"{len(ports)} USB serial ports found. Plug in only the Gotchi." if ports else
            "no Gotchi on USB. Is the cable in, and does it carry data?")
    return ports[0]


def esptool(*args: str, boot: bool) -> None:
    """Runs esptool; afterwards the Gotchi restarts (boot) or waits in the bootloader."""
    tool = find_esptool()
    said = subprocess.run([*tool, "version"], capture_output=True, text=True).stdout
    m = re.search(r"v?(\d+)\.\d+", said)
    new = bool(m) and int(m.group(1)) >= 5
    args = tuple(a.replace("_", "-") if new and re.fullmatch(r"[a-z_]+", a) else a for a in args)
    join = "-" if new else "_"
    cmd = [*tool, "--chip", "esp32s3", "-p", port(), "-b", "460800", "--before", f"default{join}reset",
           "--after", f"hard{join}reset" if boot else f"no{join}reset", *args]
    for attempt in range(3):
        # Its output names the chip's MAC, so it stays here unless it failed.
        p = subprocess.run(cmd, capture_output=True, text=True)
        if p.returncode == 0:
            time.sleep(1 / SPEED)
            return
        time.sleep(2 / SPEED)
    tail = re.sub(r"(?:[0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2}", "(MAC)", "\n".join((p.stdout + p.stderr).split("\n")[-8:]))
    die(f"esptool {args[0]} failed three times:\n{tail}")


def read(at: int, size: int, boot: bool) -> bytes:
    f = HOME / "read.tmp"
    try:
        esptool("read_flash", hex(at), hex(size), str(f), boot=boot)
        data = f.read_bytes()
    finally:
        f.unlink(missing_ok=True)
    if len(data) != size:
        die("esptool read too little")
    return data


def write(at: int, data: bytes, boot: bool) -> None:
    f = HOME / "write.tmp"
    try:
        f.write_bytes(data)
        esptool("write_flash", hex(at), str(f), boot=False)   # esptool checks its hash
        if read(at, len(data), boot=boot) != data:
            die(f"what was written at {at:#x} doesn't read back the same")
    finally:
        f.unlink(missing_ok=True)


def now_on() -> dict:
    """What the bootloader would start, read from the flash."""
    otadata = read(OTADATA, 2 * SECTOR, boot=False)
    versions = [app(read(at, SECTOR, boot=i == 1))[0] for i, at in enumerate(SLOTS)]
    slot, sector = active(otadata)
    state = entries(otadata)[sector]["state"] if sector is not None else UNSET
    return {"otadata": otadata, "slot": slot, "version": versions[slot], "versions": versions,
            "state": STATES.get(state, "?")}


# ---- Commands that touch the flash ---------------------------------------------------


def load_backup() -> bytes:
    if not BACKUP.exists() or not STATE.exists():
        die("no backup yet: run backup first")
    data = BACKUP.read_bytes()
    if len(data) != FLASH or hashlib.sha256(data).hexdigest() != json.loads(STATE.read_text())["backup"]:
        die("backup.bin isn't the file that was backed up")
    return data


def plan_from(data: bytes) -> dict:
    try:
        return plan(data[TABLE:TABLE + 0xC00], data[OTADATA:OTADATA + 2 * SECTOR],
                    tuple(app(data[at:at + SECTOR])[0] for at in SLOTS))
    except ValueError as e:
        die(str(e))


def cmd_backup(_args) -> None:
    if BACKUP.exists():
        die(f"there is a backup already. Keep it: it is the way back. To take another, move {BACKUP} away first")
    print("Reading all 16 MB. The Gotchi's screen is off meanwhile; it restarts by itself after.", flush=True)
    part = HOME / "backup.part"
    esptool("read_flash", "0x0", hex(FLASH), str(part), boot=True)
    data = part.read_bytes()
    if len(data) != FLASH:
        die("the backup is too short")
    os.chmod(part, 0o600)
    p = plan_from(data)   # before it counts as a backup
    part.rename(BACKUP)
    STATE.write_text(json.dumps({"backup": hashlib.sha256(data).hexdigest()}))
    print(f"Backup done: {BACKUP} (private: it holds the Wi-Fi password and keys).")
    print(f"{RELEASE} is in slot {p['keep']} and stays there. The spike would go to slot {p['slot']} at {p['at']:#x}, "
          f"plus {len(p['writes'])} otadata sector(s). Nothing has been written.")


def spike_image() -> bytes:
    f = Path(__file__).resolve().with_name("cgotchi24a-spike.bin")
    sums = f.with_name("SHA256SUMS")
    if not f.exists() or not sums.exists():
        die("cgotchi24a-spike.bin and SHA256SUMS must be next to this script")
    image = f.read_bytes()
    want = {name.strip(" *"): sha for sha, name in (line.split(" ", 1) for line in sums.read_text().splitlines())}
    if hashlib.sha256(image).hexdigest() != want.get(f.name):
        die("cgotchi24a-spike.bin isn't the file that was built")
    if app(image) != (SPIKE, "muse-gadget") or len(image) > SLOT:
        die(f"cgotchi24a-spike.bin is {app(image)}, not the spike")
    return image


def cmd_flash(args) -> None:
    if not args.go:
        die("flashing needs Yash's explicit go, given right before it. Then add --go")
    image = spike_image()
    data = load_backup()
    p = plan_from(data)
    now = now_on()
    if now["version"] != RELEASE or now["slot"] != p["keep"]:
        die(f"the Gotchi starts {now['version']} from slot {now['slot']}, not as in the backup")
    if now["otadata"] != data[OTADATA:OTADATA + 2 * SECTOR]:
        die("the Gotchi was updated or flashed since the backup")
    print(f"Writing the spike to slot {p['slot']}, which isn't in use...", flush=True)
    write(p["at"], image, boot=False)
    items = list(p["writes"].items())
    for i, (at, sector) in enumerate(items):
        write(at, sector, boot=i == len(items) - 1)
    print(f"Done. The Gotchi now starts the spike. If that restarts before it reaches Muse, "
          f"{RELEASE} comes back by itself. Way back at any time: gotchi_spike.py back")


def cmd_back(_args) -> None:
    data = load_backup()
    p = plan_from(data)
    print(f"Naming {RELEASE} as the firmware to start...", flush=True)
    write(OTADATA, data[OTADATA:OTADATA + 2 * SECTOR], boot=False)
    print("Putting back what was in the other slot...", flush=True)
    write(p["at"], data[p["at"]:p["at"] + SLOT], boot=False)
    now = now_on()
    if now["version"] != RELEASE or now["slot"] != p["keep"]:
        die(f"the Gotchi would start {now['version']} from slot {now['slot']}")
    print(f"The Gotchi starts {RELEASE} again. Pairing, Wi-Fi and notes were never written.")
    g = Gotchi()
    ok = g.pump(lambda: g.hb and g.hb["wifi"] and g.hb["ws"], 180)
    print("It is on Wi-Fi and connected to Muse." if ok else "It hasn't reached Muse in 3 minutes: look at its screen.")


def cmd_status(_args) -> None:
    now = now_on()
    print(f"Starts {now['version'] or 'nothing known'} from slot {now['slot']} ({now['state']}). "
          f"Slots: {now['versions'][0] or '-'} / {now['versions'][1] or '-'}")


# ---- The log --------------------------------------------------------------------------

HB = re.compile(r"hb t=(\d+)s .*?wifi=(\w+) ws=(\w+) raw=\w+ ble=(\w+) "
                r"int=(\d+)K/(\d+)K dma=(\d+)K/(\d+)K psram=(\d+)K")
# Only the parts in brackets are kept, never a whole log line: those can hold network names and addresses.
EVENTS = [(k, re.compile(r)) for k, r in (
    ("held", r"TX paused: DMA headroom \(dma_free=(\d+) dma_largest=(\d+)\)"),
    ("noregister", r"could not build link.register: int=(\d+)/(\d+) dma=(\d+)/(\d+)"),
    ("recorded", r"recorded ([\d.]+)s"),
    ("held_note", r"saved a ([\d.]+)s note to send later \((\d+) waiting\)"),
    ("speaking", r"reply audio after ([\d.]+)s"),
    ("played", r"muse reply: ([\d.]+)s of audio"),
    ("turndone", r"turn done: (\d+) message"),
    ("failed", r"(turn|connect) failed: (?:.*?(-0x[0-9a-fA-F]+|errno \d+|HTTP \d+|ESP_ERR_\w+))?"),
    ("chatup", r"connected to VM .* in (\d+) ms"),
    ("note", r"note (saved|SAVED IN PART|NOT SAVED): ([\d.]+) s, .* (\d+) samples lost"),
    ("sent", r"note [0-9a-f]{8}, (\d+) bytes: (delivered|not delivered) \(\w+, HTTP (-?\d+)\)"),
    ("version", r"App version: +([\w.+-]+)"),
    ("reset", r"rst:(0x\w+) \((\w+)\)"),
    ("crash", r"(Guru Meditation|abort\(\) was called at PC 0x\w+|assert failed: \S+ [\w./-]+:\d+|assert failed)"),
    ("backtrace", r"Backtrace: *((?:0x[0-9a-f]+:0x[0-9a-f]+ ?)+)"),
    ("nomemory", r"[EW] \(\d+\) ([\w.]+): .*(?:[Nn]o memory|[Oo]ut of memory|NO_MEM|[Aa]lloc\w* failed|-0x7F00)"),
    ("bluetooth", r"E \(\d+\) (link\.ble\w*|link\.spike|link\.wifi|NimBLE|BLE_INIT|wifi|wifi_init): "),
    ("validated", r"(OTA image validated|OTA verify timed out)"),
)]
WORDS = re.compile(r"[\w .,:+-]{0,40}")


def clean(ev: object) -> dict | None:
    """An @spike line's numbers, yes/no values and short plain words. The firmware sends nothing else."""
    if not isinstance(ev, dict) or len(ev) > 30:
        return None
    for k, v in ev.items():
        if not WORDS.fullmatch(k) or not (v is None or isinstance(v, (bool, int))
                                          or isinstance(v, str) and WORDS.fullmatch(v)):
            return None
    return ev if isinstance(ev.get("ev"), str) else None


class Gotchi:
    def __init__(self, log=None) -> None:
        self.fd, self.buf, self.log = None, b"", log
        self.start = time.monotonic()
        self.heard = self.start
        self.hb: dict | None = None
        self.seen: list[tuple[float, str, object]] = []   # (time, kind, what)

    def now(self) -> float:
        return (time.monotonic() - self.start) * SPEED

    def keep(self, kind: str, what: object) -> None:
        self.seen.append((self.now(), kind, what))
        if self.log:
            self.log.write(json.dumps([round(self.now(), 1), kind, what]) + "\n")
            self.log.flush()

    def open(self) -> bool:
        ports = sorted(glob.glob(PORTS))
        if not ports:
            return False
        try:
            self.fd = os.open(ports[0], os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
            a = termios.tcgetattr(self.fd)
            a[0] = a[1] = a[3] = 0
            # The reset lines stay as they are on close, so this never restarts the Gotchi.
            a[2] = (a[2] & ~termios.HUPCL) | termios.CLOCAL | termios.CREAD
            a[6][termios.VMIN], a[6][termios.VTIME] = 1, 0
            termios.tcsetattr(self.fd, termios.TCSANOW, a)
            self.heard = time.monotonic()
            return True
        except (OSError, termios.error):
            self.close()
            return False

    def close(self) -> None:
        if self.fd is not None:
            os.close(self.fd)
        self.fd, self.buf = None, b""

    def reset(self) -> None:
        """A restart from outside, for a Gotchi that hangs: nothing in it would do that."""
        self.keep("host_reset", "hung")
        if self.fd is None and not self.open():
            return
        try:
            for bits, pause in ((termios.TIOCM_RTS, 0.2), (0, 0.5)):   # RTS alone holds the chip in reset
                fcntl.ioctl(self.fd, termios.TIOCMSET, struct.pack("i", bits))
                time.sleep(pause)
        except OSError:
            pass
        self.close()

    def send(self, text: str) -> None:
        data = text.encode()
        for _ in range(50):
            if self.fd is None and not self.open():
                time.sleep(0.2)
                continue
            try:
                data = data[os.write(self.fd, data):]
            except BlockingIOError:
                time.sleep(0.05)
            except OSError:
                self.close()
            if not data:
                return

    def handle(self, text: str) -> None:
        at = text.find("@spike ")
        if at >= 0:
            try:
                ev = clean(json.loads(text[at + 7:]))
            except ValueError:
                ev = None
            self.keep("spike", ev) if ev else self.keep("garbled", None)
            return
        m = HB.search(text)
        if m:
            up, wifi, ws, ble, *mem = m.groups()
            self.hb = {"up": int(up), "wifi": wifi == "up", "ws": ws == "up", "ble": ble, "at": self.now(),
                       "mem": [int(x) for x in mem]}
            self.keep("hb", [int(up), wifi == "up", ws == "up", *self.hb["mem"]])
            return
        for kind, rx in EVENTS:
            m = rx.search(text)
            if m:
                self.keep(kind, " ".join(g.strip() for g in m.groups() if g))
                if kind in ("crash", "reset"):
                    self.hb = None
                return

    def step(self) -> None:
        if b"\n" in self.buf:
            line, self.buf = self.buf.split(b"\n", 1)
            self.handle(re.sub(r"\x1b\[[0-9;]*m", "", line.decode("utf-8", "replace")).strip())
            return
        if self.fd is None and not self.open():
            time.sleep(0.3 / SPEED)
            return
        try:
            data = os.read(self.fd, 4096)
        except BlockingIOError:
            time.sleep(0.02 / SPEED)
            return
        except OSError:
            data = b""
        if data:
            self.heard = time.monotonic()
            self.buf = (self.buf + data)[-65536:]
        else:   # unplugged or restarting
            self.close()
            time.sleep(0.3 / SPEED)

    def quiet(self) -> float:
        return (time.monotonic() - self.heard) * SPEED

    def pump(self, done, secs: float) -> bool:
        end = self.now() + secs
        while self.now() < end:
            if done():
                return True
            self.step()
        return bool(done())

    def since(self, t: float, kind: str, ev: str | None = None) -> list:
        return [w for at, k, w in self.seen if at >= t and k == kind and (ev is None or w["ev"] == ev)]

    def ask(self, command: str, ev: str, secs: float = 10) -> dict | None:
        """Sends a command and waits for its answer, twice if need be: the USB log can lose a line."""
        for _ in range(2):
            t = self.now()
            self.send(f">spike{command}\n")
            if self.pump(lambda: self.since(t, "spike", ev), secs):
                return self.since(t, "spike", ev)[-1]
        return None


# ---- The tests --------------------------------------------------------------------------


class Stop(Exception):
    pass


class Run:
    def __init__(self, g: Gotchi, out) -> None:
        self.g, self.out = g, out
        self.results: list[tuple[str, str, str]] = []   # (verdict, test, what was seen)
        self.windows: list[dict] = []
        self.crashes = 0

    def say(self, text: str = "") -> None:
        print(text, flush=True)
        self.out.write(text + "\n")
        self.out.flush()

    def check(self, ok: bool | None, test: str, seen: str) -> None:
        verdict = "PASS" if ok else "not tested" if ok is None else "FAIL"
        self.results.append((verdict, test, seen))
        self.say(f"  {verdict}: {test}: {seen}")

    def ready(self, secs: float = 240) -> bool:
        """Wi-Fi, Link and a confirmed firmware, as read now."""
        t = self.g.now()
        while self.g.now() - t < secs:
            if self.g.pump(lambda: self.g.hb and self.g.hb["at"] > t and self.g.hb["wifi"] and self.g.hb["ws"], 30):
                s = self.g.ask(".safe", "safe")
                if s and s["why"] != "unconfirmed":
                    return True
                self.g.pump(lambda: False, 3)
            elif self.g.quiet() > 60:
                self.say("  Nothing heard for a minute; restarting it over USB.")
                self.g.reset()
        return False

    def trouble(self, t: float) -> bool:
        """Notes any crash since t and waits for the Gotchi to be back."""
        bad = self.g.since(t, "crash")
        if not bad:
            return False
        self.crashes += 1
        self.say("  CRASH: " + "; ".join(bad + self.g.since(t, "backtrace")))
        if self.crashes >= 4:
            raise Stop("four crashes: no point in going on")
        if not self.ready():
            raise Stop("it didn't come back after a crash")
        return True

    def window(self, mode=0, hold=2000, press=-1, away=0, during=None, quiet=False) -> dict | None:
        g = self.g
        g.send("w")   # awake, or Muse's own session stays closed
        g.pump(lambda: False, 1)
        t = g.now()
        g.send(f">spike.win={mode},{hold},{press},{away}\n")
        asked = t
        ended = lambda: g.since(t, "spike", "win") or g.since(t, "crash")
        ran = None
        while g.now() - t < 200 + away / 1000:
            if g.pump(ended, 5):
                break
            if not g.since(t, "spike", "s") and g.now() - asked > 8:
                g.send(f">spike.win={mode},{hold},{press},{away}\n")
                asked = g.now()
            if during and not ran and any(s["at"] == "ble_on" for s in g.since(t, "spike", "s")):
                ran = True
                during()
            if press < 0 and not ran:
                g.send("w")
            if g.quiet() > 60:
                break
        win = g.since(t, "spike", "win")
        if not win:
            stuck = g.since(t, "spike", "stuck")
            crashed = self.trouble(t)
            if not crashed:
                self.say("  The window never ended" + (f", stuck in {stuck[-1]['in']}" if stuck else ""))
                g.reset()
                if not self.ready():
                    raise Stop("it didn't come back after hanging")
            return None
        w = dict(win[-1])
        w["s"] = {s["at"]: s for s in g.since(t, "spike", "s") if s["n"] == w["n"]}
        w["press"] = (g.since(t, "spike", "press") or [None])[-1]
        w["t"] = t
        self.windows.append(w)
        if not quiet:
            a, b = w["s"].get("before"), w["s"].get("after")
            on = w["s"].get("ble_on")
            self.say("  window %d: start %s%s, stop %s, Wi-Fi %s, Link %s, Muse %s | internal/block KB before %s, "
                     "Bluetooth on %s, after %s" % (
                         w["n"], "ok" if w["start"] == 0 else "refused" if w["refused"] else w["start"],
                         " %d ms" % on["ms"] if on else "", "ok" if w["stop"] == 0 else w["stop"],
                         "%.1f s" % (w["join_ms"] / 1000) if w["joined"] else "NOT BACK",
                         "%.1f s" % (w["link_ms"] / 1000) if w["link"] else "NOT BACK",
                         "%.1f s" % (w["muse_ms"] / 1000) if w["muse"] else "NOT BACK",
                         *("%d/%d" % (s["i"] // 1024, s["ib"] // 1024) if s else "-" for s in (a, on, b))))
        return w

    def talk(self, name: str) -> None:
        """One Ask Muse turn, with the Mac's voice as the question."""
        g = self.g
        g.send("w")
        g.pump(lambda: False, 2)
        t = g.now()
        g.send("d")
        g.pump(lambda: False, 1)
        speak("What is two plus two? Answer in one word.")
        g.pump(lambda: False, 1)
        g.send("u")
        g.pump(lambda: g.since(t, "played") or g.since(t, "failed"), 90)
        g.pump(lambda: False, 3)
        done = bool(g.since(t, "turndone"))
        self.check(done and not g.since(t, "failed"), name,
                   "recorded %s s, %s" % ((g.since(t, "recorded") or ["?"])[-1], "answered" if done else
                                          "NOT answered (the Gotchi has to hear the Mac)"))
        self.trouble(t)

    def wait_safe(self, secs: float = 90) -> str:
        t, why = self.g.now(), "?"
        while self.g.now() - t < secs:
            s = self.g.ask(".safe", "safe")
            if s:
                why = s["why"]
                if s["safe"]:
                    return ""
            self.g.pump(lambda: False, 2)
        return why

    # -- in order --

    def hello(self) -> None:
        h = self.g.ask("?", "hello", 20)
        if not h:
            raise Stop("no answer. Is the spike on it? The Gotchi may also just have gone back to 1.10 by itself")
        if h["ver"] != SPIKE:
            raise Stop(f"the Gotchi runs {h['ver']}, not the spike")
        self.say("Spike running, up %d s. Waiting for Wi-Fi and Muse..." % (h["up_ms"] / 1000))
        if not self.ready():
            raise Stop("it never reached Muse, so it will go back to 1.10 at its next restart")
        self.g.ask(".mem", "s")

    def cycles(self, count: int, mode: int, name: str) -> None:
        got = []
        for i in range(count):
            if i % 10 == 5:
                self.g.send("m")   # plays its test sound: some load for the heap
                self.g.pump(lambda: False, 8)
            w = self.window(mode=mode)
            if w:
                got.append(w)
            if count >= 20 and i + 1 in (1, count // 2):
                self.talk("voice turn after window %d" % (i + 1))
        self.judge(got, count, name)

    def judge(self, got: list[dict], count: int, name: str) -> None:
        if not got:
            return self.check(False, name, "no window finished")
        ok = [w for w in got if w["start"] == 0 and w["adv"] and w["stop"] == 0]
        col = lambda at, k: [w["s"][at][k] for w in got if at in w["s"]]
        ms = lambda at: max(col(at, "ms") or [0])
        before = col("wifi_off", "ib")
        self.check(len(ok) == count and ms("ble_on") <= 3000 and ms("ble_off") <= 5000, f"{name}: Bluetooth starts",
                   "%d of %d, slowest start %d ms, stop %d ms, %d refused for memory" % (
                       len(ok), count, ms("ble_on"), ms("ble_off"), sum(w["refused"] for w in got)))
        self.check(min(before or [0]) >= 32 * 1024, f"{name}: room before the start",
                   "smallest largest-block %.1f KB with Wi-Fi off (need 30, want 32)" % (min(before or [0]) / 1024))
        back = [w for w in got if w["joined"] and w["link"] and w["muse"]]
        slow = [max(w[k] for w in got) / 1000 for k in ("join_ms", "link_ms", "muse_ms")]
        self.check(len(back) == count and slow[0] <= 30 and max(slow[1:]) <= 60, f"{name}: Wi-Fi, Link and Muse back",
                   "%d of %d, slowest %.1f / %.1f / %.1f s" % (len(back), count, *slow))
        dma = col("after", "d")
        self.check(min(dma or [0]) >= 16 * 1024, f"{name}: Link's DMA memory after",
                   "lowest %.1f KB (need 16)" % (min(dma or [0]) / 1024))
        self.check(all(w["heap_ok"] for w in got), f"{name}: heap intact", "%d windows" % len(got))
        if len(got) >= 20:
            edge = len(got) // 4
            # Medians of the first and last quarter, so that one busy moment doesn't decide.
            drop = lambda k: (statistics.median(col("wifi_off", k)[1:edge + 1]) -
                              statistics.median(col("wifi_off", k)[-edge:])) / 1024
            self.check(drop("i") <= 1 and drop("ib") <= 4, f"{name}: no leak or fragmentation",
                       "free memory fell %.1f KB, largest block %.1f KB over the run" % (drop("i"), drop("ib")))

    def presses(self) -> None:
        self.g.send(">spike.mode=note\n")
        self.g.pump(lambda: False, 2)
        names = ("closing Muse", "stopping Wi-Fi", "starting Bluetooth", "advertising")
        for stage_no, what in enumerate(names):
            seen, ok = [], True
            for _ in range(2):
                w = self.window(press=stage_no, hold=5000, quiet=True)
                p = w and w["press"]
                good = bool(p and p["recorded"] and 0 <= p["ms"] < 320 and p["lost"] == 0 and w["joined"])
                ok = ok and good
                seen.append("recording after %s ms, %s samples lost, radio given up after %s ms" % (
                    p["ms"], p["lost"], w["cut_ms"]) if p else "no answer")
            self.check(ok, f"press while {what}", "; ".join(seen))

    def no_network(self) -> None:
        w = self.window(away=25000)
        self.check(bool(w and w["joined"] and w["link"] and w["muse"]), "a window with 25 s without a network after",
                   "came back" if w and w["joined"] else "did not come back")

    def record(self, secs: float, text: str) -> None:
        self.g.send("w")
        self.g.pump(lambda: False, 1)
        self.g.send(">spike.rec\n")
        self.g.pump(lambda: False, 1.5)
        speak(text)
        self.g.pump(lambda: False, secs)

    def safe_while_recording(self) -> None:
        g = self.g
        t = g.now()
        self.record(1, "This is a CGotchi test note. Ignore it.")
        s = g.ask(".safe", "safe")
        k = g.ask(".relay=3000,0", "kept")
        g.send(">spike.rec\n")
        g.pump(lambda: g.since(t, "note"), 30)
        g.pump(lambda: any("delivered" in x and "not" not in x for x in g.since(t, "sent")), 60)
        note = (g.since(t, "note") or ["none"])[-1]
        sent = any("delivered" in x and "not" not in x for x in g.since(t, "sent"))
        self.check(bool(s and not s["safe"] and k and not g.since(t, "reset") and note.startswith("saved")),
                   "a recording blocks the restart",
                   "said '%s', restart refused: '%s', note %s, %s" % (
                       s and s["why"], k and k["why"], note, "delivered" if sent else "NOT delivered yet"))

    def safe_while_held(self) -> None:
        g = self.g
        g.send(">spike.mode=ask\n")
        g.pump(lambda: False, 2)
        said: list = []

        def during() -> None:
            self.record(0.5, "What is three plus three? Answer in one word.")
            g.send(">spike.rec\n")
            g.pump(lambda: False, 4)
            said.append(g.ask(".safe", "safe"))

        t = g.now()
        w = self.window(hold=8000, away=30000, during=during)
        later = self.wait_safe()
        g.pump(lambda: g.since(t, "turndone"), 60)
        self.check(bool(w and said and said[0] and said[0]["why"] == "ask-muse-held" and not later),
                   "an Ask Muse question held in memory blocks the restart",
                   "said '%s' during, '%s' once sent; %s" % (
                       said[0]["why"] if said and said[0] else "?", later or "safe",
                       "answered" if g.since(t, "turndone") else "no answer seen"))

    def relay(self, hold: int, crash: bool, record: bool) -> None:
        g = self.g
        name = "relay boot that crashes" if crash else "relay boot with a recording in it" if record else "relay boot"
        g.send(">spike.mode=note\n")
        self.ready(120)
        self.wait_safe()
        t = g.now()
        g.send(f">spike.relay={hold},{int(crash)}\n")
        up = g.pump(lambda: any(s["at"] == "relay_ble_on" for s in g.since(t, "spike", "s")), 60)
        if record and up:
            self.record(1, "This is the second CGotchi test note. Ignore it.")
            g.pump(lambda: g.since(t, "spike", "relay_wait"), 20)
            g.send(">spike.rec\n")
        elif crash:
            g.pump(lambda: g.since(t, "crash"), 30)
        else:
            g.pump(lambda: g.since(t, "spike", "relay"), hold / 1000 + 20)
        back = self.ready()
        h = g.ask("?", "hello") or {}
        r = (g.since(t, "spike", "relay") or [None])[-1]
        mem = [s for s in g.since(t, "spike", "s") if s["at"].startswith("relay")]
        ok = bool(up and back and h.get("relay") is False and (crash or r and r["start"] == 0 and r["stop"] == 0))
        seen = "Bluetooth %s, back to a normal start: %s" % (
            "up %d s after the restart" % (mem[-1]["ms"] / 1000 + 0) if up and mem else "NOT seen", back and not h.get("relay"))
        if mem:
            seen = "%s; internal/block KB %s" % (seen, ", ".join(
                "%s %d/%d" % (s["at"][6:], s["i"] // 1024, s["ib"] // 1024) for s in mem))
        if record:
            note = (g.since(t, "note") or ["none"])[-1]
            ok = ok and note.startswith("saved")
            g.pump(lambda: g.since(t, "sent"), 60)
            seen += "; note %s, %s" % (note, (g.since(t, "sent") or ["not sent yet"])[-1])
        self.check(ok, name, seen)
        if not back:
            raise Stop("it didn't come back from a relay boot")

    def squeezed(self) -> None:
        g = self.g
        for mode, name in ((0, "too little memory: the start is refused"),
                           (2, "too little memory: a start that fails is survived")):
            g.send(">spike.mode=ask\n")
            t = g.now()
            s = g.ask(".squeeze=12000", "s")
            w = self.window(mode=mode)
            g.ask(".squeeze=0", "s")
            crashed = bool(g.since(t, "crash"))
            if mode == 0:
                ok = bool(w and w["refused"])
            else:
                # A start that works after all is no failure: the squeeze just wasn't enough.
                ok = None if w and w["start"] == 0 else bool(w and w["start"] not in (0, 259) and not crashed)
            self.check(ok, name, "largest block %s KB, start %s, refused %s, crashed %s" % (
                s["ib"] // 1024 if s else "?", w and w["start"], w and w["refused"], crashed))
            if not self.ready(90):
                g.reset()
                self.ready()

    def table(self) -> None:
        self.say("\nMEMORY in KB over all windows: lowest / middle / highest")
        self.say("%-10s %5s %17s %17s %17s %17s %9s" % ("stage", "count", "internal free", "internal block",
                                                       "DMA free", "DMA block", "lowest DMA"))
        for at in ("before", "closed", "wifi_off", "ble_on", "ble_held", "ble_off", "wifi_on", "joined", "link",
                   "muse", "after"):
            rows = [w["s"][at] for w in self.windows if at in w["s"] and not w["refused"]]
            if rows:
                cells = []
                for k in ("i", "ib", "d", "db"):
                    v = [r[k] / 1024 for r in rows]
                    cells.append("%.0f / %.0f / %.0f" % (min(v), statistics.median(v), max(v)))
                self.say("%-10s %5d %17s %17s %17s %17s %9.0f" % (at, len(rows), *cells,
                                                                 min(r["dl"] for r in rows) / 1024))

    def all(self, windows: int, deinit: int) -> None:
        g = self.g
        self.hello()
        g.send(">spike.mode=ask\n")
        self.say("\n1. An ordinary voice turn first")
        self.talk("voice turn before any window")
        for n, (title, test) in enumerate((
                (f"{windows} windows: Wi-Fi stopped", lambda: self.cycles(windows, 0, "R1/R5 Wi-Fi stopped")),
                (f"{deinit} windows: Wi-Fi's driver freed too", lambda: self.cycles(deinit, 1, "R1/R5 driver freed")),
                ("A voice turn after them", lambda: self.talk("voice turn after all windows")),
                ("Presses in the middle of a window", self.presses),
                ("No network for a while", self.no_network),
                ("Restart refused while recording", self.safe_while_recording),
                ("Restart refused while Ask Muse audio waits", self.safe_while_held),
                ("Relay boot", lambda: self.relay(5000, False, False)),
                ("Relay boot again", lambda: self.relay(5000, False, False)),
                ("Relay boot with a recording", lambda: self.relay(15000, False, True)),
                ("Relay boot that crashes", lambda: self.relay(3000, True, False)),
                ("Too little memory", self.squeezed)), 2):
            self.say(f"\n{n}. {title} ({g.now() / 60:.0f} min so far)")
            test()

    def finish(self) -> None:
        g = self.g
        g.send(">spike.squeeze=0\n")
        g.send(">spike.mode=back\n")
        g.pump(lambda: False, 2)
        e = g.ask(".end", "end")
        self.say("\nSpike settings removed: %s" % bool(e and e["ok"]))
        self.table()
        self.say("\nRESULT")
        for r in self.results:
            self.say("  %-10s %s: %s" % r)
        unexpected = [c for c in g.since(0, "crash")]
        self.say("Crashes in all: %d (1 is the one asked for)" % len(unexpected))
        for c, b in zip(unexpected, g.since(0, "backtrace") + [""] * len(unexpected)):
            self.say("  %s | %s" % (c, b))
        for kind in ("held", "noregister", "nomemory", "bluetooth", "garbled", "host_reset"):
            n = len(g.since(0, kind))
            if n:
                self.say("Logged '%s' %d times" % (kind, n))


def speak(text: str) -> None:
    say = shutil.which("say")
    if say and SPEED == 1:
        subprocess.run([say, text])


def cmd_run(args) -> None:
    stamp = time.strftime("%Y%m%d-%H%M")
    with open(HOME / f"result-{stamp}.txt", "w") as out, open(HOME / f"events-{stamp}.jsonl", "w") as log:
        g = Gotchi(log)
        r = Run(g, out)
        r.say(f"CGOTCHI-24A spike, R1 and R5, {time.strftime('%Y-%m-%d %H:%M')}")
        try:
            r.all(args.windows, args.deinit)
        except Stop as e:
            r.say(f"\nSTOPPED EARLY: {e}")
        except KeyboardInterrupt:
            r.say("\nSTOPPED by hand")
        r.finish()
        g.close()
        print(f"\nSaved: {out.name} and {log.name}. Next: gotchi_spike.py back")


def main() -> None:
    os.umask(0o077)
    HOME.mkdir(mode=0o700, exist_ok=True)
    os.chmod(HOME, 0o700)
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    for name, fn in (("backup", cmd_backup), ("flash", cmd_flash), ("run", cmd_run), ("back", cmd_back),
                     ("status", cmd_status)):
        p = sub.add_parser(name)
        p.set_defaults(fn=fn)
        if name == "flash":
            p.add_argument("--go", action="store_true", help="Yash said go, just now")
        if name == "run":
            p.add_argument("--windows", type=int, default=50)
            p.add_argument("--deinit", type=int, default=10)
    args = ap.parse_args()
    args.fn(args)


if __name__ == "__main__":
    main()
