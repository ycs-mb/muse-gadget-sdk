#!/bin/bash
# Install on Mac as limited 'sheldon' user. No admin. Run only after Yash approval.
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
NOTES_DIR="$HOME/SheldonExchange/notes"
DIGEST_DIR="$HOME/SheldonExchange/notes-digest"
HOST_LOCAL="$(hostname -s).local"

mkdir -p "$DEST" "$CFG_DIR" "$NOTES_DIR" "$DIGEST_DIR" \
  "$HOME/Library/LaunchAgents" "$HOME/Library/Logs"
chmod 700 "$DEST" "$CFG_DIR" "$NOTES_DIR" "$DIGEST_DIR"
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

# --- LaunchAgents: receiver + supervised transcription worker. ---
for name in receiver worker; do
  plist="$HOME/Library/LaunchAgents/com.sheldon.dictaphone-$name.plist"
  sed "s|__HOME__|$HOME|g" "$SRC/com.sheldon.dictaphone-$name.plist.template" > "$plist"
  chmod 644 "$plist"
  launchctl unload "$plist" 2>/dev/null || true
  launchctl load "$plist"
done

# --- HTTPS health check with cert verification; install fails if it fails. ---
PORT="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1])).get("port",8443))' "$CFG_DIR/config.json")"
HEALTH_CERT="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["tls_cert"])' "$CFG_DIR/config.json")"
for attempt in 1 2 3 4 5 6 7 8 9 10; do
  if curl -fsS --cacert "$HEALTH_CERT" "https://127.0.0.1:$PORT/health"; then
    echo
    echo "Installed. Receiver: https://$HOST_LOCAL:$PORT/notes (health verified via HTTPS + cacert)."
    echo "Worker: com.sheldon.dictaphone-worker (transcribe -> digest + outbox.jsonl for side-chat posting)."
    exit 0
  fi
  sleep 1
done
echo "HTTPS health check FAILED for https://127.0.0.1:$PORT/health — check ~/Library/Logs/dictaphone-receiver.log" >&2
exit 1
