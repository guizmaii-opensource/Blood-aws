#!/bin/sh
# Runs the examples end to end against an AWS emulator on localhost:
#
#     scripts/integration.sh [EXAMPLE...]      # default: handwritten sqs dynamodb list scheduler s3
#
# $BLOOD_AWS_EMULATOR picks the emulator, `aws-emulator` or `moto`. Unset, it is AWS Emulator
# when its command is installed, and moto otherwise.
#
# aws-emulator
#   AWS Emulator, AWS's own: https://github.com/aws/aws-emulator. The examples reach it the way
#   they reach AWS: over TLS, trusting the certificate it publishes, with the access key it
#   makes for the run. It verifies the Signature Version 4 of every request with the signer of
#   the AWS SDK for Rust; to show that it looks, the script ends with a request signed with
#   another secret, which has to be refused. It also enforces what the services enforce: a
#   schedule needs an IAM role that exists, and the script makes that role with the AWS CLI.
#   Needs the `aws-emulator` command (or $AWS_EMULATOR_BIN), curl, and `aws` for the scheduler
#   example. The emulator listens on $AWS_EMULATOR_PORT (default 9297), with its telemetry off.
#
# moto
#   https://github.com/getmoto/moto, installed with pip on first use into $MOTO_VENV (default
#   .venv, ignored by git). moto accepts any signature, so the examples reach it through
#   scripts/sigv4_check_proxy.py, which recomputes the signature of every request with botocore
#   (the signer of boto3 and the AWS CLI) and refuses a request whose signature does not match.
#   The proxy listens on $MOTO_PORT (default 5566) and moto on the port after it.
#
# Both run for the duration of the script. Needs python3, blood on PATH and the CRT built by
# scripts/build-crt.sh.
set -eu

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd -P)
LOGS=$(mktemp -d "${TMPDIR:-/tmp}/blood-aws-integration.XXXXXX")
EMULATOR_BIN=${AWS_EMULATOR_BIN:-aws-emulator}
EMULATOR=${BLOOD_AWS_EMULATOR:-}
if [ -z "$EMULATOR" ]; then
  if command -v "$EMULATOR_BIN" >/dev/null 2>&1; then EMULATOR=aws-emulator; else EMULATOR=moto; fi
fi

# What the script started, stopped when it ends.
pids=
# shellcheck disable=SC2086  # $pids is a list
trap 'kill $pids 2>/dev/null || true; wait $pids 2>/dev/null || true; rm -rf "$LOGS"' EXIT
trap 'exit 1' HUP INT TERM

# listening PORT: true when something accepts connections on it.
listening() {
  python3 -c 'import socket, sys
s = socket.socket()
s.settimeout(0.2)
sys.exit(0 if s.connect_ex(("127.0.0.1", int(sys.argv[1]))) == 0 else 1)' "$1"
}

# free PORT VARIABLE: stops the script when PORT is taken; VARIABLE is what would change it.
free() {
  if listening "$1"; then
    echo "port $1 is in use: set $2 to a port that is free" >&2
    exit 1
  fi
}

# await PID NAME TEST...: waits until TEST succeeds, for a minute at most and as long as PID
# runs. NAME is what PID is, and the name of its log.
await() {
  pid=$1
  name=$2
  shift 2
  tries=0
  until "$@"; do
    tries=$((tries + 1))
    if [ "$tries" -gt 600 ] || ! kill -0 "$pid" 2>/dev/null; then
      echo "$name did not start:" >&2
      cat "$LOGS/$name.log" >&2
      exit 1
    fi
    sleep 0.1
  done
}

# ---- AWS Emulator ----------------------------------------------------------------------------

# The IAM role the schedule of examples.scheduler names, which EventBridge Scheduler may assume.
ROLE=blood-aws-example
ROLE_TRUST='{"Version":"2012-10-17","Statement":[{"Effect":"Allow","Principal":{"Service":"scheduler.amazonaws.com"},"Action":"sts:AssumeRole"}]}'

# emulator_ready: true when the emulator has published its certificate and answers over TLS.
emulator_ready() {
  [ -s "$PUBLISHED/ca.pem" ] && [ -s "$PUBLISHED/emulator_credentials" ] &&
    curl --silent --fail --max-time 2 --cacert "$PUBLISHED/ca.pem" --output /dev/null \
      "https://127.0.0.1:$EMULATOR_PORT/__admin/health"
}

# start_aws_emulator EXAMPLE...: starts the emulator and points the examples at it.
start_aws_emulator() {
  if ! command -v "$EMULATOR_BIN" >/dev/null 2>&1; then
    echo "no \`$EMULATOR_BIN\` command: install AWS Emulator, or set BLOOD_AWS_EMULATOR=moto" >&2
    exit 1
  fi
  EMULATOR_PORT=${AWS_EMULATOR_PORT:-9297}
  free "$EMULATOR_PORT" AWS_EMULATOR_PORT

  # The emulator publishes its certificate and the keys of the run under
  # $HOME/.aws/emulator/<port>: a home of its own keeps them out of the real one.
  mkdir "$LOGS/home"
  PUBLISHED=$LOGS/home/.aws/emulator/$EMULATOR_PORT
  HOME=$LOGS/home EMULATOR_TELEMETRY=off "$EMULATOR_BIN" --telemetry off --port "$EMULATOR_PORT" \
    >"$LOGS/aws-emulator.log" 2>&1 &
  pids="$pids $!"
  await "$!" aws-emulator emulator_ready
  echo "== AWS Emulator, $("$EMULATOR_BIN" --version | head -n 1), on port $EMULATOR_PORT"

  # Nothing of the caller's own configuration is used: the region, the endpoint, the
  # certificate to trust and the credentials are the emulator's.
  export AWS_REGION=us-east-1
  export AWS_ENDPOINT_URL="https://127.0.0.1:$EMULATOR_PORT"
  export AWS_CA_BUNDLE="$PUBLISHED/ca.pem"
  export AWS_SHARED_CREDENTIALS_FILE="$PUBLISHED/emulator_credentials"
  export AWS_CONFIG_FILE="$PUBLISHED/config"
  unset AWS_ACCESS_KEY_ID AWS_SECRET_ACCESS_KEY AWS_SESSION_TOKEN AWS_PROFILE AWS_DEFAULT_REGION

  for example in "$@"; do
    [ "$example" = scheduler ] || continue
    if ! command -v aws >/dev/null 2>&1; then
      echo "examples.scheduler needs an IAM role, which this script makes with the AWS CLI: install \`aws\`, or name the examples to run" >&2
      exit 1
    fi
    if ! AWS_PAGER='' aws iam create-role --role-name "$ROLE" \
      --assume-role-policy-document "$ROLE_TRUST" >"$LOGS/create-role.log" 2>&1; then
      echo "could not make the IAM role $ROLE:" >&2
      cat "$LOGS/create-role.log" >&2
      exit 1
    fi
  done
}

