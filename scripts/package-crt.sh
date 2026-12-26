#!/bin/sh
# Packs a built AWS Common Runtime into the archive that `scripts/install-crt.sh --prebuilt`
# installs: what `scripts/install-crt.sh` copies under /usr/local, and nothing else.
#
#   scripts/package-crt.sh v0.7.0 OUT            # pack aws/crt/vendor (or $CRT_PREFIX) as it is
#   scripts/package-crt.sh --build v0.7.0 OUT    # build the way a release does, then pack
#
# It writes OUT/blood-aws-crt-VERSION-PLATFORM.tar.gz and, over every archive OUT then holds,
# OUT/SHA256SUMS. PLATFORM is linux-x86_64, linux-arm64, macos-arm64 or windows-x86_64: the
# machine it runs on, named as Blood names its own toolchains. One archive holds, in a
# directory of its name:
#
#   include/        the headers, as scripts/build-crt.sh installed them
#   lib/            the static archives (lib*.a, on Windows *.lib)
#   licenses/NAME/  the licence and notice files of each library, and under their own paths
#                   those of the code it bundles, which its licence only names
#   MANIFEST.txt    what it was built from, with what, and the SHA-256 of every file
#
# --build builds in a place of its own, $CRT_ARCHIVE_DIR (default ~/.cache/blood-aws/crt-archive),
# with what makes two builds of the same sources give the same bytes: the directory of the
# build is taken out of the file names the compiler writes into the objects, and macOS is told
# which version to build for. .github/workflows/release-crt.yml runs it on a machine that
# has built nothing before, and attaches the result to the release.
#
# What is the same from one run to the next, and what is not:
#   - The archive of a given build is: names in order, one date (that of the commit), no owner.
#   - Two --build runs on Linux with the same compiler give the same bytes: checked.
#   - Another compiler, another version of it or of the system's headers gives other objects.
#     The manifest says which were used.
#   - On macOS the same is meant (ZERO_AR_DATE, a fixed deployment target) and was not checked.
#   - On Windows nothing is done for it: MSVC writes the build's paths and times into objects.
#
# Needs git, tar, gzip and sha256sum or shasum; on Linux nm and objdump too, to work out the
# oldest glibc the archives link against. --build needs what scripts/build-crt.sh needs.
set -eu

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd -P)

usage() {
  echo "usage: scripts/package-crt.sh [--build] VERSION OUT_DIR" >&2
  exit 2
}

build=no
if [ "${1:-}" = "--build" ]; then
  build=yes
  shift
fi
[ "$#" -eq 2 ] || usage
version=$1
out=$2
# The version goes into a file name and into the address the installer asks for.
# The same reading as scripts/install-crt.sh has: vX.Y.Z, or vX.Y.Z-rc.1 for a release that
# comes before it.
case $version in
  *[!A-Za-z0-9.+-]*) echo "package-crt.sh: '$version' holds more than letters, digits, '.', '+' and '-'" >&2; exit 2 ;;
esac
if ! printf '%s\n' "$version" |
  grep -E -q -x 'v[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z-]+(\.[0-9A-Za-z-]+)*)?(\+[0-9A-Za-z-]+(\.[0-9A-Za-z-]+)*)?'; then
  echo "package-crt.sh: '$version' is not a version: write it as the tag is, v0.7.0 or v0.7.0-rc.1" >&2
  exit 2
fi

case "$(uname -s) $(uname -m)" in
  "Linux x86_64") platform=linux-x86_64 ;;
  "Linux aarch64" | "Linux arm64") platform=linux-arm64 ;;
  "Darwin arm64") platform=macos-arm64 ;;
  MINGW*" x86_64" | MSYS*" x86_64" | CYGWIN*" x86_64") platform=windows-x86_64 ;;
  *)
    echo "package-crt.sh: no archive is made for $(uname -s) $(uname -m): Blood has no toolchain for it" >&2
    exit 1
    ;;
esac

sha256() {
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$1" | cut -d' ' -f1
  elif command -v shasum >/dev/null 2>&1; then
    shasum -a 256 "$1" | cut -d' ' -f1
  else
    echo "package-crt.sh: neither sha256sum nor shasum is installed" >&2
    exit 1
  fi
}

say() { printf '== %s\n' "$*"; }

