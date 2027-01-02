"""SPIKE ONLY (CGOTCHI-24A): backup, flash and way back with the files that were really built, on a pretend flash.

    python tests/spike24a_rehearsal.py DIR    DIR holds cgotchi24a-spike.bin, SHA256SUMS and gotchi_spike.py
"""

import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tests import test_spike24a_tool as t   # noqa: E402

gs, built = t.gs, Path(sys.argv[1]).resolve()
spike = (built / "cgotchi24a-spike.bin").read_bytes()
with tempfile.TemporaryDirectory() as tmp:
    d = Path(tmp)
    (d / "esptool.py").write_text(t.FAKE_ESPTOOL)
    (d / "port").touch()
    for name, otadata in (("never updated", t.BLANK * 2),
                          ("1.10 in slot 0", gs.entry(3, gs.VALID) + gs.entry(2, gs.VALID)),
                          ("1.10 in slot 1", gs.entry(1, gs.VALID) + gs.entry(2, gs.VALID))):
        slot = gs.active(otadata)[0]
        before = t.flash((gs.RELEASE, "999.1.9") if slot == 0 else ("999.1.9", gs.RELEASE), otadata)
        flash, home = d / name, d / ("home " + name)
        flash.write_bytes(before)
        env = {**os.environ, "SPIKE_HOME": str(home), "SPIKE_PORTS": str(d / "port"), "SPIKE_SPEED": "2000",
               "ESPTOOL": f"{sys.executable} {d / 'esptool.py'}", "FAKE_FLASH": str(flash)}

        def tool(*args: str) -> None:
            p = subprocess.run([sys.executable, str(built / "gotchi_spike.py"), *args], env=env, text=True,
                               capture_output=True)
            assert p.returncode == 0, p.stdout + p.stderr

        tool("backup")
        assert flash.read_bytes() == before, "a backup wrote something"
        tool("flash", "--go")
        now = flash.read_bytes()
        at = gs.SLOTS[1 - slot]
        assert now[at:at + len(spike)] == spike and gs.active(now[gs.OTADATA:gs.OTADATA + 0x2000])[0] == 1 - slot
        kept = gs.SLOTS[slot]
        assert now[kept:kept + gs.SLOT] == before[kept:kept + gs.SLOT], "the slot with 1.10 changed"
        assert now[:gs.OTADATA] == before[:gs.OTADATA] and now[0x1F000:0x20000] == before[0x1F000:0x20000]
        assert now[0x820000:] == before[0x820000:], "the notes changed"
        tool("back")
        assert flash.read_bytes() == before, "not as it was"
        print(f"{name}: backup, flash and way back ok")

# The real esptool has to take the script's arguments: without a Gotchi it may only miss the port.
if len(sys.argv) > 2:
    with tempfile.TemporaryDirectory() as tmp:
        (Path(tmp) / "ttyNONE").touch()
        os.environ["ESPTOOL"] = sys.argv[2]
        gs.HOME, gs.PORTS, gs.SPEED = Path(tmp), str(Path(tmp) / "ttyNONE"), 100.0
        for args in (("read_flash", "0x0", "0x1000", f"{tmp}/x"), ("write_flash", "0x1e000", str(built / "SHA256SUMS"))):
            try:
                gs.esptool(*args, boot=True)
            except SystemExit as e:
                text = str(e)
                assert "sage:" not in text and "nvalid" not in text and "No such option" not in text, text
                assert "port" in text.lower() or "open" in text.lower(), text
            else:
                raise AssertionError("it can't have worked")
        print("the real esptool takes the arguments")
