#!/bin/sh
# Runs the examples end to end against AWS Emulator, AWS's own local emulator
# (https://github.com/aws/aws-emulator), on localhost:
#
#     scripts/integration.sh [EXAMPLE...]
#         default: handwritten sqs dynamodb list scheduler s3 iam sns ec2 bedrock eventbridgev2
#
# The examples reach the emulator the way they reach AWS: over TLS, trusting the certificate it
# publishes, with the access key it makes for the run. It verifies the Signature Version 4 of
# every request with the signer of the AWS SDK for Rust; to show that it looks, the script ends
# with a request signed with another secret, which has to be refused. It also enforces what the
# services enforce: a schedule needs an IAM role that exists, and the script makes that role
# with the AWS CLI.
#
# Needs the `aws-emulator` command (scripts/install-aws-emulator.sh installs it on Debian and
# Ubuntu; $AWS_EMULATOR_BIN names another one), curl, `aws` for the scheduler example, blood on
# PATH or in ~/.blood/bin, and the CRT built by scripts/build-crt.sh. The emulator runs for the
# duration of the script, on $AWS_EMULATOR_PORT (default 9297), with its telemetry off.
set -eu

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd -P)
PATH="$HOME/.blood/bin:$PATH"
export PATH
LOGS=$(mktemp -d "${TMPDIR:-/tmp}/blood-aws-integration.XXXXXX")
EMULATOR_BIN=${AWS_EMULATOR_BIN:-aws-emulator}
EMULATOR_PORT=${AWS_EMULATOR_PORT:-9297}
# The emulator publishes its certificate and the keys of the run under
# $HOME/.aws/emulator/<port>: a home of its own keeps them out of the real one.
PUBLISHED=$LOGS/home/.aws/emulator/$EMULATOR_PORT

# The IAM role the schedule of examples.scheduler names, which EventBridge Scheduler may assume.
ROLE=blood-aws-example
ROLE_TRUST='{"Version":"2012-10-17","Statement":[{"Effect":"Allow","Principal":{"Service":"scheduler.amazonaws.com"},"Action":"sts:AssumeRole"}]}'

# The emulator, once started; stopped when the script ends, however it ends: a signal that is
# not turned into an exit would end the shell without the first of these two.
emulator=
trap 'if [ -n "$emulator" ]; then kill "$emulator" 2>/dev/null || true; wait "$emulator" 2>/dev/null || true; fi; rm -rf "$LOGS"' EXIT
trap 'exit 1' HUP INT QUIT PIPE TERM

# taken PORT: true when something accepts connections on PORT.
taken() {
  code=0
  curl --silent --noproxy '*' --max-time 2 --output /dev/null "http://127.0.0.1:$1/" || code=$?
  # 7 is curl's "could not connect": nothing listens there.
  [ "$code" -ne 7 ]
}

# ready: true when the emulator has published its certificate and answers over TLS.
ready() {
  [ -s "$PUBLISHED/ca.pem" ] && [ -s "$PUBLISHED/emulator_credentials" ] &&
    curl --silent --fail --noproxy '*' --max-time 2 --cacert "$PUBLISHED/ca.pem" --output /dev/null \
      "https://127.0.0.1:$EMULATOR_PORT/__admin/health"
}

