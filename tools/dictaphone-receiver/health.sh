#!/bin/bash
# Ask the receiver on this Mac for /health over HTTPS, trusting only its own
# certificate. Usage: health.sh CONFIG_JSON. Exit 0 when it answers.
set -euo pipefail
PORT="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1])).get("port",8443))' "$1")"
CERT="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["tls_cert"])' "$1")"
# A certificate made by hand may name only the Mac and its LAN address. Then
# check under that name, still over the loopback address.
NAMES="$(openssl x509 -in "$CERT" -noout -text)"
case "$NAMES" in
  *"IP Address:127.0.0.1"*) NAME=127.0.0.1 ;;
  *) NAME="$(printf '%s\n' "$NAMES" | sed -n 's/.*DNS:\([^, ]*\).*/\1/p')" ;;
esac
curl -fsS --max-time 5 --cacert "$CERT" --noproxy "$NAME" \
  --resolve "$NAME:$PORT:127.0.0.1" "https://$NAME:$PORT/health"
