#!/bin/sh
# Copies the AWS Common Runtime that scripts/build-crt.sh built to where a program that
# depends on aws.crt from Git finds it: the headers to /usr/local/include/blood-aws-crt,
# the archives to /usr/local/lib/blood-aws-crt. Work on this workspace does not need it:
# aws/crt/package.blood names aws/crt/vendor first.
#
#   scripts/build-crt.sh && sudo scripts/install-crt.sh
#   sudo scripts/install-crt.sh --remove
#   sudo CRT_PREFIX=/tmp/crt-debug scripts/install-crt.sh   # another build than aws/crt/vendor
#
# A fetched package holds only what its repository holds, so it cannot carry libraries
# built on the spot, and Blood lets a package name directories outside itself only under a
# few system trees, /usr/local/include and /usr/local/lib among them. Directories of their
# own keep the headers of AWS-LC, which are named like OpenSSL's, out of every other build
# on the machine.
#
# CRT_PREFIX names another build to copy (default: aws/crt/vendor). Write it after sudo, as
# above: sudo does not hand the variables of your shell to the command it runs.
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

# Each directory is copied next to its place and replaced whole, so that nothing of an older
# version stays behind. What is there is moved aside, the copies are moved in, and only then is
# the old install deleted: a run that is interrupted leaves the install that was there, both
# directories of it, and one that is not leaves the new one.
new_include=$INCLUDE.new.$$
new_lib=$LIB.new.$$
old_include=$INCLUDE.old.$$
old_lib=$LIB.old.$$
# "yes" from the moment a place no longer holds the old install: it is then empty or new.
include_moved=no
lib_moved=no
finished=no
finish() {
  if [ "$finished" = no ]; then
    # Back to what was there: a place that the old install has left is cleared, and what was
    # moved aside is moved back.
    if [ "$include_moved" = yes ]; then rm -rf "$INCLUDE"; fi
    if [ -e "$old_include" ]; then mv "$old_include" "$INCLUDE"; fi
    if [ "$lib_moved" = yes ]; then rm -rf "$LIB"; fi
    if [ -e "$old_lib" ]; then mv "$old_lib" "$LIB"; fi
  fi
  rm -rf "$new_include" "$new_lib" "$old_include" "$old_lib"
}
trap finish EXIT
trap 'exit 130' INT
trap 'exit 143' TERM HUP
rm -rf "$new_include" "$new_lib" "$old_include" "$old_lib"
mkdir -p "$new_include" "$new_lib"
cp -R "$PREFIX/include/." "$new_include/"
cp "$PREFIX"/lib/*.a "$new_lib/"
# Readable by whoever builds, whatever umask root has.
chmod -R a+rX "$new_include" "$new_lib"

if [ -e "$INCLUDE" ]; then mv "$INCLUDE" "$old_include"; fi
include_moved=yes
mv "$new_include" "$INCLUDE"
if [ -e "$LIB" ]; then mv "$LIB" "$old_lib"; fi
lib_moved=yes
mv "$new_lib" "$LIB"
finished=yes
echo "installed the headers into $INCLUDE and the archives into $LIB"
