#!/bin/sh
# Builds the AWS Common Runtime (CRT) C libraries that the Blood package aws.crt
# binds to, as static libraries, into aws/crt/vendor (headers in include/,
# archives in lib/). Blood lets a package name directories inside itself and under
# a few system trees, and nothing else: this is the one inside; it is not checked
# in. scripts/install-crt.sh copies the build under /usr/local, for a program that
# depends on aws.crt from another repository, and with --prebuilt --vendor it fills
# aws/crt/vendor from the archive of a release instead, without this build.
#
#   scripts/build-crt.sh            # fetch the pinned sources, build, install
#   CRT_JOBS=8 scripts/build-crt.sh # parallelism (default: number of CPUs)
#   scripts/build-crt.sh --pins     # print the table of what is built, and build nothing
#
# Needs: git, cmake >= 3.15, ninja (or make), a C compiler. No Go or Perl.
# Sources and build trees go to $CRT_WORK_DIR (default ~/.cache/blood-aws/crt), and one
# build at a time uses it. CRT_BUILD_TYPE is the CMake build type (default Release).
#
# CRT_PREFIX and CRT_CFLAGS build a second copy elsewhere, for example one that
# ThreadSanitizer can see into (scripts/check-shim.sh uses it):
#
#   CRT_PREFIX=/tmp/crt-tsan CRT_CFLAGS=-fsanitize=thread CC=clang scripts/build-crt.sh
#
# A library is built again when its pin, its patches or its options, those of a library
# built before it, the compiler CC names, the flags or the build type are no longer what its
# installed copy was built from.
#
# aws/crt/patches/NAME/*.patch are applied to the pinned sources of NAME, in the order of
# their names. Each says in its head why it is there and when to drop it.
#
# The licence and notice files of each library go to licenses/NAME beside include/ and lib/,
# with those of the code it bundles and compiles in, where its own licence only names them:
# a copy of the archives that leaves this machine (scripts/package-crt.sh) has to carry them.
#
# Nothing here is specific to Blood: this is the same dependency chain that
# aws-crt-python, aws-crt-java, aws-crt-swift, ... build before they add their
# own language glue on top.
set -eu

# name|repository|tag|commit, in dependency order. The commit is what the tag named when it
# was pinned here. A tag can be moved, and this is the code that speaks TLS and signs requests,
# so a checkout that is not that commit is refused. To move to another release, change both:
#
#   git ls-remote https://github.com/awslabs/aws-c-io 'refs/tags/v1.1.5*'
#
# prints the commit (for an annotated tag, on the line that ends in ^{}).
LIBS='
aws-lc|https://github.com/aws/aws-lc|v5.19.0|99ba05918ab9a80159d7404f8aefc2c21fb668ed
s2n-tls|https://github.com/aws/s2n-tls|v1.7.16|a2b91239cc587b818c4d44b6a369410be27350f1
aws-c-common|https://github.com/awslabs/aws-c-common|v1.0.8|0bd1085c424a3040bb7061f34a9f66f0d8f0ab8c
aws-c-cal|https://github.com/awslabs/aws-c-cal|v1.0.0|2441187f3bdbe0f0fe7fa5dd1736be98227ad556
aws-c-io|https://github.com/awslabs/aws-c-io|v1.1.5|a7f60214f6ab6201f882569ece32fbe02446b22f
aws-c-compression|https://github.com/awslabs/aws-c-compression|v1.0.0|891312c058e69a4d55f569f79dde1ee221982532
aws-c-http|https://github.com/awslabs/aws-c-http|v1.3.2|d73ecbe0fa253af42d74a349c077c6406d2edaf0
aws-c-sdkutils|https://github.com/awslabs/aws-c-sdkutils|v1.0.1|66a79c011dbe057fcc6e9620f93a52c2c29843e8
aws-c-auth|https://github.com/awslabs/aws-c-auth|v1.2.1|24bae874ee6964b56f1ccc9aac6cae220f699907
'

