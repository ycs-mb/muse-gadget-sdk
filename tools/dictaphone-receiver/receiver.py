#!/usr/bin/env python3
"""CGOTCHI dictaphone Mac receiver. Stdlib only.

POST /notes  headers: Authorization: Bearer <token>, X-Note-Id,
             X-Note-Timestamp (epoch seconds; X-Note-Recorded-At ISO-8601 also
             accepted), X-Note-Duration-Ms, X-Note-Partial (1/0) — optional
             except id/auth. Body: Ogg Opus audio.
             Ack JSON always carries BOTH "id" and "note_id" (firmware requires
             "id"; older tooling reads "note_id"):
               201 {"status":"saved",     "id":..., "note_id":..., ...}
               200 {"status":"duplicate", "id":..., "note_id":..., ...}
               409 same id but different bytes (sha256 mismatch in ledger)
GET /health  -> {"status":"ok"} only (no counts, unauthenticated).

Dedup is via the durable ledger (note_ledger.py), which survives transcription
and audio deletion. ACK is sent only after audio + metadata + ledger entry are
fsync-committed.

TLS: required for any non-loopback bind; cleartext is loopback-only (dev).
Supplying exactly one of tls_cert/tls_key is a fatal config error, never a
silent HTTP fallback. Default port 8443 (HTTPS install default).

Config: env DICTAPHONE_TOKEN/DIR/PORT/HOST/TLS_CERT/TLS_KEY/MAX_BYTES, or JSON
config file in DICTAPHONE_CONFIG (keys token,dir,port,host,tls_cert,tls_key,
max_bytes). No token in code; token only via env/config on the Mac.
"""
import hashlib, hmac, ipaddress, json, os, re, ssl, sys, threading
from datetime import datetime, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from note_ledger import Ledger, ensure_private_dir, write_bytes_atomic, write_json_atomic

MAX_DEFAULT = 2 * 1024 * 1024  # 5 min @16kbps = 600KB; headroom
NOTE_ID_RE = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]{0,127}")
MAX_CONCURRENT_POSTS = 8
_post_slots = threading.BoundedSemaphore(MAX_CONCURRENT_POSTS)


def load_config():
    cfg = {}
    p = os.environ.get("DICTAPHONE_CONFIG")
    if p and Path(p).exists():
        cfg = json.loads(Path(p).read_text())
    return {
        "token": os.environ.get("DICTAPHONE_TOKEN", cfg.get("token", "")),
        "dir": Path(os.environ.get("DICTAPHONE_DIR", cfg.get("dir", "~/SheldonExchange/notes"))).expanduser(),
        "port": int(os.environ.get("DICTAPHONE_PORT", cfg.get("port", 8443))),
        "host": os.environ.get("DICTAPHONE_HOST", cfg.get("host", "0.0.0.0")),
        "tls_cert": os.environ.get("DICTAPHONE_TLS_CERT", cfg.get("tls_cert", "")),
        "tls_key": os.environ.get("DICTAPHONE_TLS_KEY", cfg.get("tls_key", "")),
        "max_bytes": int(os.environ.get("DICTAPHONE_MAX_BYTES", cfg.get("max_bytes", MAX_DEFAULT))),
    }


CFG = load_config()
LEDGER = Ledger(CFG["dir"])


def is_loopback(host: str) -> bool:
    if host in ("localhost", "::1"):
        return True
    try:
        return ipaddress.ip_address(host).is_loopback
    except ValueError:
        return False


def validate_config(cfg) -> list:
    """Return a list of fatal config errors (empty = ok)."""
    errors = []
    if not cfg["token"]:
        errors.append("DICTAPHONE_TOKEN not set (env or config file); refusing to start unauthenticated")
    cert, key = bool(cfg["tls_cert"]), bool(cfg["tls_key"])
    if cert != key:
        errors.append("partial TLS config: tls_cert and tls_key must both be set (or neither, loopback only)")
    elif cert:
        for label, path in (("tls_cert", cfg["tls_cert"]), ("tls_key", cfg["tls_key"])):
            if not Path(path).expanduser().exists():
                errors.append(f"{label} file not found: {path}")
    elif not is_loopback(cfg["host"]):
        errors.append(
            f"refusing cleartext HTTP on non-loopback host {cfg['host']!r}: "
            "set tls_cert/tls_key for HTTPS, or bind 127.0.0.1 for local development")
    return errors


