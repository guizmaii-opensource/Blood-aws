#!/bin/sh
# Runs one of the fuzz targets (the `fuzz <target>: …` tests of aws/fuzz_*_tests.blood) for
# longer than `blood test` does, or from another seed, and says how to get a failure again.
#
#   scripts/fuzz.sh                          the targets
#   scripts/fuzz.sh TARGET [LENGTH] [SEED]   one target; `all` for each in turn
#
# LENGTH is a time (`90s`, `20m`, `2h`) or a number of cases (`500000`); 60s when left out.
# SEED is a number; one is drawn, and printed, when left out. The same target, length in
# cases and seed run the same cases on any machine.
#
# A case depends on the seed and on its number alone, so a failure is run again by itself:
#
#   AWS_FUZZ_SEED=7 AWS_FUZZ_FROM=38425 AWS_FUZZ_CASES=1 scripts/fuzz.sh json.decode
#   AWS_FUZZ_INPUT=7b2261223a317d scripts/fuzz.sh json.decode     (these bytes, hexadecimal)
#
# A failed rule prints the rule, the seed, the case and the input in hexadecimal. A trap (an
# index out of bounds, an overflow, a stack that ran out), a hang or memory that ran out
# kills the test before it can say which case it was in: the script then runs the cases from
# the last checkpoint again with every input printed first (AWS_FUZZ_TRACE), and the last one
# printed is the one.
#
# The bounds of a run: 2 s for one case (AWS_FUZZ_SLOW_MS), 4 GiB of address space for the
# test (FUZZ_MEMORY_KB, 0 for no bound), and the length asked for and two minutes for the
# whole of it.
#
# `blood test` holds the database of the workspace for as long as a test runs, so two runs at
# once wait for each other. FUZZ_DB names a database directory for this run alone (blood --db):
#
#   FUZZ_DB=/tmp/fuzz-1 scripts/fuzz.sh cbor.decode 20m & FUZZ_DB=/tmp/fuzz-2 scripts/fuzz.sh xml.parse 20m
#
# AWS_FUZZ_DUMP=1 prints every input and what the reader made of it; scripts/fuzz-diff.py
# holds those lines against other implementations.
set -eu

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd -P)
cd "$ROOT"

TARGETS='cbor.decode cbor.answer cbor.roundtrip
json.decode json.answer json.roundtrip
xml.parse xml.answer xml.redirect xml.roundtrip
eventstream.decode eventstream.roundtrip events.stream events.exception
http.values http.dates http.head
time.public time.forms events.headers
rules.text rules.resolve rules.parse
answers.session answers.discovery answers.checksum jmespath.parse
crt.headers'

if [ $# -eq 0 ]; then
  echo "usage: scripts/fuzz.sh TARGET|all [SECONDSs|MINUTESm|HOURSh|CASES] [SEED]"
  echo "targets:"
  for t in $TARGETS; do echo "  $t"; done
  exit 0
fi

target=$1
length=${2:-60s}
seed=${3:-${AWS_FUZZ_SEED:-}}

if [ "$target" = all ]; then
  failed=0
  for t in $TARGETS; do
    "$0" "$t" "$length" ${seed:+"$seed"} || failed=1
  done
  exit $failed
fi

known=0
for t in $TARGETS; do [ "$t" = "$target" ] && known=1; done
if [ $known -eq 0 ]; then
  echo "fuzz.sh: no target \`$target\`; scripts/fuzz.sh lists them" >&2
  exit 2
fi

seconds=
cases=
case $length in
  *[!0-9smh]*|'') echo "fuzz.sh: a length is a number of cases, or a time as 90s, 20m or 2h" >&2; exit 2 ;;
  *s) seconds=${length%s} ;;
  *m) seconds=$((${length%m} * 60)) ;;
  *h) seconds=$((${length%h} * 3600)) ;;
  *) cases=$length ;;
esac

# The environment wins over the arguments: that is how a failure is run again.
if [ -n "${AWS_FUZZ_CASES:-}" ] || [ -n "${AWS_FUZZ_INPUT:-}" ]; then
  seconds=
  cases=${AWS_FUZZ_CASES:-1}
fi
if [ -z "$seed" ]; then
  seed=$(od -An -N7 -tu8 /dev/urandom | tr -d ' ')
fi

package=aws
[ "$target" = crt.headers ] && package=aws/crt