dir=''
if [ "$build" = yes ]; then
  dir=${CRT_ARCHIVE_DIR:-${XDG_CACHE_HOME:-$HOME/.cache}/blood-aws/crt-archive}
  mkdir -p "$dir"
  dir=$(CDPATH='' cd -- "$dir" && pwd -P)
  CRT_PREFIX=$dir/prefix
  CRT_WORK_DIR=$dir/work
  export CRT_PREFIX CRT_WORK_DIR
  case $platform in
    windows-*) ;;
    *)
      # The compiler writes the name of each source file into the objects (__FILE__, in the
      # messages of the libraries): without this they would name this machine's directory.
      # The headers a library installed are such files too, for the libraries built after it.
      CRT_CFLAGS="-ffile-prefix-map=$dir=/blood-aws-crt${CRT_CFLAGS:+ $CRT_CFLAGS}"
      export CRT_CFLAGS
      ;;
  esac
  if [ "$platform" = macos-arm64 ]; then
    # The oldest macOS Blood runs on. Without it the objects are for the version of the
    # machine that builds, whatever that is that day. And no dates in the archives.
    MACOSX_DEPLOYMENT_TARGET=${MACOSX_DEPLOYMENT_TARGET:-15.0}
    ZERO_AR_DATE=1
    export MACOSX_DEPLOYMENT_TARGET ZERO_AR_DATE
  fi
  say "build, for $platform, in $dir"
  "$ROOT/scripts/build-crt.sh"
  mode="scripts/package-crt.sh --build"
else
  mode="scripts/package-crt.sh, from a build that was there"
fi
PREFIX=${CRT_PREFIX:-$ROOT/aws/crt/vendor}

case $platform in
  windows-*) ext=lib probe=aws-c-auth.lib ;;
  *) ext=a probe=libaws-c-auth.a ;;
esac
if [ ! -f "$PREFIX/lib/$probe" ] || [ ! -d "$PREFIX/include/aws" ]; then
  echo "package-crt.sh: no built CRT at $PREFIX: run scripts/build-crt.sh first" >&2
  exit 1
fi

pins=$("$ROOT/scripts/build-crt.sh" --pins)
# Only what was built here is packed and named: on Windows that is seven of the nine.
built=''
for line in $pins; do
  name=${line%%|*}
  [ -f "$PREFIX/.built-$name" ] || continue
  rest=${line#*|}
  url=${rest%%|*}
  rest=${rest#*|}
  tag=${rest%%|*}
  commit=${rest#*|}
  # The copy that is there has to be the one the table names today.
  case "$(cat "$PREFIX/.built-$name")" in
    "$tag $commit "*) ;;
    *)
      echo "package-crt.sh: $PREFIX holds another $name than $tag ($commit): run scripts/build-crt.sh" >&2
      exit 1
      ;;
  esac
  if [ ! -d "$PREFIX/licenses/$name" ]; then
    echo "package-crt.sh: $PREFIX has no licences of $name: run scripts/build-crt.sh, which adds them" >&2
    exit 1
  fi
  if [ "$build" = yes ] && [ ! -f "$PREFIX/.built-$name.info" ]; then
    echo "package-crt.sh: $PREFIX does not say what $name was built with" >&2
    exit 1
  fi
  built="$built $name"
done
if [ -z "$built" ]; then
  echo "package-crt.sh: nothing in $PREFIX was built by scripts/build-crt.sh" >&2
  exit 1
fi

# The date every file of the archive carries: that of the commit.
if ! commit_id=$(git -C "$ROOT" rev-parse HEAD 2>/dev/null); then
  echo "package-crt.sh: $ROOT is not a Git checkout: an archive says which commit it is of" >&2
  exit 1
fi
epoch=${SOURCE_DATE_EPOCH:-$(git -C "$ROOT" log -1 --format=%ct)}
changed=''
if [ -n "$(git -C "$ROOT" status --porcelain -- scripts/build-crt.sh scripts/package-crt.sh aws/crt 2>/dev/null)" ]; then
  changed=' with uncommitted changes to the scripts or to aws/crt'
fi

mkdir -p "$out"
out=$(CDPATH='' cd -- "$out" && pwd -P)
base=blood-aws-crt-$version-$platform
work=$(mktemp -d "${TMPDIR:-/tmp}/crt-archive.XXXXXX")
trap 'rm -rf "$work"' EXIT
trap 'exit 1' HUP INT QUIT PIPE TERM
stage=$work/$base
mkdir -p "$stage/include" "$stage/lib" "$stage/licenses"

say "pack $PREFIX as $base"
cp -R "$PREFIX/include/." "$stage/include/"
cp "$PREFIX"/lib/*."$ext" "$stage/lib/"
for name in $built; do
  cp -R "$PREFIX/licenses/$name" "$stage/licenses/$name"
done

# A licence that only says where the licence of bundled code is ("See
# third_party/fiat/LICENSE.") is half a licence without that file: AWS-LC compiles
# fiat-crypto, s2n-bignum and the Jitter Entropy library into libcrypto. Every file the
# packed texts send the reader to has to be packed, under that very path. What a text lists
# as not compiled into the libraries is not asked for. scripts/build-crt.sh copies them; this
# reads the texts again and takes nothing on trust.
missing=''
for name in $built; do
  for text in "$stage/licenses/$name"/*; do
    [ -f "$text" ] || continue
    for ref in $(awk '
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
      }' "$text"); do
      case $ref in
        /* | *..*) missing="$missing licenses/$name/${text##*/}:$ref" ;;
        *) [ -f "$stage/licenses/$name/$ref" ] || missing="$missing licenses/$name/${text##*/}:$ref" ;;
      esac
    done
  done