# finish_aws_emulator: sets `status` to 1 unless the emulator refuses a forged signature.
finish_aws_emulator() {
  key=$(sed -n 's/^aws_access_key_id *= *//p' "$PUBLISHED/emulator_credentials")
  if AWS_ACCESS_KEY_ID=$key AWS_SECRET_ACCESS_KEY=not-the-secret-of-this-run \
    blood run examples.list.main >"$LOGS/forged.log" 2>&1; then
    echo "== AWS Emulator answered a request signed with another secret" >&2
    status=1
  elif ! grep -q SignatureDoesNotMatch "$LOGS/forged.log"; then
    echo "== a request signed with another secret failed, but not for its signature:" >&2
    cat "$LOGS/forged.log" >&2
    status=1
  else
    echo "== a request signed with another secret was refused: SignatureDoesNotMatch"
  fi
  if [ "$status" -ne 0 ]; then
    echo "== the emulator's log:" >&2
    cat "$LOGS/aws-emulator.log" >&2
  fi
}

# ---- moto ------------------------------------------------------------------------------------

# start_moto: installs moto if need be, starts it behind the proxy and points the examples at it.
start_moto() {
  venv=${MOTO_VENV:-$ROOT/.venv}
  port=${MOTO_PORT:-5566}
  backend=$((port + 1))
  free "$port" MOTO_PORT
  free "$backend" MOTO_PORT

  # The venv remembers what was installed into it, so that a new service here reaches an old one.
  moto='moto[server,sqs,dynamodb,scheduler,s3]==5.2.7'
  if [ ! -x "$venv/bin/moto_server" ] || [ "$(cat "$venv/.blood-aws-moto" 2>/dev/null)" != "$moto" ]; then
    echo "== installing $moto into $venv"
    [ -x "$venv/bin/python" ] || python3 -m venv "$venv"
    "$venv/bin/pip" install --quiet --disable-pip-version-check "$moto"
    printf '%s\n' "$moto" > "$venv/.blood-aws-moto"
  fi

  "$venv/bin/moto_server" -H 127.0.0.1 -p "$backend" >"$LOGS/moto.log" 2>&1 &
  pids="$pids $!"
  await "$!" moto listening "$backend"

  # The secret is a placeholder, and the one the proxy checks signatures against.
  "$venv/bin/python" "$ROOT/scripts/sigv4_check_proxy.py" \
    --port "$port" --upstream "127.0.0.1:$backend" --secret-key testing >"$LOGS/proxy.log" 2>&1 &
  pids="$pids $!"
  await "$!" proxy listening "$port"
  echo "== ${moto%%\[*} ${moto##*==}, behind the proxy that checks signatures, on port $port"

  # Placeholders: they replace whatever the environment has, so that nothing real is sent.
  export AWS_REGION=us-east-1
  export AWS_ENDPOINT_URL="http://127.0.0.1:$port"
  export AWS_ACCESS_KEY_ID=testing
  export AWS_SECRET_ACCESS_KEY=testing
  unset AWS_SESSION_TOKEN AWS_PROFILE AWS_DEFAULT_REGION AWS_CA_BUNDLE
}

# finish_moto: sets `status` to 1 unless botocore agreed with the signature of every request.
finish_moto() {
  checked=$(grep -c '^signature ok' "$LOGS/proxy.log" || true)
  refused=$(grep -c '^signature REFUSED' "$LOGS/proxy.log" || true)
  echo "== $checked requests carried a signature botocore agrees with, $refused were refused"
  if [ "$refused" -ne 0 ] || [ "$checked" -eq 0 ]; then
    grep '^signature REFUSED' "$LOGS/proxy.log" >&2 || true
    status=1
  fi
}

# ----------------------------------------------------------------------------------------------

[ "$#" -gt 0 ] || set -- handwritten sqs dynamodb list scheduler s3
case $EMULATOR in
  aws-emulator) start_aws_emulator "$@" ;;
  moto) start_moto ;;
  *)
    echo "BLOOD_AWS_EMULATOR is \`$EMULATOR\`: it has to be aws-emulator or moto" >&2
    exit 1
    ;;
esac

cd "$ROOT"
status=0
for example in "$@"; do
  echo "== examples.$example"
  blood run "examples.$example.main" || status=$?
done

case $EMULATOR in
  aws-emulator) finish_aws_emulator ;;
  moto) finish_moto ;;
esac
if [ "$status" -ne 0 ]; then
  echo "== FAILED" >&2
  exit 1
fi
echo "== ok: $# examples ran against $EMULATOR"