# What scripts/package-crt.sh writes into the manifest of an archive: the table as it is.
case ${1:-} in
  '') ;;
  --pins)
    [ "$#" -eq 1 ] || { echo "usage: scripts/build-crt.sh [--pins]" >&2; exit 2; }
    printf '%s\n' "$LIBS" | grep .
    exit 0
    ;;
  *)
    echo "usage: scripts/build-crt.sh [--pins]" >&2
    exit 2
    ;;
esac

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd -P)
PREFIX=${CRT_PREFIX:-$ROOT/aws/crt/vendor}
WORK=${CRT_WORK_DIR:-${XDG_CACHE_HOME:-$HOME/.cache}/blood-aws/crt}
PATCHES=$ROOT/aws/crt/patches

# On Windows this runs in Git Bash, and CMake is a Windows program: it gets paths it can read.
case $(uname -s) in
  MINGW* | MSYS* | CYGWIN*)
    WINDOWS=yes
    mkdir -p "$PREFIX" "$WORK"
    PREFIX=$(cygpath -m "$PREFIX")
    WORK=$(cygpath -m "$WORK")
    PATCHES=$(cygpath -m "$PATCHES")
    ;;
  *) WINDOWS=no ;;
esac
JOBS=${CRT_JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}
BUILD_TYPE=${CRT_BUILD_TYPE:-Release}
EXTRA_CFLAGS=${CRT_CFLAGS:-}
# Build trees are per prefix, so a second prefix never reuses objects built with other flags.
BUILD_ROOT=$WORK/build/$(printf '%s' "$PREFIX" | cksum | cut -d' ' -f1)

# On Windows CMake picks the generator: Visual Studio's, which finds the compiler itself.
# Ninja would need the compiler's environment set up around this script.
if [ "$WINDOWS" = yes ]; then
  GEN=''
elif command -v ninja >/dev/null 2>&1; then
  GEN=Ninja
else
  GEN='Unix Makefiles'
fi

say() { printf '== %s\n' "$*"; }

# A patch that nothing applies would be a fix that is believed to be there. So every entry of
# aws/crt/patches is the directory of a library of the table, and holds nothing but patches.
nl='
'
for dir in "$PATCHES"/*; do
  [ -e "$dir" ] || continue
  name=${dir##*/}
  case $LIBS in
    *"$nl$name|"*) [ -d "$dir" ] || name='' ;;
    *) name='' ;;
  esac
  if [ -z "$name" ]; then
    echo "build-crt.sh: aws/crt/patches/${dir##*/} is not the directory of a library that is built here" >&2
    exit 1
  fi
  for file in "$dir"/*; do
    [ -e "$file" ] || continue
    case $file in
      *.patch) [ ! -f "$file" ] || continue ;;
    esac
    echo "build-crt.sh: aws/crt/patches/$name/${file##*/} is not a patch: nothing would apply it" >&2
    exit 1
  done
done

# patch_sum NAME: a checksum of the patches of NAME, or nothing if it has none. It reads the
# files that fetch() applies, in that order. (4294967295 0 is the sum of nothing.)
patch_sum() {
  for patch in "$PATCHES/$1"/*.patch; do
    [ ! -f "$patch" ] || cat "$patch"
  done | cksum | tr ' ' '-' | grep -v '^4294967295-0$' || :
}

# fetch NAME URL TAG COMMIT. A checkout is kept only if it finished, holds the pinned commit
# and has the patches of today applied: the pin file is written last, so an interrupted
# clone, a pin changed above, a patch added, changed or removed, or a checkout from before
# the commits were pinned is fetched again.
fetch() {
  name=$1 url=$2 tag=$3 commit=$4
  src="$WORK/src/$name"
  patched=$(patch_sum "$name")
  pin="$tag $commit${patched:+ patched $patched}"
  if [ "$(cat "$src/.blood-aws-pin" 2>/dev/null)" = "$pin" ]; then
    return 0
  fi
  say "fetch $name $tag"
  mkdir -p "$WORK/src"
  rm -rf "$src"
  # Line ends as the repository has them, on Windows too: the patches are written for those.
  git -c advice.detachedHead=false -c core.autocrlf=false clone -q --depth 1 --branch "$tag" "$url" "$src"
  got=$(git -C "$src" rev-parse HEAD)
  if [ "$got" != "$commit" ]; then
    rm -rf "$src"
    echo "build-crt.sh: $name $tag is commit $got upstream, and $commit is pinned here:" >&2
    echo "  the tag was moved, or the pin is wrong. Nothing was built from it." >&2
    exit 1
  fi
  for patch in "$PATCHES/$name"/*.patch; do
    [ -f "$patch" ] || continue
    say "patch $name: ${patch##*/}"
    if ! git -C "$src" -c core.autocrlf=false apply --whitespace=nowarn "$patch"; then
      rm -rf "$src"
      echo "build-crt.sh: $patch does not apply to $name $tag. Nothing was built from it." >&2
      exit 1
    fi
  done
  printf '%s\n' "$pin" >"$src/.blood-aws-pin"
}

