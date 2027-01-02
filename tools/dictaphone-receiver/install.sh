#!/bin/bash
# Install on a Mac, in the account that runs this. No admin. To take over notes
# that another account on the same Mac receives, run move_from_account.py instead.
# HTTPS by default: generates a self-signed cert (SAN: <host>.local, localhost,
# 127.0.0.1) if missing, serves on port 8443, installs BOTH the receiver and
# the transcription worker LaunchAgents, and health-checks over HTTPS with
# --cacert (failing the install if the check does not pass).
set -euo pipefail
umask 077
SRC="$(cd "$(dirname "$0")" && pwd)"
DEST="$HOME/dictaphone-receiver"
CFG_DIR="$HOME/.config/dictaphone"
CERT="$CFG_DIR/cert.pem"
KEY="$CFG_DIR/key.pem"
# Not in Documents, Desktop or Downloads: macOS keeps background services out of those.
DIGEST_DIR="$HOME/CGotchiNotes"
NOTES_DIR="$DIGEST_DIR/incoming"
HOST_LOCAL="$(hostname -s).local"

# The services make the note folders, wherever the config puts them.
mkdir -p "$DEST" "$CFG_DIR" "$HOME/Library/LaunchAgents" "$HOME/Library/Logs"
chmod 700 "$DEST" "$CFG_DIR"
cp "$SRC/receiver.py" "$SRC/transcribe_digest.py" "$SRC/note_ledger.py" "$DEST/"
chmod 700 "$DEST/receiver.py" "$DEST/transcribe_digest.py" "$DEST/note_ledger.py"

# --- Self-signed certificate (generated once; never regenerated over an
# --- existing pair, so the cert provisioned to the device stays valid). ---
if [ ! -f "$CERT" ] || [ ! -f "$KEY" ]; then
  command -v openssl >/dev/null || { echo "openssl not found; cannot generate TLS cert" >&2; exit 1; }
  OPENSSL_CNF="$(mktemp)"
  trap 'rm -f "$OPENSSL_CNF"' EXIT
  cat > "$OPENSSL_CNF" <<EOF
[req]
distinguished_name = dn
x509_extensions = v3_req
prompt = no
[dn]
CN = $HOST_LOCAL
[v3_req]
subjectAltName = DNS:$HOST_LOCAL,DNS:localhost,IP:127.0.0.1
basicConstraints = critical,CA:FALSE
keyUsage = critical,digitalSignature,keyEncipherment
extendedKeyUsage = serverAuth
EOF
  openssl req -x509 -newkey rsa:2048 -nodes \
    -keyout "$KEY" -out "$CERT" -days 3650 \
    -config "$OPENSSL_CNF" >/dev/null 2>&1
  chmod 600 "$KEY"
  chmod 644 "$CERT"
  echo "Self-signed cert generated: $CERT (key 600). Provision this cert to the Gotchi as its trust anchor."
else
  echo "Existing TLS cert/key kept."
fi

# --- Config: create, or migrate an existing one to HTTPS/8443 without
# --- rotating the token. Token is generated on the Mac and never printed. ---
CFG_FILE="$CFG_DIR/config.json" CERT="$CERT" KEY="$KEY" \
NOTES_DIR="$NOTES_DIR" DIGEST_DIR="$DIGEST_DIR" python3 - <<'PY'
import json, os, secrets
from pathlib import Path
cfg_path = Path(os.environ["CFG_FILE"])
cfg = {}
if cfg_path.exists():
    cfg = json.loads(cfg_path.read_text())
    print("Existing config migrated (token kept).")
else:
    print("Token generated in config (600). Copy it to Gotchi config manually; never commit/print elsewhere.")
cfg.setdefault("token", secrets.token_urlsafe(32))
cfg.setdefault("dir", os.environ["NOTES_DIR"])
cfg.setdefault("digest_dir", os.environ["DIGEST_DIR"])
cfg.setdefault("outbox", str(Path(os.environ["DIGEST_DIR"]) / "outbox.jsonl"))
cfg.setdefault("host", "0.0.0.0")
if not cfg.get("port") or cfg["port"] == 8765:  # old cleartext default
    cfg["port"] = 8443
for key, env in (("tls_cert", "CERT"), ("tls_key", "KEY")):
    if not cfg.get(key) or not Path(cfg[key]).exists():
        cfg[key] = os.environ[env]
tmp = cfg_path.with_suffix(".json.tmp")
tmp.write_text(json.dumps(cfg, indent=2) + "\n")
os.chmod(tmp, 0o600)
os.replace(tmp, cfg_path)
os.chmod(cfg_path, 0o600)
PY

# --- LaunchAgents: supervised transcription worker, then the receiver, so that
# --- no note is accepted by an install that is about to fail. ---
GUI="gui/$(id -u)"
start_agent() {  # label plist
  if launchctl print "$GUI" >/dev/null 2>&1; then
    launchctl bootout "$GUI/$1" 2>/dev/null || true
    launchctl enable "$GUI/$1"
    for attempt in 1 2 3 4 5; do  # bootout can still be finishing
      launchctl bootstrap "$GUI" "$2" 2>/dev/null && return 0
      sleep 1
    done
  else  # no desktop session, e.g. an account used over SSH only
    launchctl unload "$2" 2>/dev/null || true
    launchctl load "$2"
  fi
}
for name in worker receiver; do
  label="com.cgotchi.dictaphone-$name"
  plist="$HOME/Library/LaunchAgents/$label.plist"
  sed "s|__HOME__|$HOME|g" "$SRC/$label.plist.template" > "$plist"
  chmod 644 "$plist"
  start_agent "$label" "$plist" || true
  sleep 2  # long enough for a bad config to end it
  program="$(python3 -c 'import plistlib,sys; print(plistlib.load(open(sys.argv[1],"rb"))["ProgramArguments"][1])' "$plist")"
  if ! pgrep -U "$(id -u)" -f "$program" >/dev/null; then
    echo "$label is not running — check ~/Library/Logs/dictaphone-$name.log" >&2
    exit 1
  fi
done

# --- HTTPS health check with cert verification; install fails if it fails. ---
PORT="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["port"])' "$CFG_DIR/config.json")"
for attempt in 1 2 3 4 5 6 7 8 9 10; do
  if bash "$SRC/health.sh" "$CFG_DIR/config.json"; then
    echo
    echo "Installed. Receiver: https://$HOST_LOCAL:$PORT/notes (health verified via HTTPS + cacert)."
    echo "Worker: com.cgotchi.dictaphone-worker (transcribe -> digest + outbox.jsonl for side-chat posting)."
    exit 0
  fi
  sleep 1
done
echo "HTTPS health check FAILED on port $PORT — check ~/Library/Logs/dictaphone-receiver.log" >&2
exit 1
