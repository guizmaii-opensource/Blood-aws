#!/bin/sh
# Runs aws/crt/shim_check.c, a C program that drives the CRT shim directly, four
# times: plain, plain again with the end of every exchange held up on its event loop
# thread, under AddressSanitizer + UndefinedBehaviorSanitizer, and under
# ThreadSanitizer. Before each, aws/crt/crt_check.c drives that copy of the CRT alone,
# through what aws/crt/patches is there for.
#
# The held run is there for what depends on which thread is first: the shim hands a
# connection back to its pool as an exchange ends, the caller asks for the next one a
# moment later, and what the CRT still does to the connection in between is seen by
# that next call on a slow machine only. Held for 30 ms (BA_CHECK_HOLD_MS), it is seen
# every time. The same hold comes a second time, between the moment an exchange is over and the
# moment its connection is back in the pool: a caller that asks in between is seen every time too.
#
# The sanitizer runs link their own copies of the CRT, built with the same
# sanitizer, so that the checks reach into the CRT: AddressSanitizer then sees a
# CRT object used after the shim released it, and ThreadSanitizer sees the
# reference counts that order the CRT's teardown (without them it reports that
# teardown as races). The copies are built on first use, a minute or two each, into
# $SHIM_CHECK_CACHE (default ~/.cache/blood-aws/sanitized), and again whenever
# scripts/build-crt.sh finds them out of date.
#
# Needs clang with its sanitizer runtimes (Debian/Ubuntu: libclang-rt-dev) and
# what scripts/build-crt.sh needs.
set -eu

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd -P)
CRT=$ROOT/aws/crt
CACHE=${SHIM_CHECK_CACHE:-${XDG_CACHE_HOME:-$HOME/.cache}/blood-aws/sanitized}
CC=${CC:-clang}
LIBS='-laws-c-auth -laws-c-http -laws-c-sdkutils -laws-c-io -ls2n -laws-c-compression -laws-c-cal -lcrypto -laws-c-common -ldl -lm -lpthread'

mkdir -p "$CACHE"

# crt_copy NAME FLAGS: prints the prefix of a CRT built with FLAGS. build-crt.sh is asked
# every time and decides what is out of date, so a pin changed there reaches these copies
# too; with nothing to do it fetches nothing and returns at once.
crt_copy() {
  prefix=$CACHE/crt-$1
  [ -f "$prefix/lib/libaws-c-auth.a" ] || echo "== building the CRT with $2 into $prefix" >&2
  CRT_PREFIX=$prefix CRT_CFLAGS="$2 -g -fno-omit-frame-pointer" CC=$CC \
    sh "$ROOT/scripts/build-crt.sh" >"$CACHE/crt-$1.log" 2>&1 ||
    { tail -40 "$CACHE/crt-$1.log" >&2; exit 1; }
  printf '%s\n' "$prefix"
}

# run NAME PREFIX FLAGS...: builds crt_check.c, and then shim.c + shim_check.c, against the CRT
# in PREFIX and runs each. The shim's two files get five of its limits made small (a response
# body, its headers, the pools a runtime keeps, how long a pool lets a call wait for a
# connection, how much of a streamed body waits to be taken), so that the program can go past
# each of them with kilobytes, six servers and a second.
run() {
  name=$1
  prefix=$2
  shift 2
  [ -f "$prefix/lib/libaws-c-auth.a" ] || { echo "no CRT in $prefix: run scripts/build-crt.sh" >&2; exit 1; }
  # The CRT alone first. A CRT that was built without the patches ends this program in a crash.
  # $LIBS is a list of flags, split on purpose.
  # shellcheck disable=SC2086
  "$CC" -std=c11 -Wall -Wextra -Werror -g -O1 -fno-omit-frame-pointer "$@" \
    -I"$prefix/include" "$CRT/crt_check.c" \
    -L"$prefix/lib" $LIBS -o "$CACHE/crt_check_$name"
  printf '== %s: ' "$name"
  "$CACHE/crt_check_$name" || {
    echo "check-shim.sh: crt_check did not end well with the CRT in $prefix." >&2
    echo "  A CRT that was built before a patch in aws/crt/patches was added or changed ends it in" >&2
    echo "  a crash. This script keeps its own two copies up to date, and not the one in" >&2
    echo "  aws/crt/vendor: scripts/build-crt.sh builds that one again." >&2
    exit 1
  }
  # shellcheck disable=SC2086
  "$CC" -std=c11 -Wall -Wextra -Werror -g -O1 -fno-omit-frame-pointer "$@" \
    '-DBA_MAX_BODY=((size_t)65536)' '-DBA_MAX_HEADERS=((size_t)4096)' '-DBA_MAX_POOLS=((size_t)4)' \
    '-DBA_ACQUIRE_WAIT_MS=((uint64_t)1000)' '-DBA_STREAM_WINDOW=((size_t)16384)' \
    -I"$prefix/include" "$CRT/shim.c" "$CRT/shim_check.c" \
    -L"$prefix/lib" $LIBS -o "$CACHE/shim_check_$name"
  printf '== %s: ' "$name"
  "$CACHE/shim_check_$name"
}

run plain "$CRT/vendor"
run held "$CRT/vendor" '-DBA_CHECK_HOLD_MS=30'

asan=$(crt_copy asan -fsanitize=address)
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
  run asan "$asan" -fsanitize=address,undefined -fno-sanitize-recover=undefined

tsan=$(crt_copy tsan -fsanitize=thread)
TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1 \
  run tsan "$tsan" -fsanitize=thread