# license_refs DIRECTORY: the licence files of bundled code that the licence files at the
# top of DIRECTORY send the reader to ("See third_party/fiat/LICENSE."), as paths in the
# sources. What a file lists as not compiled into the libraries (AWS-LC's tests and tools)
# is left out.
# scripts/package-crt.sh reads the packed texts the same way and refuses to pack when one is
# missing.
license_refs() {
  for text in "$1"/*; do
    [ -f "$text" ] || continue
    awk '
    /^Third-Party Libraries \(NOT compiled/ { skip = 1 }
    /^Third-Party Libraries \(compiled/ { skip = 0 }
    skip { next }
    {
      line = $0
      while (match(line, /See [A-Za-z0-9_.\/-]+\/(LICENSE|NOTICE|COPYING)[A-Za-z0-9_.-]*/)) {
        ref = substr(line, RSTART + 4, RLENGTH - 4)
        sub(/\.$/, "", ref)
        print ref
        line = substr(line, RSTART + RLENGTH)
      }
    }' "$text"
  done | LC_ALL=C sort -u
}

# licenses NAME: the licence and notice files at the top of the sources of NAME, copied whole
# into licenses/NAME of the prefix, and under their own paths there the licence files they
# refer to, with the licence and notice files beside each: AWS-LC compiles fiat-crypto,
# s2n-bignum and the Jitter Entropy library into libcrypto, and its LICENSE only names where
# their texts are. It replaces what is there.
licenses() {
  rm -rf "$PREFIX/licenses/$1"
  mkdir -p "$PREFIX/licenses/$1"
  for file in "$WORK/src/$1"/LICENSE* "$WORK/src/$1"/NOTICE* "$WORK/src/$1"/THIRD-PARTY*; do
    [ ! -f "$file" ] || cp "$file" "$PREFIX/licenses/$1/"
  done
  if [ -z "$(ls "$PREFIX/licenses/$1")" ]; then
    echo "build-crt.sh: the sources of $1 hold no licence file: nothing of it may be handed on" >&2
    exit 1
  fi
  for ref in $(license_refs "$PREFIX/licenses/$1"); do
    case $ref in
      /* | *..*)
        echo "build-crt.sh: a licence file of $1 refers to '$ref', which is no path inside its sources" >&2
        exit 1
        ;;
    esac
    if [ ! -f "$WORK/src/$1/$ref" ]; then
      echo "build-crt.sh: a licence file of $1 refers to $ref, and its sources hold no such file" >&2
      exit 1
    fi
    mkdir -p "$PREFIX/licenses/$1/${ref%/*}"
    for file in "$WORK/src/$1/${ref%/*}"/LICENSE* "$WORK/src/$1/${ref%/*}"/NOTICE* "$WORK/src/$1/${ref%/*}"/COPYING*; do
      [ ! -f "$file" ] || cp "$file" "$PREFIX/licenses/$1/${ref%/*}/"
    done
  done
}

# licenses_complete NAME: licenses/NAME is there, with every file its texts refer to.
licenses_complete() {
  [ -d "$PREFIX/licenses/$1" ] || return 1
  for ref in $(license_refs "$PREFIX/licenses/$1"); do
    [ -f "$PREFIX/licenses/$1/$ref" ] || return 1
  done
}

# What was built so far in this run, with which options: build() adds to it.
CHAIN=''

# build NAME CMAKE_OPTIONS...
build() {
  name=$1
  shift
  pin=$(printf '%s\n' "$LIBS" | grep "^$name|") || { echo "build-crt.sh: $name is not in the table" >&2; exit 1; }
  url=$(printf '%s' "$pin" | cut -d'|' -f2)
  tag=$(printf '%s' "$pin" | cut -d'|' -f3)
  commit=$(printf '%s' "$pin" | cut -d'|' -f4)
  src="$WORK/src/$name"
  bld="$BUILD_ROOT/$name"
  stamp="$PREFIX/.built-$name"
  # What an installed copy was built from: this library, its patches and its options, and
  # those of every library built before it, because it is compiled against their headers;
  # then how.
  patched=$(patch_sum "$name")
  CHAIN="$CHAIN|$name $tag $commit $*${patched:+ patched $patched}"
  want="$tag $commit $(printf '%s' "$CHAIN|$BUILD_TYPE|$EXTRA_CFLAGS|${CC:-cc}" | cksum | tr ' ' '-')"
  if [ "$(cat "$stamp" 2>/dev/null)" = "$want" ]; then
    # A copy built before the licences were kept, or before those of bundled code were, gets
    # them now, from the pinned sources.
    if ! licenses_complete "$name"; then
      fetch "$name" "$url" "$tag" "$commit"
      licenses "$name"
    fi
    say "$name $tag: up to date"
    return 0
  fi
  fetch "$name" "$url" "$tag" "$commit"
  say "build $name $tag"
  # From nothing: a build tree keeps the compiler and the flags it was first configured with.
  rm -rf "$bld" "$stamp" "$stamp.info"
  cmake -S "$src" -B "$bld" ${GEN:+-G "$GEN"} \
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
  # --config is for a generator that builds every type from one tree, as Visual Studio's does.
  cmake --build "$bld" --config "$BUILD_TYPE" --parallel "$JOBS" >"$BUILD_ROOT/$name.build.log" 2>&1 ||
    { tail -60 "$BUILD_ROOT/$name.build.log" >&2; exit 1; }
  cmake --install "$bld" --config "$BUILD_TYPE" >"$BUILD_ROOT/$name.install.log" 2>&1 ||
    { tail -40 "$BUILD_ROOT/$name.install.log" >&2; exit 1; }
  licenses "$name"
  # What it was built with, for the manifest of an archive: CMake's own record of the compiler
  # it found and of the flags it gave it. Nothing reads it to decide what to build.
  {
    echo "generator: ${GEN:-chosen by CMake}"
    echo "build-type: $BUILD_TYPE"
    echo "options: $*"
    sed -n \
      -e 's/^set(CMAKE_C_COMPILER_ID "\(.*\)")$/compiler-id: \1/p' \
      -e 's/^set(CMAKE_C_COMPILER_VERSION "\(.*\)")$/compiler-version: \1/p' \
      "$bld"/CMakeFiles/*/CMakeCCompiler.cmake 2>/dev/null || :
    sed -n \
      -e 's/^CMAKE_C_FLAGS:[A-Z]*=\(.*\)$/c-flags: \1/p' \
      -e 's/^CMAKE_C_FLAGS_'"$(printf '%s' "$BUILD_TYPE" | tr '[:lower:]' '[:upper:]')"':[A-Z]*=\(.*\)$/c-flags-of-the-build-type: \1/p' \
      -e 's/^CMAKE_OSX_DEPLOYMENT_TARGET:[A-Z]*=\(.*\)$/macos-deployment-target: \1/p' \
      "$bld/CMakeCache.txt" 2>/dev/null || :
  } >"$PREFIX/.built-$name.info"
  printf '%s\n' "$want" >"$stamp"
}