def parse_recorded(headers):
    """Return (raw_timestamp_value, recorded_dt_or_None).

    Accepts X-Note-Timestamp (epoch seconds, or ISO-8601) and
    X-Note-Recorded-At (ISO-8601). An unset/implausible device clock
    (unparseable, year <2020 or >2100) yields recorded_dt=None and the note
    is bucketed by receipt day; the raw value is still stored.
    """
    raw = headers.get("X-Note-Timestamp", "") or headers.get("X-Note-Recorded-At", "")
    if not raw:
        return None, None
    dt = None
    try:
        dt = datetime.fromtimestamp(int(raw), timezone.utc)
    except (ValueError, OverflowError, OSError):
        try:
            dt = datetime.fromisoformat(raw.replace("Z", "+00:00"))
            if dt.tzinfo is None:
                dt = dt.replace(tzinfo=timezone.utc)
            dt = dt.astimezone(timezone.utc)
        except ValueError:
            dt = None
    if dt is not None and not (2020 <= dt.year <= 2100):
        dt = None
    return (int(dt.timestamp()) if dt else raw), dt


def parse_partial(headers):
    """True/False, or None for a malformed header value."""
    raw = headers.get("X-Note-Partial", "").strip().lower()
    if raw in ("", "0", "false", "no"):
        return False
    if raw in ("1", "true", "yes"):
        return True
    return None


def parse_duration_ms(headers):
    """Non-negative int, None if absent, or -1 if malformed."""
    raw = headers.get("X-Note-Duration-Ms", "").strip()
    if not raw:
        return None
    try:
        value = int(raw)
    except ValueError:
        return -1
    return value if 0 <= value <= 86_400_000 else -1


def ack(code, status, note_id, **extra):
    return code, {"status": status, "id": note_id, "note_id": note_id, **extra}


def find_legacy_audio(note_id):
    if not CFG["dir"].exists():
        return None
    for f in sorted(CFG["dir"].glob(f"*/{note_id}.opus")):
        return f
    return None


