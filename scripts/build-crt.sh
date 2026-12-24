#!/bin/sh
# Builds the AWS Common Runtime (CRT) C libraries that the Blood package aws.crt
# binds to, as static libraries, into aws/crt/vendor (headers in include/,
# archives in lib/). Blood lets a package name directories inside itself and under
# a few system trees, and nothing else: this is the one inside; it is not checked
# in. scripts/install-crt.sh copies the build under /usr/local, for a program that
# depends on aws.crt from another repository.
#
#   scripts/build-crt.sh            # fetch pinned tags, build, install
#   CRT_JOBS=8 scripts/build-crt.sh # parallelism (default: number of CPUs)
#
# Needs: git, cmake >= 3.9, ninja (or make), a C compiler. No Go or Perl.
# Sources and build trees go to $CRT_WORK_DIR (default ~/.cache/blood-aws/crt).
#
# CRT_PREFIX and CRT_CFLAGS build a second copy elsewhere, for example one that
# ThreadSanitizer can see into (scripts/check-shim.sh uses it):
#
#   CRT_PREFIX=/tmp/crt-tsan CRT_CFLAGS=-fsanitize=thread CC=clang scripts/build-crt.sh
#
# Nothing here is specific to Blood: this is the same dependency chain that
# aws-crt-python, aws-crt-java, aws-crt-swift, ... build before they add their
# own language glue on top.
set -eu

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd -P)
PREFIX=${CRT_PREFIX:-$ROOT/aws/crt/vendor}
WORK=${CRT_WORK_DIR:-${XDG_CACHE_HOME:-$HOME/.cache}/blood-aws/crt}
JOBS=${CRT_JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}
BUILD_TYPE=${CRT_BUILD_TYPE:-Release}
EXTRA_CFLAGS=${CRT_CFLAGS:-}
# Build trees are per prefix, so a second prefix never reuses objects built with other flags.
BUILD_ROOT=$WORK/build/$(printf '%s' "$PREFIX" | cksum | cut -d' ' -f1)

# name|repository|tag, in dependency order.
LIBS='
aws-lc|https://github.com/aws/aws-lc|v5.19.0
s2n-tls|https://github.com/aws/s2n-tls|v1.7.16
aws-c-common|https://github.com/awslabs/aws-c-common|v1.0.8
aws-c-cal|https://github.com/awslabs/aws-c-cal|v1.0.0
aws-c-io|https://github.com/awslabs/aws-c-io|v1.1.5
aws-c-compression|https://github.com/awslabs/aws-c-compression|v1.0.0
aws-c-http|https://github.com/awslabs/aws-c-http|v1.3.2
aws-c-sdkutils|https://github.com/awslabs/aws-c-sdkutils|v1.0.1
aws-c-auth|https://github.com/awslabs/aws-c-auth|v1.2.1
'

if command -v ninja >/dev/null 2>&1; then GEN=Ninja; else GEN='Unix Makefiles'; fi

say() { printf '== %s\n' "$*"; }

# A checkout is kept only if it finished and holds the pinned tag: the tag file is written
# last, so an interrupted clone or a tag bumped above is fetched again.
fetch() {
  name=$1 url=$2 tag=$3
  src="$WORK/src/$name"
  if [ "$(cat "$src/.blood-aws-tag" 2>/dev/null)" = "$tag" ]; then
    return 0
  fi
  say "fetch $name $tag"
  mkdir -p "$WORK/src"
  rm -rf "$src"
  git -c advice.detachedHead=false clone -q --depth 1 --branch "$tag" "$url" "$src"
  printf '%s\n' "$tag" >"$src/.blood-aws-tag"
}

build() {
  name=$1
  shift
  src="$WORK/src/$name"
  bld="$BUILD_ROOT/$name"
  stamp="$PREFIX/.built-$name"
  want=$(cat "$src/.blood-aws-tag")
  if [ -f "$stamp" ] && [ "$(cat "$stamp")" = "$want" ]; then
    say "$name $want: up to date"
    return 0
  fi
  say "build $name $want"
  cmake -S "$src" -B "$bld" -G "$GEN" \
    -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
    -DCMAKE_INSTALL_PREFIX="$PREFIX" \
    -DCMAKE_PREFIX_PATH="$PREFIX" \
    -DCMAKE_INSTALL_LIBDIR=lib \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    -DBUILD_SHARED_LIBS=OFF \
    -DBUILD_TESTING=OFF \
    ${EXTRA_CFLAGS:+"-DCMAKE_C_FLAGS=$EXTRA_CFLAGS"} \
    "$@" >"$BUILD_ROOT/$name.configure.log" 2>&1 ||
    { tail -40 "$BUILD_ROOT/$name.configure.log" >&2; exit 1; }
  cmake --build "$bld" --parallel "$JOBS" >"$BUILD_ROOT/$name.build.log" 2>&1 ||
    { tail -60 "$BUILD_ROOT/$name.build.log" >&2; exit 1; }
  cmake --install "$bld" >"$BUILD_ROOT/$name.install.log" 2>&1 ||
    { tail -40 "$BUILD_ROOT/$name.install.log" >&2; exit 1; }
  printf '%s\n' "$want" >"$stamp"
}

mkdir -p "$PREFIX" "$BUILD_ROOT"

printf '%s\n' "$LIBS" | while IFS='|' read -r name url tag; do
  [ -n "$name" ] || continue
  fetch "$name" "$url" "$tag"
done

# libcrypto only: the CRT uses s2n for TLS and AWS-LC purely as the crypto backend.
build aws-lc -DBUILD_LIBSSL=OFF -DBUILD_TOOL=OFF -DDISABLE_GO=ON -DDISABLE_PERL=ON
build s2n-tls -DUNSAFE_TREAT_WARNINGS_AS_ERRORS=OFF -DS2N_INSTALL_S2NC_S2ND=OFF
build aws-c-common
build aws-c-cal -DUSE_OPENSSL=OFF
build aws-c-io
build aws-c-compression
build aws-c-http
build aws-c-sdkutils
build aws-c-auth

say "installed into $PREFIX"
ls "$PREFIX/lib"/*.a | sed 's#.*/#   #'