mkdir -p "$PREFIX" "$BUILD_ROOT"

# One build at a time: two would clone into the same checkouts. The lock names the process
# that holds it, so the lock of a build that was killed is taken over. Taking over is itself
# done by one process at a time: of two that both found the holder dead, the second would
# otherwise remove the first one's new lock, and both would build.
LOCK=$WORK/.lock
lock_mine=no
takeover_mine=no
unlock() {
  if [ "$takeover_mine" = yes ]; then rmdir "$LOCK.takeover" 2>/dev/null || :; fi
  if [ "$lock_mine" = yes ]; then rm -rf "$LOCK"; fi
}
trap unlock EXIT
trap 'exit 130' INT
trap 'exit 143' TERM HUP
if mkdir "$LOCK" 2>/dev/null; then
  lock_mine=yes
else
  if ! mkdir "$LOCK.takeover" 2>/dev/null; then
    echo "build-crt.sh: another build is starting in $WORK: try again." >&2
    echo "  If none runs, remove $LOCK.takeover" >&2
    exit 1
  fi
  takeover_mine=yes
  holder=$(cat "$LOCK/pid" 2>/dev/null || :)
  if [ -z "$holder" ] || kill -0 "$holder" 2>/dev/null; then
    echo "build-crt.sh: another build${holder:+ (process $holder)} uses $WORK: wait for it." >&2
    echo "  If none runs, remove $LOCK" >&2
    exit 1
  fi
  rm -rf "$LOCK"
  if ! mkdir "$LOCK" 2>/dev/null; then
    echo "build-crt.sh: another build has just started in $WORK: wait for it." >&2
    exit 1
  fi
  lock_mine=yes