done
if [ -n "$missing" ]; then
  echo "package-crt.sh: a licence refers to a file that is not packed with it (text:file it names):" >&2
  printf '    %s\n' $missing >&2
  echo "  run scripts/build-crt.sh, which copies them from the pinned sources" >&2
  exit 1
fi

# glibc_floor: the oldest glibc that has every function the archives call. A static archive
# names functions, not versions of them, so what matters is when each first appeared: stat
# is of 2.33, and a build against the headers of 2.38 calls __isoc23_strtol, which no older
# glibc has. Read from this machine's own libc, which lists every version of every symbol.
glibc_floor() {
  for tool in nm objdump; do
    command -v "$tool" >/dev/null 2>&1 || {
      echo "package-crt.sh: $tool is not installed: it reads which functions the archives call" >&2
      exit 1
    }
  done
  libs=''
  for lib in libc.so.6 libm.so.6; do
    path=$("${CC:-cc}" -print-file-name="$lib")
    [ -f "$path" ] || { echo "package-crt.sh: cannot find this machine's $lib" >&2; exit 1; }
    libs="$libs $path"
  done
  nm -g --defined-only "$stage"/lib/*.a 2>/dev/null | awk 'NF == 3 { print $3 }' | sort -u >"$work/defined"
  nm -u "$stage"/lib/*.a 2>/dev/null | awk '$1 == "U" { print $2 }' | sort -u >"$work/undefined"
  comm -23 "$work/undefined" "$work/defined" >"$work/needed"
  # shellcheck disable=SC2086
  objdump -T $libs | awk '
    { for (i = 1; i < NF; i++) if ($i ~ /^\(?GLIBC_[0-9.]+\)?$/) { v = $i; gsub(/[()]|GLIBC_/, "", v); print $NF, v } }
  ' >"$work/provided"
  awk '
    function rank(v,   p) { split(v, p, "."); return p[1] * 1000000 + p[2] * 1000 + p[3] }
    NR == FNR { need[$1] = 1; next }
    ($1 in need) && (!($1 in first) || rank($2) < rank(first[$1])) { first[$1] = $2 }
    END {
      floor = ""
      for (s in first) if (floor == "" || rank(first[s]) > rank(floor)) { floor = first[s]; why = s }
      if (floor == "") exit 1
      print floor, why
    }
  ' "$work/needed" "$work/provided"
}

{
  echo "blood-aws-crt-manifest: 1"
  echo "version: $version"
  echo "platform: $platform"
  if [ -n "${GITHUB_SERVER_URL:-}" ] && [ -n "${GITHUB_REPOSITORY:-}" ]; then
    echo "repository: $GITHUB_SERVER_URL/$GITHUB_REPOSITORY"
  fi
  echo "commit: $commit_id$changed"
  echo "packed-by: $mode"
  if [ -n "${GITHUB_WORKFLOW_REF:-}" ]; then
    echo "workflow: $GITHUB_WORKFLOW_REF"
    echo "runner-image: ${ImageOS:-unknown} ${ImageVersion:-unknown}"
  fi
  echo "build-script: $(sha256 "$ROOT/scripts/build-crt.sh")  scripts/build-crt.sh"
  # Not in the archive: Blood compiles it, from the package, against these headers.
  echo "shim: $(sha256 "$ROOT/aws/crt/shim.c")  aws/crt/shim.c"
  for name in $built; do
    line=$(printf '%s\n' "$pins" | grep "^$name|")
    rest=${line#*|}
    url=${rest%%|*}
    rest=${rest#*|}
    echo "library: $name ${rest%%|*} ${rest#*|} $url"
    for patch in "$ROOT/aws/crt/patches/$name"/*.patch; do
      [ -f "$patch" ] || continue
      echo "patch: $(sha256 "$patch")  aws/crt/patches/$name/${patch##*/}"
    done
    if [ -f "$PREFIX/.built-$name.info" ]; then
      # Without the directory of the build, which is in the flags and is nobody's business:
      # the manifest of the same build is then the same wherever it was made.
      sed "s/^/built: $name: /" "$PREFIX/.built-$name.info" | awk -v dir="${dir:-}" '
        dir != "" { while ((at = index($0, dir)) > 0) $0 = substr($0, 1, at - 1) "BUILD" substr($0, at + length(dir)) }
        { print }'
    else
      echo "built: $name: not recorded (built before scripts/build-crt.sh kept it)"
    fi
  done
  case $platform in
    linux-*)
      echo "built-on: $(getconf GNU_LIBC_VERSION 2>/dev/null || echo 'a libc that is not glibc')"
      floor=$(glibc_floor) || { echo "package-crt.sh: the archives call no function of glibc?" >&2; exit 1; }
      echo "glibc-min: ${floor%% *}"
      echo "glibc-min-because: ${floor#* }"
      ;;
    macos-*)
      echo "built-on: macOS $(sw_vers -productVersion)"
      # What the objects say they are for, which is what the linker compares.
      min=$(otool -l "$stage/lib/libaws-c-common.a" 2>/dev/null | awk '$1 == "minos" { print $2; exit }')
      if [ -z "$min" ]; then
        echo "package-crt.sh: cannot read which macOS the objects are built for (otool -l)" >&2
        exit 1
      fi
      echo "macos-min: $min"
      ;;
    windows-*)
      echo "built-on: $(uname -s)"
      ;;
  esac
  (cd "$stage" && find include lib licenses -type f | LC_ALL=C sort) | while IFS= read -r file; do
    echo "file: $(sha256 "$stage/$file")  $file"
  done
} >"$stage/MANIFEST.txt"