class H(BaseHTTPRequestHandler):
    timeout = 30  # socket deadline for request reads

    def log_message(self, fmt, *a):  # no audio/content/token logging
        sys.stderr.write("%s %s\n" % (self.command, self.path.split("?")[0]))

    def send_json(self, code, obj):
        b = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        self.wfile.write(b)

    def authed(self):
        if not CFG["token"]:
            return False
        return hmac.compare_digest(
            self.headers.get("Authorization", ""), f"Bearer {CFG['token']}")

    def do_GET(self):
        if self.path == "/health":
            return self.send_json(200, {"status": "ok"})
        self.send_json(404, {"error": "not found"})

    def do_POST(self):
        if self.path != "/notes":
            return self.send_json(404, {"error": "not found"})
        if not _post_slots.acquire(blocking=False):
            return self.send_json(503, {"error": "busy"})
        try:
            self._post_notes()
        finally:
            _post_slots.release()

    def _post_notes(self):
        if not self.authed():
            return self.send_json(401, {"error": "unauthorized"})
        note_id = self.headers.get("X-Note-Id", "")
        if not NOTE_ID_RE.fullmatch(note_id):
            return self.send_json(400, {"error": "bad X-Note-Id"})
        partial = parse_partial(self.headers)
        if partial is None:
            return self.send_json(400, {"error": "bad X-Note-Partial"})
        duration_ms = parse_duration_ms(self.headers)
        if duration_ms == -1:
            return self.send_json(400, {"error": "bad X-Note-Duration-Ms"})
        try:
            length = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            length = 0
        if length <= 0:
            return self.send_json(400, {"error": "empty body"})
        if length > CFG["max_bytes"]:
            return self.send_json(413, {"error": "too large", "max_bytes": CFG["max_bytes"]})
        body = self.rfile.read(length)
        if len(body) != length:
            return self.send_json(400, {"error": "truncated"})
        sha = hashlib.sha256(body).hexdigest()
        raw_ts, recorded = parse_recorded(self.headers)
        received = datetime.now(timezone.utc)
        day = (recorded or received).strftime("%Y-%m-%d")

        # Check-and-commit under the ledger lock: concurrent retries of the
        # same id serialise, and the worker cannot delete audio mid-check.
        with LEDGER.locked() as entries:
            entry = entries.get(note_id)
            if entry is None:
                legacy = find_legacy_audio(note_id)  # pre-ledger note on disk
                if legacy is not None:
                    legacy_bytes = legacy.read_bytes()
                    entry = {
                        "id": note_id, "note_id": note_id,
                        "sha256": hashlib.sha256(legacy_bytes).hexdigest(),
                        "bytes": len(legacy_bytes), "state": "received",
                        "day": legacy.parent.name, "partial": False,
                        "timestamp": None, "recorded_at": None, "duration_ms": None,
                        "received_at": received.isoformat(),
                    }
                    entries[note_id] = entry
                    LEDGER.save(entries)
            if entry is not None:
                if entry.get("sha256") != sha:
                    code, obj = ack(409, "conflict", note_id,
                                    error="note id already exists with different content",
                                    sha256=entry.get("sha256"))
                    return self.send_json(code, obj)
                code, obj = ack(200, "duplicate", note_id, sha256=sha,
                                state=entry.get("state", "received"))
                return self.send_json(code, obj)

            dest = CFG["dir"] / day / f"{note_id}.opus"
            ensure_private_dir(dest.parent)
            write_bytes_atomic(dest, body)  # fsync + atomic replace + dir fsync
            meta = {
                "id": note_id, "note_id": note_id,
                "received_at": received.isoformat(),
                "bytes": len(body), "sha256": sha,
                "timestamp": raw_ts,
                "recorded_at": recorded.isoformat() if recorded else None,
                "duration_ms": duration_ms,
                "partial": partial,
                "day": day,
            }
            write_json_atomic(dest.with_suffix(".json"), meta)
            entries[note_id] = {**meta, "state": "received"}
            LEDGER.save(entries)  # durable dedup record before ACK
        code, obj = ack(201, "saved", note_id, bytes=len(body), sha256=sha)
        self.send_json(code, obj)


class Server(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True
    request_queue_size = 16
    tls_ctx = None

    def process_request(self, request, client_address):
        if self.tls_ctx is None:
            return super().process_request(request, client_address)
        # TLS handshake in the worker thread with a deadline, so a stalled
        # handshake cannot block acceptance of later connections.
        t = threading.Thread(target=self._tls_process, args=(request, client_address), daemon=True)
        t.start()

    def _tls_process(self, request, client_address):
        try:
            request.settimeout(10)
            wrapped = self.tls_ctx.wrap_socket(request, server_side=True)
        except (OSError, ssl.SSLError):
            try:
                request.close()
            except OSError:
                pass
            return
        self.process_request_thread(wrapped, client_address)


def main():
    errors = validate_config(CFG)
    if errors:
        for e in errors:
            sys.stderr.write(f"dictaphone receiver: {e}\n")
        sys.exit(2)
    os.umask(0o077)
    ensure_private_dir(CFG["dir"])
    srv = Server((CFG["host"], CFG["port"]), H)
    if CFG["tls_cert"] and CFG["tls_key"]:
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.minimum_version = ssl.TLSVersion.TLSv1_2
        ctx.load_cert_chain(str(Path(CFG["tls_cert"]).expanduser()),
                            str(Path(CFG["tls_key"]).expanduser()))
        srv.tls_ctx = ctx
        scheme = "https"
    else:
        scheme = "http (loopback only)"
    print(f"dictaphone receiver {scheme}://{CFG['host']}:{CFG['port']} dir={CFG['dir']}", flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main()
