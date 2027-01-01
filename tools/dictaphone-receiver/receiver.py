#!/usr/bin/env python3
"""CGOTCHI dictaphone Mac receiver. Stdlib only.
POST /notes  headers: Authorization: Bearer <token>, X-Note-Id, X-Note-Timestamp(optional)
             body: raw audio (Opus). Dedup by note id. Atomic save. Ack JSON.
GET /health  -> {"status":"ok","notes":N}
Config: env DICTAPHONE_TOKEN, DICTAPHONE_DIR, DICTAPHONE_PORT, DICTAPHONE_TLS_CERT/KEY
        or JSON config file path in DICTAPHONE_CONFIG (keys token,dir,port,tls_cert,tls_key,max_bytes)
No token in code/files shipped; token only via env/config on Mac.
"""
import hashlib, json, os, re, ssl, sys, tempfile
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from datetime import datetime, timezone

MAX_DEFAULT = 2 * 1024 * 1024  # 5 min @16kbps = 600KB; headroom
NOTE_ID_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$")

def load_config():
    cfg = {}
    p = os.environ.get("DICTAPHONE_CONFIG")
    if p and Path(p).exists():
        cfg = json.loads(Path(p).read_text())
    return {
        "token": os.environ.get("DICTAPHONE_TOKEN", cfg.get("token", "")),
        "dir": Path(os.environ.get("DICTAPHONE_DIR", cfg.get("dir", "~/SheldonExchange/notes"))).expanduser(),
        "port": int(os.environ.get("DICTAPHONE_PORT", cfg.get("port", 8765))),
        "host": os.environ.get("DICTAPHONE_HOST", cfg.get("host", "0.0.0.0")),
        "tls_cert": os.environ.get("DICTAPHONE_TLS_CERT", cfg.get("tls_cert", "")),
        "tls_key": os.environ.get("DICTAPHONE_TLS_KEY", cfg.get("tls_key", "")),
        "max_bytes": int(os.environ.get("DICTAPHONE_MAX_BYTES", cfg.get("max_bytes", MAX_DEFAULT))),
    }

CFG = load_config()

def note_path(note_id, ts=None):
    day = (ts or datetime.now(timezone.utc)).strftime("%Y-%m-%d")
    return CFG["dir"] / day / f"{note_id}.opus"

def existing(note_id):
    if not CFG["dir"].exists(): return None
    for f in CFG["dir"].glob(f"*/{note_id}.opus"):
        return f
    return None

class H(BaseHTTPRequestHandler):
    def log_message(self, fmt, *a):  # no audio/content logging
        sys.stderr.write("%s %s\n" % (self.command, self.path.split("?")[0]))
    def send_json(self, code, obj):
        b = json.dumps(obj).encode()
        self.send_response(code); self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(b))); self.end_headers(); self.wfile.write(b)
    def authed(self):
        return CFG["token"] and self.headers.get("Authorization", "") == f"Bearer {CFG['token']}"
    def do_GET(self):
        if self.path == "/health":
            n = len(list(CFG["dir"].glob("*/*.opus"))) if CFG["dir"].exists() else 0
            return self.send_json(200, {"status": "ok", "notes": n})
        self.send_json(404, {"error": "not found"})
    def do_POST(self):
        if self.path != "/notes":
            return self.send_json(404, {"error": "not found"})
        if not self.authed():
            return self.send_json(401, {"error": "unauthorized"})
        note_id = self.headers.get("X-Note-Id", "")
        if not NOTE_ID_RE.match(note_id):
            return self.send_json(400, {"error": "bad X-Note-Id"})
        try: length = int(self.headers.get("Content-Length", "0"))
        except ValueError: length = 0
        if length <= 0:
            return self.send_json(400, {"error": "empty body"})
        if length > CFG["max_bytes"]:
            return self.send_json(413, {"error": "too large", "max_bytes": CFG["max_bytes"]})
        body = self.rfile.read(length)
        if len(body) != length:
            return self.send_json(400, {"error": "truncated"})
        dup = existing(note_id)
        if dup:
            return self.send_json(200, {"status": "duplicate", "note_id": note_id,
                                         "sha256": hashlib.sha256(dup.read_bytes()).hexdigest()})
        ts = None
        raw_ts = self.headers.get("X-Note-Timestamp", "")
        if raw_ts:
            try: ts = datetime.fromtimestamp(int(raw_ts), timezone.utc)
            except (ValueError, OverflowError): ts = None
        dest = note_path(note_id, ts); dest.parent.mkdir(parents=True, exist_ok=True)
        fd, tmp = tempfile.mkstemp(dir=dest.parent, suffix=".tmp")
        try:
            with os.fdopen(fd, "wb") as f: f.write(body); f.flush(); os.fsync(f.fileno())
            os.replace(tmp, dest)  # atomic
        except BaseException:
            try: os.unlink(tmp)
            except OSError: pass
            raise
        meta = {"note_id": note_id, "received_at": datetime.now(timezone.utc).isoformat(),
                "bytes": len(body), "sha256": hashlib.sha256(body).hexdigest(),
                "timestamp": raw_ts or None}
        dest.with_suffix(".json").write_text(json.dumps(meta, indent=2))
        self.send_json(201, {"status": "saved", "note_id": note_id, "bytes": len(body),
                             "sha256": meta["sha256"]})

def main():
    if not CFG["token"]:
        sys.exit("DICTAPHONE_TOKEN not set (env or config file); refusing to start unauthenticated")
    CFG["dir"].mkdir(parents=True, exist_ok=True)
    srv = ThreadingHTTPServer((CFG["host"], CFG["port"]), H)
    if CFG["tls_cert"] and CFG["tls_key"]:
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(CFG["tls_cert"], CFG["tls_key"])
        srv.socket = ctx.wrap_socket(srv.socket, server_side=True)
        scheme = "https"
    else:
        scheme = "http (LAN only; set TLS cert/key for HTTPS)"
    print(f"dictaphone receiver {scheme}://{CFG['host']}:{CFG['port']} dir={CFG['dir']}", flush=True)
    srv.serve_forever()

if __name__ == "__main__":
    main()
