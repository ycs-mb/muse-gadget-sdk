#!/usr/bin/env python3
"""Durable dedup/processing ledger shared by receiver.py and transcribe_digest.py.

The ledger (<notes_dir>/ledger.json) is the authoritative record of every note
id ever accepted: content sha256, metadata, and processing state
(received -> processing -> transcribed -> done). It survives audio deletion,
so a retry after transcription is still recognised as a duplicate (or a 409
conflict if the bytes differ) instead of recreating the note.

All mutations happen under an exclusive flock and are committed by writing a
private temp file, fsyncing it, atomically replacing ledger.json, and
fsyncing the containing directory.
"""
import fcntl, json, os, tempfile
from contextlib import contextmanager
from pathlib import Path

LEDGER_NAME = "ledger.json"
LOCK_NAME = ".ledger.lock"


def ensure_private_dir(path: Path) -> Path:
    path.mkdir(parents=True, exist_ok=True)
    try:
        os.chmod(path, 0o700)
    except OSError:
        pass
    return path


def fsync_dir(path: Path) -> None:
    try:
        fd = os.open(path, os.O_RDONLY)
    except OSError:
        return
    try:
        os.fsync(fd)
    except OSError:
        pass
    finally:
        os.close(fd)


def write_bytes_atomic(path: Path, data: bytes) -> None:
    """Write data to path durably: private temp (0600), fsync, replace, dir fsync."""
    ensure_private_dir(path.parent)
    fd, tmp = tempfile.mkstemp(dir=path.parent, prefix=".tmp-", suffix=".part")
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, path)
        fsync_dir(path.parent)
    except BaseException:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise


def write_json_atomic(path: Path, obj) -> None:
    write_bytes_atomic(path, (json.dumps(obj, indent=2, sort_keys=True) + "\n").encode())


def append_fsync(path: Path, text: str) -> None:
    """Append text and fsync file + directory before returning."""
    ensure_private_dir(path.parent)
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_APPEND, 0o600)
    try:
        with os.fdopen(fd, "a") as f:
            f.write(text)
            f.flush()
            os.fsync(f.fileno())
    finally:
        fsync_dir(path.parent)


class Ledger:
    def __init__(self, notes_dir):
        self.dir = Path(notes_dir).expanduser()
        self.path = self.dir / LEDGER_NAME
        self.lock_path = self.dir / LOCK_NAME

    def load(self) -> dict:
        if not self.path.exists():
            return {}
        try:
            data = json.loads(self.path.read_text())
        except (ValueError, OSError):
            return {}
        return data if isinstance(data, dict) else {}

    def save(self, entries: dict) -> None:
        write_json_atomic(self.path, entries)

    @contextmanager
    def locked(self):
        """Yield the entries dict under an exclusive cross-process lock.

        Callers mutate the dict and call save() explicitly before the block
        exits; nothing is persisted implicitly.
        """
        ensure_private_dir(self.dir)
        fd = os.open(self.lock_path, os.O_RDWR | os.O_CREAT, 0o600)
        try:
            fcntl.flock(fd, fcntl.LOCK_EX)
            yield self.load()
        finally:
            try:
                fcntl.flock(fd, fcntl.LOCK_UN)
            finally:
                os.close(fd)
