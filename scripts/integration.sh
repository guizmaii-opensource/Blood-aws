#!/bin/sh
# Runs the examples end to end against moto, an AWS emulator, on localhost:
#
#     scripts/integration.sh [EXAMPLE...]      # default: handwritten sqs dynamodb list scheduler s3
#
# moto accepts any signature, so the examples reach it through scripts/sigv4_check_proxy.py,
# which recomputes the Signature Version 4 of every request with botocore (the signer of
# boto3 and the AWS CLI) and refuses a request whose signature does not match.
#
# moto is installed on first use into $MOTO_VENV (default .venv, ignored by git). The proxy
# listens on $MOTO_PORT (default 5566) and moto on the port after it, for the duration of
# the script. Needs python3, blood on PATH and the CRT built by scripts/build-crt.sh.
set -eu

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd -P)
VENV=${MOTO_VENV:-$ROOT/.venv}
PORT=${MOTO_PORT:-5566}
BACKEND=$((PORT + 1))
SECRET=${INTEGRATION_SECRET_KEY:-testing}
LOGS=$(mktemp -d "${TMPDIR:-/tmp}/blood-aws-integration.XXXXXX")

# listening PORT: true when something accepts connections on it.
listening() {
  python3 -c 'import socket, sys
s = socket.socket()
s.settimeout(0.2)
sys.exit(0 if s.connect_ex(("127.0.0.1", int(sys.argv[1]))) == 0 else 1)' "$1"
}

# await PORT PID NAME: waits until PID listens on PORT, for half a minute at most.
await() {
  tries=0
  until listening "$1"; do
    tries=$((tries + 1))
    if [ "$tries" -gt 300 ] || ! kill -0 "$2" 2>/dev/null; then
      echo "$3 did not start:" >&2
      cat "$LOGS/$3.log" >&2
      exit 1
    fi
    sleep 0.1
  done
}

for port in "$PORT" "$BACKEND"; do
  if listening "$port"; then
    echo "port $port is in use: set MOTO_PORT to a port that is free, as is the one after it" >&2
    rmdir "$LOGS"
    exit 1
  fi
done

# The venv remembers what was installed into it, so that a new service here reaches an old one.
MOTO='moto[server,sqs,dynamodb,scheduler,s3]==5.2.7'
if [ ! -x "$VENV/bin/moto_server" ] || [ "$(cat "$VENV/.blood-aws-moto" 2>/dev/null)" != "$MOTO" ]; then
  echo "== installing $MOTO into $VENV"
  [ -x "$VENV/bin/python" ] || python3 -m venv "$VENV"
  "$VENV/bin/pip" install --quiet --disable-pip-version-check "$MOTO"
  printf '%s\n' "$MOTO" > "$VENV/.blood-aws-moto"
fi

moto=
proxy=
trap 'kill $moto $proxy 2>/dev/null || true; rm -rf "$LOGS"' EXIT
trap 'exit 1' HUP INT TERM

"$VENV/bin/moto_server" -H 127.0.0.1 -p "$BACKEND" >"$LOGS/moto.log" 2>&1 &
moto=$!
await "$BACKEND" "$moto" moto

"$VENV/bin/python" "$ROOT/scripts/sigv4_check_proxy.py" \
  --port "$PORT" --upstream "127.0.0.1:$BACKEND" --secret-key "$SECRET" >"$LOGS/proxy.log" 2>&1 &
proxy=$!
await "$PORT" "$proxy" proxy

# Placeholders: they replace whatever the environment has, so that nothing real is sent, and
# the secret is the one the proxy checks signatures against.
export AWS_REGION=us-east-1
export AWS_ENDPOINT_URL="http://127.0.0.1:$PORT"
export AWS_ACCESS_KEY_ID=testing
export AWS_SECRET_ACCESS_KEY=testing
unset AWS_SESSION_TOKEN AWS_PROFILE AWS_DEFAULT_REGION

cd "$ROOT"
[ "$#" -gt 0 ] || set -- handwritten sqs dynamodb list scheduler s3
status=0
for example in "$@"; do
  echo "== examples.$example"
  blood run "examples.$example.main" || status=$?
done

checked=$(grep -c '^signature ok' "$LOGS/proxy.log" || true)
refused=$(grep -c '^signature REFUSED' "$LOGS/proxy.log" || true)
echo "== $checked requests carried a signature botocore agrees with, $refused were refused"
if [ "$status" -ne 0 ] || [ "$refused" -ne 0 ] || [ "$checked" -eq 0 ]; then
  grep '^signature REFUSED' "$LOGS/proxy.log" >&2 || true
  echo "== FAILED" >&2
  exit 1
fi
echo "== ok: $# examples ran against moto"