fi
printf '%s\n' "$$" >"$LOCK/pid"
if [ "$takeover_mine" = yes ]; then
  rmdir "$LOCK.takeover"
  takeover_mine=no
fi

# The archive of a release, unpacked here by `scripts/install-crt.sh --prebuilt --vendor`,
# is nothing this script built: it left no .built-NAME, so everything is built now, and the
# archive goes first, whole, with the manifest that says where its files came from.
# Only that is cleared: a MANIFEST.txt that is not an archive's (CRT_PREFIX can name any
# directory), or one beside a build of this script, is somebody's to look at first.
if [ -f "$PREFIX/MANIFEST.txt" ]; then
  if [ "$(sed -n 1p "$PREFIX/MANIFEST.txt")" != "blood-aws-crt-manifest: 1" ]; then
    echo "build-crt.sh: $PREFIX holds a MANIFEST.txt that is not the manifest of an archive of the CRT" \
      "(its first line is not 'blood-aws-crt-manifest: 1')." >&2
    echo "  Nothing was deleted and nothing was built. Build into another directory, or remove that file." >&2
    exit 1
  fi
  if [ -n "$(find "$PREFIX" -maxdepth 1 -name '.built-*' | head -n 1)" ]; then
    echo "build-crt.sh: $PREFIX holds the manifest of an archive of a release and a build of this machine (.built-*):" \
      "which of the two its files are cannot be told." >&2
    echo "  Nothing was deleted and nothing was built. Remove the directory, or its MANIFEST.txt if the build is to stay." >&2
    exit 1
  fi
  say "$PREFIX holds the archive of a release: it makes way for this build"
  (cd "$PREFIX" && rm -rf include lib licenses MANIFEST.txt)
fi

# libcrypto only: the CRT uses s2n for TLS and AWS-LC purely as the crypto backend. On Windows
# it uses neither: TLS is the system's Schannel there, and the hashes are BCrypt's.
if [ "$WINDOWS" = no ]; then
  build aws-lc -DBUILD_LIBSSL=OFF -DBUILD_TOOL=OFF -DDISABLE_GO=ON -DDISABLE_PERL=ON
  build s2n-tls -DUNSAFE_TREAT_WARNINGS_AS_ERRORS=OFF -DS2N_INSTALL_S2NC_S2ND=OFF
fi
build aws-c-common
build aws-c-cal -DUSE_OPENSSL=OFF
build aws-c-io
build aws-c-compression
build aws-c-http
build aws-c-sdkutils
build aws-c-auth

say "installed into $PREFIX"
if [ "$WINDOWS" = yes ]; then
  ls "$PREFIX/lib"/*.lib | sed 's#.*/#   #'
else
  ls "$PREFIX/lib"/*.a | sed 's#.*/#   #'
fi