# One date, plain modes, names in order, no owner: the archive of a build is then always
# the same bytes. The list holds files only, and tar makes the directories they are in.
if date -u -d "@$epoch" +%Y%m%d%H%M.%S >/dev/null 2>&1; then
  stamp=$(date -u -d "@$epoch" +%Y%m%d%H%M.%S)
else
  stamp=$(date -u -r "$epoch" +%Y%m%d%H%M.%S)
fi
find "$stage" -type d -exec chmod 755 {} +
find "$stage" -type f -exec chmod 644 {} +
(cd "$work" && find "$base" -type f | LC_ALL=C sort) >"$work/files"
# The installer takes names of letters, digits, '.', '_', '+', '-' and '/', and nothing above
# the bounds below: what it would refuse is not packed.
if grep -v -E -q '^[A-Za-z0-9._+/-]+$' "$work/files"; then
  echo "package-crt.sh: a file name holds more than letters, digits, '.', '_', '+', '-' and '/':" >&2
  grep -v -E '^[A-Za-z0-9._+/-]+$' "$work/files" >&2
  exit 1
fi
entries=$(wc -l <"$work/files" | tr -d ' ')
if [ "$entries" -gt 2000 ]; then
  echo "package-crt.sh: $entries files, and scripts/install-crt.sh takes 2000 at most: raise both" >&2
  exit 1
fi
(cd "$work" && TZ=UTC xargs touch -t "$stamp" <files)
if tar --version 2>/dev/null | grep -q 'GNU tar'; then
  (cd "$work" && tar -cf - --format=ustar --owner=0 --group=0 --numeric-owner -T files)
else
  (cd "$work" && tar -cf - --format ustar --uid 0 --gid 0 -T files)
fi | gzip -n -9 >"$work/$base.tar.gz"
if [ "$(wc -c <"$work/$base.tar.gz")" -gt 67108864 ] ||
  [ "$(gzip -dc <"$work/$base.tar.gz" | wc -c)" -gt 209715200 ]; then
  echo "package-crt.sh: the archive is above 64 MiB, or 200 MiB unpacked, which is what scripts/install-crt.sh takes: raise both" >&2
  exit 1
fi
mv "$work/$base.tar.gz" "$out/$base.tar.gz"

# The sums of every archive that is there, as sha256sum -c reads them.
(
  cd "$out"
  for archive in blood-aws-crt-*.tar.gz; do
    printf '%s  %s\n' "$(sha256 "$archive")" "$archive"
  done
) >"$work/SHA256SUMS"
mv "$work/SHA256SUMS" "$out/SHA256SUMS"

say "$out/$base.tar.gz"
grep -v '^file: \|^built: ' "$stage/MANIFEST.txt" | sed 's/^/   /'
say "sha256 $(sha256 "$out/$base.tar.gz")"
