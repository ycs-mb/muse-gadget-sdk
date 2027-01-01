#!/usr/bin/env python3
"""CGOTCHI dictaphone worker: transcribe received notes, write digest + outbox.

Idempotent by note id, driven by the durable ledger (note_ledger.py):
  received -> processing -> transcribed -> done
The transcript is persisted in the ledger before the digest/outbox appends;
digest entries carry a `<!-- note:<id> -->` marker and outbox lines are
deduped by note id, both appended with fsync. Audio is deleted only after
digest + outbox are committed and the ledger says "done". A crash at any
point therefore re-runs without duplicating the digest entry or outbox line,
and a leftover audio file for a "done" note is simply cleaned up.

Outbox: <digest_dir>/outbox.jsonl (override DICTAPHONE_OUTBOX / config
"outbox"). One JSON line per note for the side-chat poster, which must dedupe
by note_id on its side too. Partial recordings are marked in both outputs.

Uses local `whisper`/`faster-whisper` CLI if present (or WHISPER_CMD override);
otherwise notes stay PENDING and audio is kept.

Usage: transcribe_digest.py [--watch] [notes_dir] [digest_dir]
  --watch: poll forever (LaunchAgent worker; DICTAPHONE_POLL_SECONDS, def. 15)
Config: DICTAPHONE_CONFIG JSON (dir, digest_dir, outbox) or env
DICTAPHONE_DIR / DICTAPHONE_DIGEST_DIR / DICTAPHONE_OUTBOX.
"""
import hashlib, json, os, shlex, shutil, subprocess, sys, tempfile, time
from datetime import datetime, timezone
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from note_ledger import Ledger, append_fsync, ensure_private_dir, fsync_dir

STALE_CLAIM_SECONDS = 3600


def resolve_paths(argv):
    cfg = {}
    p = os.environ.get("DICTAPHONE_CONFIG")
    if p and Path(p).exists():
        cfg = json.loads(Path(p).read_text())
    notes = Path(os.environ.get("DICTAPHONE_DIR",
                 argv[0] if argv else cfg.get("dir", "~/SheldonExchange/notes"))).expanduser()
    digest = Path(os.environ.get("DICTAPHONE_DIGEST_DIR",
                  argv[1] if len(argv) > 1 else cfg.get("digest_dir", "~/SheldonExchange/notes-digest"))).expanduser()
    outbox = Path(os.environ.get("DICTAPHONE_OUTBOX",
                  cfg.get("outbox", str(digest / "outbox.jsonl")))).expanduser()
    return notes, digest, outbox


def transcriber():
    if os.environ.get("WHISPER_CMD"):
        return shlex.split(os.environ["WHISPER_CMD"])
    for cmd in ("whisper", "faster-whisper"):
        if shutil.which(cmd):
            return [cmd]
    return None


def transcribe(cmd, audio: Path):
    """Run CLI in a fresh private temp dir; return text or None.

    A fresh directory per note means a stale .txt can never satisfy the
    success check for a later run.
    """
    with tempfile.TemporaryDirectory(prefix="dictaphone-") as td:
        os.chmod(td, 0o700)
        out = Path(td)
        args = cmd + [str(audio), "--output_dir", str(out), "--output_format", "txt"]
        try:
            r = subprocess.run(args, capture_output=True, text=True, timeout=1800)
        except (OSError, subprocess.TimeoutExpired):
            return None
        txt = out / (audio.stem + ".txt")
        if r.returncode == 0 and txt.exists() and txt.read_text().strip():
            return txt.read_text().strip()
    return None


def find_audio(notes: Path, note_id: str, entry: dict):
    day = entry.get("day")
    if day:
        candidate = notes / day / f"{note_id}.opus"
        if candidate.exists():
            return candidate
    if notes.exists():
        for f in sorted(notes.glob(f"*/{note_id}.opus")):
            return f
    return None


def backfill(notes: Path, entries: dict) -> None:
    """Register pre-ledger audio files (with sidecar metadata if present)."""
    if not notes.exists():
        return
    for audio in sorted(notes.glob("*/*.opus")):
        note_id = audio.stem
        if note_id in entries:
            continue
        meta = {}
        sidecar = audio.with_suffix(".json")
        if sidecar.exists():
            try:
                meta = json.loads(sidecar.read_text())
            except ValueError:
                meta = {}
        data = audio.read_bytes()
        entries[note_id] = {
            "id": note_id, "note_id": note_id,
            "sha256": meta.get("sha256") or hashlib.sha256(data).hexdigest(),
            "bytes": len(data), "state": "received",
            "day": meta.get("day") or audio.parent.name,
            "partial": bool(meta.get("partial", False)),
            "timestamp": meta.get("timestamp"),
            "recorded_at": meta.get("recorded_at"),
            "duration_ms": meta.get("duration_ms"),
            "received_at": meta.get("received_at"),
        }


