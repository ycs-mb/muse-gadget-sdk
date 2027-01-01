#!/usr/bin/env python3
"""CGOTCHI-22C: transcribe new notes, write digest markdown, delete audio only after success.
Uses local `whisper` or `faster-whisper` CLI if present; else marks pending, deletes nothing.
Usage: transcribe_digest.py [notes_dir] [digest_dir]
Env: DICTAPHONE_DIR, DICTAPHONE_DIGEST_DIR, WHISPER_CMD (override, e.g. 'whisper --model tiny')
"""
import os, shutil, subprocess, sys
from datetime import datetime
from pathlib import Path

NOTES = Path(os.environ.get("DICTAPHONE_DIR", sys.argv[1] if len(sys.argv) > 1 else "~/SheldonExchange/notes")).expanduser()
DIGEST = Path(os.environ.get("DICTAPHONE_DIGEST_DIR", sys.argv[2] if len(sys.argv) > 2 else "~/SheldonExchange/notes-digest")).expanduser()

def transcriber():
    if os.environ.get("WHISPER_CMD"):
        return os.environ["WHISPER_CMD"].split()
    for cmd in ("whisper", "faster-whisper"):
        if shutil.which(cmd):
            return [cmd]
    return None

def transcribe(cmd, audio: Path) -> str | None:
    """Run CLI expecting <stem>.txt beside output dir; return text or None."""
    out = audio.parent / ".transcribe-out"; out.mkdir(exist_ok=True)
    args = cmd + [str(audio), "--output_dir", str(out), "--output_format", "txt"]
    try:
        r = subprocess.run(args, capture_output=True, text=True, timeout=1800)
    except (OSError, subprocess.TimeoutExpired):
        return None
    txt = out / (audio.stem + ".txt")
    if r.returncode == 0 and txt.exists() and txt.read_text().strip():
        return txt.read_text().strip()
    return None

def main():
    DIGEST.mkdir(parents=True, exist_ok=True)
    cmd = transcriber()
    notes = sorted(NOTES.glob("*/*.opus")) if NOTES.exists() else []
    done, pending = [], []
    for audio in notes:
        if cmd is None:
            pending.append((audio, "no local transcriber (whisper/faster-whisper) found"))
            continue
        text = transcribe(cmd, audio)
        if text is None:
            pending.append((audio, "transcription failed/empty"))
            continue
        day = audio.parent.name
        digest = DIGEST / f"{day}.md"
        entry = f"\n## {audio.stem}\n\n{text}\n"
        with digest.open("a") as f:
            if digest.stat().st_size == 0:
                f.write(f"# Dictaphone notes {day}\n")
            f.write(entry)
        audio.unlink()  # only after successful transcript written
        meta = audio.with_suffix(".json")
        if meta.exists(): meta.unlink()
        done.append(audio.stem)
    print(f"transcribed: {len(done)} {done}")
    for a, why in pending:
        print(f"PENDING {a} — {why} (audio kept)")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
