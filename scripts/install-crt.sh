#!/bin/sh
# Copies the AWS Common Runtime that scripts/build-crt.sh built to where a program that
# depends on aws.crt from Git finds it: the headers to /usr/local/include/blood-aws-crt,
# the archives to /usr/local/lib/blood-aws-crt. Work on this workspace does not need it:
# aws/crt/package.blood names aws/crt/vendor first.
#
#   scripts/build-crt.sh && sudo scripts/install-crt.sh
#   sudo scripts/install-crt.sh --remove
#
# A fetched package holds only what its repository holds, so it cannot carry libraries
# built on the spot, and Blood lets a package name directories outside itself only under a
# few system trees, /usr/local/include and /usr/local/lib among them. Directories of their
# own keep the headers of AWS-LC, which are named like OpenSSL's, out of every other build
# on the machine.
#
# CRT_PREFIX names another build to copy (default: aws/crt/vendor).
set -eu

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd -P)
PREFIX=${CRT_PREFIX:-$ROOT/aws/crt/vendor}
INCLUDE=/usr/local/include/blood-aws-crt
LIB=/usr/local/lib/blood-aws-crt

if [ "${1:-}" = "--remove" ] && [ "$#" -eq 1 ]; then
  rm -rf "$INCLUDE" "$LIB"
  echo "removed $INCLUDE and $LIB"
  exit 0
fi
if [ "$#" -ne 0 ]; then
  echo "usage: scripts/install-crt.sh [--remove]" >&2
  exit 2
fi

if [ ! -f "$PREFIX/lib/libaws-c-auth.a" ] || [ ! -d "$PREFIX/include/aws" ]; then
  echo "install-crt.sh: no built CRT at $PREFIX: run scripts/build-crt.sh first" >&2
  exit 1
fi

# Both directories are replaced whole, so that nothing of an older version stays behind.
rm -rf "$INCLUDE" "$LIB"
mkdir -p "$INCLUDE" "$LIB"
cp -R "$PREFIX/include/." "$INCLUDE/"
cp "$PREFIX"/lib/*.a "$LIB/"
echo "installed the headers into $INCLUDE and the archives into $LIB"