def digest_append(digest_dir: Path, entry: dict, text: str) -> Path:
    """Append the digest entry unless its note-id marker is already present."""
    day = entry.get("day") or datetime.now(timezone.utc).strftime("%Y-%m-%d")
    digest = digest_dir / f"{day}.md"
    marker = f"<!-- note:{entry['note_id']} -->"
    if digest.exists() and marker in digest.read_text():
        return digest
    heading = f"## {entry['note_id']}"
    if entry.get("recorded_at"):
        heading += f" — {entry['recorded_at']}"
    if entry.get("partial"):
        heading += " (partial)"
    parts = [f"\n{heading}\n{marker}\n"]
    if entry.get("partial"):
        parts.append("\n> Partial recording — transcript may be incomplete.\n")
    parts.append(f"\n{text}\n")
    if not digest.exists() or digest.stat().st_size == 0:
        parts.insert(0, f"# Dictaphone notes {day}\n")
    append_fsync(digest, "".join(parts))
    return digest


def outbox_append(outbox: Path, entry: dict, text: str, digest_file: Path) -> None:
    """Append one outbox JSON line unless this note id is already present."""
    note_id = entry["note_id"]
    if outbox.exists():
        for line in outbox.read_text().splitlines():
            try:
                if json.loads(line).get("note_id") == note_id:
                    return
            except ValueError:
                continue
    record = {
        "id": note_id, "note_id": note_id,
        "day": entry.get("day"),
        "recorded_at": entry.get("recorded_at"),
        "timestamp": entry.get("timestamp"),
        "duration_ms": entry.get("duration_ms"),
        "partial": bool(entry.get("partial", False)),
        "transcript": text,
        "digest_file": str(digest_file),
        "queued_at": datetime.now(timezone.utc).isoformat(),
    }
    append_fsync(outbox, json.dumps(record) + "\n")


def cleanup_audio(audio) -> None:
    if audio is None:
        return
    for f in (audio, audio.with_suffix(".json")):
        try:
            f.unlink()
        except OSError:
            pass
    fsync_dir(audio.parent)


def run_once(notes: Path, digest_dir: Path, outbox: Path):
    os.umask(0o077)
    ensure_private_dir(notes)
    ensure_private_dir(digest_dir)
    ledger = Ledger(notes)
    cmd = transcriber()
    done, pending = [], []

    with ledger.locked() as entries:
        backfill(notes, entries)
        ledger.save(entries)
        work = sorted(entries.keys())

    for note_id in work:
        # Claim / inspect under the lock; transcribe outside it.
        with ledger.locked() as entries:
            entry = entries.get(note_id)
            if entry is None:
                continue
            audio = find_audio(notes, note_id, entry)
            if entry.get("state") == "done":
                cleanup_audio(audio)  # crash after done, before unlink
                continue
            text = entry.get("transcript")
            claim = False
            if not text:
                if audio is None:
                    pending.append((note_id, "audio missing and no transcript in ledger"))
                    continue
                if cmd is None:
                    pending.append((note_id, "no local transcriber (whisper/faster-whisper) found"))
                    continue
                if entry.get("state") == "processing":
                    claimed_at = entry.get("claimed_at_epoch", 0)
                    if time.time() - claimed_at < STALE_CLAIM_SECONDS:
                        pending.append((note_id, "already processing"))
                        continue
                entry["state"] = "processing"
                entry["claimed_at_epoch"] = time.time()
                ledger.save(entries)
                claim = True
            entry_snapshot = dict(entry)

        if claim:
            text = transcribe(cmd, audio)
            with ledger.locked() as entries:
                entry = entries[note_id]
                if text is None:
                    entry["state"] = "received"
                    entry["attempts"] = entry.get("attempts", 0) + 1
                    entry["last_error"] = "transcription failed/empty"
                    ledger.save(entries)
                    pending.append((note_id, "transcription failed/empty"))
                    continue
                entry["transcript"] = text
                entry["state"] = "transcribed"
                entry["transcribed_at"] = datetime.now(timezone.utc).isoformat()
                ledger.save(entries)  # transcript durable before delivery
                entry_snapshot = dict(entry)

        # Delivery under the lock: digest + outbox + done + audio cleanup are
        # serialised against receiver retries and any second worker.
        with ledger.locked() as entries:
            entry = entries[note_id]
            if entry.get("state") == "done":
                cleanup_audio(find_audio(notes, note_id, entry))
                continue
            text = entry.get("transcript") or text
            digest_file = digest_append(digest_dir, entry, text)
            outbox_append(outbox, entry, text, digest_file)
            entry["state"] = "done"
            entry["delivered_at"] = datetime.now(timezone.utc).isoformat()
            ledger.save(entries)
            cleanup_audio(find_audio(notes, note_id, entry))
            done.append(note_id)

    print(f"transcribed: {len(done)} {done}", flush=True)
    for note_id, why in pending:
        print(f"PENDING {note_id} — {why} (audio kept)", flush=True)
    return 0


def main(argv=None):
    argv = list(sys.argv[1:] if argv is None else argv)
    watch = "--watch" in argv
    argv = [a for a in argv if a != "--watch"]
    notes, digest_dir, outbox = resolve_paths(argv)
    if not watch:
        return run_once(notes, digest_dir, outbox)
    poll = float(os.environ.get("DICTAPHONE_POLL_SECONDS", "15"))
    print(f"dictaphone worker watching {notes} every {poll}s", flush=True)
    while True:
        try:
            run_once(notes, digest_dir, outbox)
        except Exception as e:  # keep supervised worker alive; surface failure
            print(f"worker error: {e!r}", file=sys.stderr, flush=True)
        time.sleep(poll)


if __name__ == "__main__":
    raise SystemExit(main())
