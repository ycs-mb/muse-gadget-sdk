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

"""Ogg Opus files from muse_ogg.c, read back page by page (RFC 3533, RFC 7845)."""

from __future__ import annotations

import os
import shlex
import shutil
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]

FIRST, LAST = 2, 4   # page flags
MAX_PACKET = 400
FRAME = 2880   # 60 ms


def crc(data: bytes) -> int:
    value = 0
    for byte in data:
        value ^= byte << 24
        for _ in range(8):
            value = (value << 1 ^ (0x04C11DB7 if value >> 31 else 0)) & 0xFFFFFFFF
    return value


class Page:
    def __init__(self, data: bytes, at: int) -> None:
        magic, version, self.flags, self.granule, self.serial, self.number, checksum, segments = struct.unpack_from(
            "<4sBBqIIIB", data, at)
        assert magic == b"OggS" and version == 0, f"no page at {at}"
        lacing = data[at + 27:at + 27 + segments]
        body = at + 27 + segments
        self.end = body + sum(lacing)
        assert len(lacing) == segments and self.end <= len(data), f"page at {at} is cut short"
        raw = data[at:self.end]
        assert checksum == crc(raw[:22] + bytes(4) + raw[26:]), f"bad checksum at {at}"
        self.packets = []
        packet = b""
        for size in lacing:
            packet += data[body:body + size]
            body += size
            if size < 255:
                self.packets.append(packet)
                packet = b""
        self.complete = not lacing or lacing[-1] < 255


def pages(data: bytes) -> list[Page]:
    found = []
    at = 0
    while at < len(data):
        found.append(Page(data, at))
        at = found[-1].end
    return found


def content(n: int, size: int) -> bytes:
    return bytes((n * 17 + i) & 0xFF for i in range(size))


class OggTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cc = shlex.split(os.environ.get("CC", "cc"))
        if not cc or shutil.which(cc[0]) is None:
            raise unittest.SkipTest("C compiler not available")
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.binary = Path(cls.tmp.name) / "muse_ogg_harness"
        command = [*cc, "-g", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "components" / "muse"),
                   str(ROOT / "tests" / "muse_ogg_harness.c"), str(ROOT / "components" / "muse" / "muse_ogg.c"),
                   "-o", str(cls.binary)]
        # Without the sanitizers' runtimes, plain.
        proc = subprocess.run([*command, "-fsanitize=address,undefined", "-fno-sanitize-recover=all"],
                              text=True, capture_output=True)
        if proc.returncode:
            proc = subprocess.run(command, text=True, capture_output=True)
        if proc.returncode:
            raise AssertionError(f"C harness failed to compile:\n{proc.stdout}\n{proc.stderr}")

    def write(self, sizes: list[int], samples: int | None = None, pre_skip: int = 312, serial: int = 0x89ABCDEF,
              rate: int = 16000, sink_calls: int = 1 << 30) -> tuple[bytes, str]:
        """The stream, and what begin, each packet and end returned."""
        if samples is None:
            samples = len(sizes) * FRAME - pre_skip
        proc = subprocess.run([str(self.binary), str(serial), str(rate), str(pre_skip), str(samples), str(sink_calls),
                               *(f"{size}:{FRAME}" for size in sizes)], capture_output=True, timeout=30)
        self.assertEqual(proc.returncode, 0, proc.stderr.decode())
        return proc.stdout, proc.stderr.decode()

    def check_stream(self, sizes: list[int], **kwargs) -> list[Page]:
        """What holds for every stream; returns its audio pages."""
        data, returned = self.write(sizes, **kwargs)
        self.assertEqual(returned, "1" * (len(sizes) + 2))
        found = pages(data)
        self.assertEqual([page.number for page in found], list(range(len(found))))
        self.assertEqual({page.serial for page in found}, {0x89ABCDEF})
        self.assertEqual([page.flags for page in found], [FIRST] + [0] * (len(found) - 2) + [LAST])
        self.assertTrue(all(page.complete for page in found))
        self.assertEqual([p for page in found[2:] for p in page.packets],
                         [content(n, size) for n, size in enumerate(sizes)])
        granules = [page.granule for page in found]
        self.assertEqual(granules, sorted(granules))
        return found[2:]

    def test_headers(self) -> None:
        data, _ = self.write([40], pre_skip=312, rate=16000)
        head, tags = pages(data)[:2]
        self.assertEqual(head.packets, [struct.pack("<8sBBHIhB", b"OpusHead", 1, 1, 312, 16000, 0, 0)])
        self.assertEqual(len(tags.packets), 1)
        magic, size = struct.unpack_from("<8sI", tags.packets[0])
        self.assertEqual(magic, b"OpusTags")
        self.assertEqual(tags.packets[0][12 + size:], bytes(4))   # no comments
        self.assertEqual((head.granule, tags.granule), (0, 0))

    def test_pages(self) -> None:
        for count in (1, 15, 16, 17, 32, 33, 100):
            with self.subTest(count=count):
                audio = self.check_stream([120] * count)
                # The last page always has packets, also when they come out even.
                self.assertEqual([len(page.packets) for page in audio], [16] * ((count - 1) // 16) +
                                 [(count - 1) % 16 + 1])
                done = 0
                for page in audio:
                    done += len(page.packets)
                    self.assertEqual(page.granule, done * FRAME)

    def test_packet_sizes(self) -> None:
        self.check_stream([1, 254, 255, 256, 399, MAX_PACKET, 255, 255, 2])
        self.check_stream([MAX_PACKET] * 33)   # a page as large as it gets
        self.check_stream([255] * 33)          # and each with an empty segment at its end

    def test_bad_packets(self) -> None:
        data, returned = self.write([100, 0, 101, MAX_PACKET + 1, 102])
        self.assertEqual(returned, "1101011")
        self.assertEqual([len(p) for p in pages(data)[2].packets], [100, 101, 102])

    def test_end(self) -> None:
        # Played: the granule less the pre-skip, so the padding in the last packet isn't.
        for samples in (1, 2 * FRAME - 312, 2 * FRAME, 20 * FRAME - 1000, 20 * FRAME - 312):
            with self.subTest(samples=samples):
                packets = (samples + 312 + FRAME - 1) // FRAME
                audio = self.check_stream([50] * packets, samples=samples)
                self.assertEqual(audio[-1].granule - 312, samples)
        # It can't claim more than there is.
        self.assertEqual(self.check_stream([50] * 3, samples=10**6)[-1].granule, 3 * FRAME)

    def test_empty(self) -> None:
        audio = self.check_stream([], samples=0)
        self.assertEqual((len(audio), audio[0].packets, audio[0].granule), (1, [], 0))

    def test_cut_short(self) -> None:
        """Without its end, a stream is good up to its last whole page: no packet goes on in the next one."""
        data, _ = self.write([300] * 50)
        for page in pages(data):
            before = pages(data[:page.end])
            self.assertEqual(len(before), page.number + 1)
            self.assertTrue(before[-1].complete)

    def test_sink_fails(self) -> None:
        whole, all_good = self.write([200] * 40)
        for calls in range(10):   # two for each page: header and body
            with self.subTest(calls=calls):
                data, returned = self.write([200] * 40, sink_calls=calls)
                self.assertTrue(whole.startswith(data) and data != whole)
                self.assertRegex(returned, "^1*0+$")   # once it failed, it stays failed
                self.assertEqual(len(returned), len(all_good))


if __name__ == "__main__":
    unittest.main()
