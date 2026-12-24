#!/bin/sh
# Sends one request to the real Amazon SQS, signed with credentials AWS does not know, and
# expects AWS's own refusal: UnrecognizedClientException. That is as far as a machine without
# an AWS account gets, and it is a real exchange all the same: the name is resolved, TLS is
# negotiated and the certificate verified against the trust store of this machine, the
# request is in a form the service reads, and its error is decoded. No other check sends a
# request of the library off the machine, or verifies a certificate against the system's
# trust store: the examples talk to AWS Emulator, which brings a certificate authority of
# its own.
#
#   scripts/check-real-aws.sh           # builds examples.list.main, then runs it
#   scripts/check-real-aws.sh BINARY    # runs one that is already built
#
# The credentials are the example ones of AWS's documentation, and the request only lists
# queues. Needs a way out to sqs.us-east-1.amazonaws.com and, unless BINARY is given, blood
# on PATH or in ~/.blood/bin and the CRT (scripts/build-crt.sh). A proxy and a CA bundle are
# taken from the environment as any program of this library takes them (HTTPS_PROXY,
# AWS_CA_BUNDLE).
set -eu

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd -P)
PATH="$HOME/.blood/bin:$PATH"
export PATH

case $# in
  0) binary= ;;
  1) binary=$1 ;;
  *) echo "usage: check-real-aws.sh [BINARY]" >&2; exit 2 ;;
esac

work=$(mktemp -d "${TMPDIR:-/tmp}/aws-real.XXXXXX")
trap 'rm -rf "$work"' EXIT
trap 'exit 1' HUP INT QUIT PIPE TERM

say() { printf '== %s\n' "$*"; }

if [ -z "$binary" ]; then
  say "build examples.list.main"
  binary=$work/list
  (cd "$ROOT" && blood build examples.list.main --release -o "$binary")
fi
[ -x "$binary" ] || { echo "no program at $binary" >&2; exit 2; }

# Nothing of the caller's own account, and no other endpoint, may get into the request: the
# host named below is the one that has to answer.
unset AWS_SESSION_TOKEN AWS_ENDPOINT_URL AWS_USE_FIPS_ENDPOINT AWS_USE_DUALSTACK_ENDPOINT
export AWS_ACCESS_KEY_ID=AKIAIOSFODNN7EXAMPLE
export AWS_SECRET_ACCESS_KEY=wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY
export AWS_REGION=us-east-1

say "one ListQueues to sqs.us-east-1.amazonaws.com, with credentials AWS does not know"
attempt=1
while :; do
  status=0
  "$binary" >"$work/out" 2>&1 || status=$?
  if [ "$status" -eq 1 ] && grep -q 'UnrecognizedClientException (HTTP 403)' "$work/out"; then
    sed 's/^/   /' "$work/out"
    say "ok: AWS answered, and refused the credentials"
    exit 0
  fi
  # Anything else is not AWS's refusal: the network, TLS, or a request AWS could not read.
  sed 's/^/   /' "$work/out" >&2
  if [ "$attempt" -ge 3 ]; then
    echo "not the refusal expected (exit status $status), after $attempt attempts" >&2
    exit 1
  fi
  attempt=$((attempt + 1))
  sleep 5
done