AWS_FUZZ_SEED=$seed
export AWS_FUZZ_SEED
if [ -n "$seconds" ]; then
  AWS_FUZZ_SECONDS=$seconds
  export AWS_FUZZ_SECONDS
  limit=$((seconds + 120))
  said="${seconds} s"
else
  AWS_FUZZ_CASES=$cases
  export AWS_FUZZ_CASES
  limit=${FUZZ_TIMEOUT:-3600}
  said="${cases} cases"
fi

memory=${FUZZ_MEMORY_KB:-4194304}
OUT=$(mktemp "${TMPDIR:-/tmp}/blood-aws-fuzz.XXXXXX")
trap 'rm -f "$OUT"' EXIT

# run_test: one run of the test of the target, its output in $OUT. Compiling is not under the
# memory bound: `blood test` compiles in a first pass that runs nothing.
run_test() {
  BLOOD_NO_VERDICT_CACHE=1 blood ${FUZZ_DB:+--db "$FUZZ_DB"} test "$package" -k "fuzz $target:" --list >/dev/null 2>&1 || true
  (
    [ "$memory" = 0 ] || ulimit -v "$memory" 2>/dev/null || true
    BLOOD_NO_VERDICT_CACHE=1 blood ${FUZZ_DB:+--db "$FUZZ_DB"} test "$package" -k "fuzz $target:" --show-output --timeout "$limit" >"$OUT" 2>&1
  )
}

echo "fuzz $target: seed $seed, $said${AWS_FUZZ_FROM:+, from case $AWS_FUZZ_FROM}"
started=$(date +%s)
status=0
run_test || status=$?
took=$(($(date +%s) - started))

if [ "${AWS_FUZZ_DUMP:-}" ]; then grep -a '^.*fuzz-dump ' "$OUT" | sed 's/^.*fuzz-dump /fuzz-dump /' || true; fi

if [ $status -eq 0 ] && grep -aq ' passed=1 failed=0' "$OUT"; then
  grep -a "fuzz $target: seed .* cases" "$OUT" | sed 's/^.*: fuzz /fuzz /' | tail -1
  echo "fuzz $target: passed in ${took} s"
  exit 0
fi

if grep -aq "fuzz $target FAILED" "$OUT"; then
  # A rule was broken: the test said which, and with what input.
  grep -a -e "fuzz $target FAILED" -e "fuzz $target: seed .* input" -e 'again: ' "$OUT" | sed 's/^.*: \(fuzz \|again: \)/\1/' | sort -u
  exit 1
fi

# The test was killed in the middle of a case: a trap, a hang, or memory that ran out.
echo "fuzz $target: the test died after ${took} s without naming a case:"
grep -a -e 'blood trap' -e 'blood failure' -e 'timed out' -e 'stack overflow' -e 'out of memory' -e 'signal' "$OUT" | head -5 || true
if ! grep -aq ' picked=1 ' "$OUT"; then
  echo "fuzz $target: the test did not run at all:"
  tail -20 "$OUT"
  exit 1
fi
from=$(grep -a "fuzz $target: seed .* at case" "$OUT" | sed 's/^.*at case //' | tail -1)
from=${from:-${AWS_FUZZ_FROM:-0}}
echo "fuzz $target: running again from case $from with every input printed"
unset AWS_FUZZ_SECONDS
AWS_FUZZ_FROM=$from AWS_FUZZ_CASES=65536 AWS_FUZZ_TRACE=1
export AWS_FUZZ_FROM AWS_FUZZ_CASES AWS_FUZZ_TRACE
limit=600
run_test || true
last=$(grep -a "fuzz $target: seed .* case .* input" "$OUT" | sed 's/^.*: fuzz /fuzz /' | tail -1)
if [ -n "$last" ]; then
  echo "the last case that was begun:"
  echo "$last"
  number=$(echo "$last" | sed 's/^.* case \([0-9]*\),.*$/\1/')
  echo "again: AWS_FUZZ_SEED=$seed AWS_FUZZ_FROM=$number AWS_FUZZ_CASES=1 scripts/fuzz.sh $target"
  grep -a -e 'blood trap' -e 'stack overflow' "$OUT" | head -3 || true
else
  echo "fuzz $target: it did not die again; its output:"
  tail -20 "$OUT"
fi
exit 1