# start: starts the emulator and points the examples at it.
start() {
  HOME=$LOGS/home EMULATOR_TELEMETRY=off "$EMULATOR_BIN" --telemetry off --port "$EMULATOR_PORT" \
    >"$LOGS/aws-emulator.log" 2>&1 &
  emulator=$!

  # 600 looks, a tenth of a second apart, and as long as the emulator runs: a minute while
  # nothing listens on the port, which is refused at once.
  tries=0
  until ready; do
    tries=$((tries + 1))
    if [ "$tries" -gt 600 ] || ! kill -0 "$emulator" 2>/dev/null; then
      echo "AWS Emulator did not start:" >&2
      cat "$LOGS/aws-emulator.log" >&2
      exit 1
    fi
    sleep 0.1
  done
  echo "== AWS Emulator, $("$EMULATOR_BIN" --version | head -n 1), on port $EMULATOR_PORT"

  # Nothing of the caller's own configuration is used: the region, the endpoint, the
  # certificate to trust and the credentials are the emulator's. The switches that pick
  # another endpoint are off, and no proxy stands between the examples and this machine.
  export AWS_REGION=us-east-1
  export AWS_ENDPOINT_URL="https://127.0.0.1:$EMULATOR_PORT"
  export AWS_CA_BUNDLE="$PUBLISHED/ca.pem"
  export AWS_SHARED_CREDENTIALS_FILE="$PUBLISHED/emulator_credentials"
  export AWS_CONFIG_FILE="$PUBLISHED/config"
  unset AWS_ACCESS_KEY_ID AWS_SECRET_ACCESS_KEY AWS_SESSION_TOKEN AWS_PROFILE AWS_DEFAULT_REGION
  unset AWS_USE_FIPS_ENDPOINT AWS_USE_DUALSTACK_ENDPOINT AWS_IGNORE_CONFIGURED_ENDPOINT_URLS
  NO_PROXY="127.0.0.1,localhost${NO_PROXY:+,$NO_PROXY}"
  no_proxy=$NO_PROXY
  export NO_PROXY no_proxy
}

# make_role: makes the IAM role of examples.scheduler in the emulator.
make_role() {
  if ! AWS_PAGER='' aws iam create-role --role-name "$ROLE" \
    --assume-role-policy-document "$ROLE_TRUST" >"$LOGS/create-role.log" 2>&1; then
    echo "could not make the IAM role $ROLE:" >&2
    cat "$LOGS/create-role.log" >&2
    exit 1
  fi
}

# refuses_forgery: sets `status` to 1 unless the emulator refuses a forged signature.
refuses_forgery() {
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
}

[ "$#" -gt 0 ] || set -- handwritten sqs dynamodb list scheduler s3 iam sns ec2 bedrock eventbridgev2
with_role=no
for example in "$@"; do
  if [ "$example" = scheduler ]; then with_role=yes; fi
done

# What is missing is said before anything starts.
if ! command -v "$EMULATOR_BIN" >/dev/null 2>&1; then
  echo "no \`$EMULATOR_BIN\` command: install AWS Emulator (scripts/install-aws-emulator.sh on Debian and Ubuntu), or name its command in AWS_EMULATOR_BIN" >&2
  exit 1
fi
if ! command -v curl >/dev/null 2>&1; then
  echo "no \`curl\` command: the script asks the emulator with it whether it is ready" >&2
  exit 1
fi
if [ "$with_role" = yes ] && ! command -v aws >/dev/null 2>&1; then
  echo "examples.scheduler needs an IAM role, which this script makes with the AWS CLI: install \`aws\`, or name the examples to run" >&2
  exit 1
fi
if ! command -v blood >/dev/null 2>&1; then
  echo "no \`blood\` command on PATH or in ~/.blood/bin: install the Blood toolchain" >&2
  exit 1
fi
if [ ! -f "$ROOT/aws/crt/vendor/lib/libaws-c-auth.a" ] && [ ! -f /usr/local/lib/blood-aws-crt/libaws-c-auth.a ]; then
  echo "the AWS Common Runtime is not built: run scripts/build-crt.sh" >&2
  exit 1
fi
if taken "$EMULATOR_PORT"; then
  echo "port $EMULATOR_PORT is in use: set AWS_EMULATOR_PORT to a port that is free" >&2
  exit 1
fi

mkdir "$LOGS/home"
start
if [ "$with_role" = yes ]; then make_role; fi

cd "$ROOT"
status=0
for example in "$@"; do
  echo "== examples.$example"
  blood run "examples.$example.main" || status=$?
done
refuses_forgery

if [ "$status" -ne 0 ]; then
  echo "== the emulator's log:" >&2
  cat "$LOGS/aws-emulator.log" >&2
  echo "== FAILED" >&2
  exit 1
fi
echo "== ok: $# examples ran against AWS Emulator"
