#!/bin/sh
# Puts the AWS Common Runtime where a program that depends on aws.crt from Git finds it: the
# headers in /usr/local/include/blood-aws-crt, the archives in /usr/local/lib/blood-aws-crt.
# Work on this workspace does not need it: aws/crt/package.blood names aws/crt/vendor first.
#
# From a build of this machine, which is the way that trusts nobody but the pinned sources:
#
#   scripts/build-crt.sh && sudo scripts/install-crt.sh
#   sudo CRT_PREFIX=/tmp/crt-debug scripts/install-crt.sh   # another build than aws/crt/vendor
#
# From the archive a release carries for this system, with no compiler and no build:
#
#   scripts/install-crt.sh --prebuilt --version v0.7.0
#
# And away again:
#
#   sudo scripts/install-crt.sh --remove
#
# A fetched package holds only what its repository holds, so it cannot carry libraries
# built on the spot, and Blood lets a package name directories outside itself only under a
# few system trees, /usr/local/include and /usr/local/lib among them. Directories of their
# own keep the headers of AWS-LC, which are named like OpenSSL's, out of every other build
# on the machine.
#
# CRT_PREFIX names another build to copy (default: aws/crt/vendor). Write it after sudo, as
# above: sudo does not hand the variables of your shell to the command it runs.
#
# --prebuilt
#
# The archive is blood-aws-crt-VERSION-PLATFORM.tar.gz, an asset of the release VERSION of
# $CRT_REPOSITORY (default guizmaii-opensource/blood-aws), for linux-x86_64, linux-arm64,
# macos-arm64 and windows-x86_64. scripts/package-crt.sh makes it and
# .github/workflows/release-crt.yml attaches it. --version is not guessed: it is the tag your
# project depends on, because the C file of aws.crt at that tag is compiled against these
# headers. This script needs nothing else of the repository, so a copy of it alone will do.
#
# It is run without sudo. Fetching, checking and unpacking are done as you, in a temporary
# directory, and only the copy into /usr/local is run through sudo, which this script calls
# itself and says so. Three things are checked before anything is installed, and each one
# that fails stops it there:
#
#   1. The SHA-256 of the archive is the one the release publishes in its SHA256SUMS, or
#      the one you give with --sha256 HEX, in which case SHA256SUMS is not read at all.
#      That says the file is the one the release holds. It does not say who put it there:
#      whoever can change the release's assets can change both files. A sum you wrote down
#      from an earlier install, given with --sha256, is not theirs to change.
#   2. Its build provenance, when GitHub's CLI is installed and logged in:
#      `gh attestation verify` checks a signature that says this very file was built by
#      .github/workflows/release-crt.yml of that repository, on GitHub's own runners, from
#      the tag VERSION. Nobody who can only edit a release can make one. Without a usable
#      `gh` this step is left out, and the output says so in as many words.
#      --attestation require stops when it cannot be checked; --attestation skip never asks.
#   3. The archive holds plain files under its own directory and nothing else, its manifest
#      names this version and this system, and this system is not older than the one it
#      was built for (glibc on Linux, the version of macOS).
#
# --from DIR takes the archive, and SHA256SUMS, from a directory of this machine in place
# of the release: for a machine without a network, and for the checks of this repository.
#
# When no archive fits (another system or processor, a libc that is not glibc, a glibc or a
# macOS that is too old, a release without archives) it says which, installs nothing and
# ends with status 3. The way from source above always remains.
#
# Windows
#
# Run it in Git Bash, as scripts/build-crt.sh is, and without sudo. Blood lets a package
# name no directory of Windows, so aws/crt/package.blood names the same two as elsewhere,
# and Windows reads a path that starts with a slash on the drive of the directory the
# compiler was started in. They are therefore made on one drive, the one of the directory
# this script is run in: C:/usr/local/include/blood-aws-crt and C:/usr/local/lib/blood-aws-crt
# when that is C:. A project on another drive does not find them:
# CRT_INSTALL_ROOT=D: scripts/install-crt.sh ... installs there. (Elsewhere CRT_INSTALL_ROOT
# is a directory to install under, as DESTDIR is, for a look at what would be installed:
# Blood does not find anything there.)
#
# Status: 0 installed or removed, 1 refused or failed, 2 called wrongly, 3 no archive fits.
set -eu

HERE=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd -P)
SELF=$HERE/$(basename -- "$0")
ROOT=$(dirname -- "$HERE")
REPOSITORY=${CRT_REPOSITORY:-guizmaii-opensource/blood-aws}
WORKFLOW=.github/workflows/release-crt.yml

usage() {
  cat >&2 <<'EOF'
usage: scripts/install-crt.sh
       scripts/install-crt.sh --prebuilt --version vX.Y.Z [--from DIR] [--sha256 HEX]
                              [--attestation auto|require|skip]
       scripts/install-crt.sh --remove
EOF
  exit 2
}

mode=copy
version=''
from=''
pin=''
attestation=auto
while [ "$#" -gt 0 ]; do
  case $1 in
    --remove) mode=remove ;;
    --prebuilt) mode=prebuilt ;;
    --version | --from | --sha256 | --attestation)
      [ "$#" -ge 2 ] || usage
      case $1 in
        --version) version=$2 ;;
        --from) from=$2 ;;
        --sha256) pin=$2 ;;
        --attestation) attestation=$2 ;;
      esac
      shift
      ;;
    *) usage ;;
  esac
  shift
done
if [ "$mode" != prebuilt ] && [ -n "$version$from$pin" ]; then usage; fi
if [ "$mode" != prebuilt ] && [ "$attestation" != auto ]; then usage; fi

case "$(uname -s)" in
  MINGW* | MSYS* | CYGWIN*)
    WINDOWS=yes
    drive=$(pwd -W 2>/dev/null | cut -c1-2)
    case $drive in
      [A-Za-z]:) ;;
      *)
        if [ -z "${CRT_INSTALL_ROOT+set}" ]; then
          echo "install-crt.sh: cannot tell the drive of this directory: name one, CRT_INSTALL_ROOT=C:" >&2
          exit 1
        fi
        ;;
    esac
    DEST=${CRT_INSTALL_ROOT-$drive}
    ext=lib
    probe=aws-c-auth.lib
    ;;
  *)
    WINDOWS=no
    DEST=${CRT_INSTALL_ROOT-}
    ext=a
    probe=libaws-c-auth.a
    ;;
esac
INCLUDE=$DEST/usr/local/include/blood-aws-crt
LIB=$DEST/usr/local/lib/blood-aws-crt

if [ "$mode" = remove ]; then
  rm -rf "$INCLUDE" "$LIB"
  echo "removed $INCLUDE and $LIB"
  exit 0
fi

# Everything below ends through finish(): the temporary directory of --prebuilt goes, and an
# install that was interrupted is put back.
work=''
installing=no
new_include=$INCLUDE.new.$$
new_lib=$LIB.new.$$
old_include=$INCLUDE.old.$$
old_lib=$LIB.old.$$
# "yes" from the moment a place no longer holds the old install: it is then empty or new.
include_moved=no
lib_moved=no
finished=no
finish() {
  if [ -n "$work" ]; then rm -rf "$work"; fi
  [ "$installing" = yes ] || return 0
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

if [ "$WINDOWS" = yes ]; then
  from_source="scripts/build-crt.sh && scripts/install-crt.sh"
else
  from_source="scripts/build-crt.sh && sudo scripts/install-crt.sh"
fi

# refuse TEXT...: something is not what it has to be. Nothing was installed.
refuse() {
  printf 'install-crt.sh: %s\n' "$@" >&2
  echo "install-crt.sh: nothing was installed." >&2
  exit 1
}

# unfit TEXT...: there is no archive for this machine or this release.
unfit() {
  printf 'install-crt.sh: %s\n' "$@" >&2
  echo "install-crt.sh: nothing was installed. Build the CRT from source instead, in a clone of the release:" >&2
  echo "    $from_source" >&2
  exit 3
}

sha256() {
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$1" | cut -d' ' -f1
  elif command -v shasum >/dev/null 2>&1; then
    shasum -a 256 "$1" | cut -d' ' -f1
  else
    refuse "neither sha256sum nor shasum is installed: the archive cannot be checked"
  fi
}

# at_least A B: version A is B or newer, part by part.
at_least() {
  awk -v a="$1" -v b="$2" 'BEGIN {
    n = split(a, x, "."); m = split(b, y, ".")
    for (i = 1; i <= (n > m ? n : m); i++) {
      if (x[i] + 0 > y[i] + 0) exit 0
      if (x[i] + 0 < y[i] + 0) exit 1
    }
    exit 0
  }'
}

# get NAME LIMIT: the file NAME of the release, or of --from, into $work/got, at most LIMIT
# bytes of it. Status 1 when there is no such file, which is not an error of the transfer.
get() {
  rm -f "$work/got/$1"
  if [ -n "$from" ]; then
    [ -f "$from/$1" ] || return 1
    cp "$from/$1" "$work/got/$1"
  else
    url=https://github.com/$REPOSITORY/releases/download/$version/$1
    # -q first: no ~/.curlrc adds an option. HTTPS only, through the redirect to where
    # GitHub keeps the assets too, and the address is taken as it is written.
    code=$(curl -q --silent --show-error --globoff --location --max-redirs 5 \
      --proto =https --proto-redir =https --retry 3 --connect-timeout 30 --max-time 600 \
      --max-filesize "$2" -o "$work/got/$1" -w '%{http_code}' -- "$url") ||
      refuse "could not fetch $url (see curl's message above)"
    case $code in
      200) ;;
      404)
        rm -f "$work/got/$1"
        return 1
        ;;
      *) refuse "$url answers HTTP $code" ;;
    esac
  fi
  if [ "$(wc -c <"$work/got/$1")" -gt "$2" ]; then
    refuse "$1 is larger than $2 bytes: not what a release holds"
  fi
}

prebuilt() {
  case $version in
    '') echo "install-crt.sh: --prebuilt needs --version: the tag your project depends on, as in --version v0.7.0" >&2; exit 2 ;;
    v[0-9]*) ;;
    *) echo "install-crt.sh: '$version' is not a version: write it as the tag is, v0.7.0" >&2; exit 2 ;;
  esac
  case $version in
    *[!A-Za-z0-9.+-]*) echo "install-crt.sh: '$version' holds more than letters, digits, '.', '+' and '-'" >&2; exit 2 ;;
  esac
  case $attestation in
    auto | require | skip) ;;
    *) usage ;;
  esac
  if [ -n "$pin" ]; then
    pin=$(printf '%s' "$pin" | tr 'A-F' 'a-f')
    case $pin in
      *[!0-9a-f]*) echo "install-crt.sh: --sha256 takes 64 hexadecimal digits" >&2; exit 2 ;;
    esac
    [ "${#pin}" -eq 64 ] || { echo "install-crt.sh: --sha256 takes 64 hexadecimal digits" >&2; exit 2; }
  fi
  if [ -n "$from" ] && [ ! -d "$from" ]; then
    echo "install-crt.sh: --from $from is not a directory" >&2
    exit 2
  fi

  case "$(uname -s) $(uname -m)" in
    "Linux x86_64") platform=linux-x86_64 ;;
    "Linux aarch64" | "Linux arm64") platform=linux-arm64 ;;
    "Darwin arm64") platform=macos-arm64 ;;
    MINGW*" x86_64" | MSYS*" x86_64" | CYGWIN*" x86_64") platform=windows-x86_64 ;;
    *) unfit "no archive is made for $(uname -s) on $(uname -m)." ;;
  esac
  host_glibc=''
  if [ "$platform" != "${platform#linux-}" ]; then
    # "glibc 2.39". musl has no such answer, and the archives call functions only glibc has.
    host_glibc=$(getconf GNU_LIBC_VERSION 2>/dev/null | sed -n 's/^glibc //p')
    [ -n "$host_glibc" ] || unfit "the archives for Linux are built against glibc, and this system's libc is another."
  fi
  if [ -n "$from" ]; then
    where="the directory $from"
  else
    command -v curl >/dev/null 2>&1 || refuse "curl is not installed: it fetches the archive"
    where="the release $version of $REPOSITORY"
  fi

  base=blood-aws-crt-$version-$platform
  archive=$base.tar.gz
  work=$(mktemp -d "${TMPDIR:-/tmp}/crt-prebuilt.XXXXXX")
  mkdir "$work/got" "$work/unpacked"

  echo "== $archive, from $where"
  if [ -n "$pin" ]; then
    want=$pin
    anchor="the SHA-256 given with --sha256"
  else
    get SHA256SUMS 65536 ||
      unfit "$where has no SHA256SUMS: it carries no archives of the CRT (the releases before v0.7.0 carry none)."
    want=$(awk -v name="$archive" '$2 == name || $2 == "*" name { print $1 }' "$work/got/SHA256SUMS")
    [ -n "$want" ] || unfit "SHA256SUMS of $where names no $archive: there is no archive for this system in it."
    case $want in
      *[!0-9a-f]*) refuse "SHA256SUMS of $where does not give $archive one SHA-256" ;;
    esac
    [ "${#want}" -eq 64 ] || refuse "SHA256SUMS of $where does not give $archive one SHA-256"
    anchor="SHA256SUMS of $where"
  fi
  get "$archive" 67108864 || unfit "$where has no $archive."
  got=$(sha256 "$work/got/$archive")
  if [ "$got" != "$want" ]; then
    refuse "$archive is not the file that was expected." \
      "    its SHA-256:  $got" \
      "    expected:     $want  ($anchor)"
  fi
  echo "== SHA-256 $got, as in $anchor"

  provenance="not checked"
  if [ "$attestation" = skip ]; then
    echo "== build provenance: not checked (--attestation skip)"
  elif ! command -v gh >/dev/null 2>&1 || ! gh auth status >/dev/null 2>&1; then
    if command -v gh >/dev/null 2>&1; then why="GitHub's CLI is not logged in (gh auth login)"; else why="GitHub's CLI, gh, is not installed"; fi
    [ "$attestation" = auto ] || refuse "the build provenance of $archive cannot be checked: $why."
    echo "== build provenance: NOT CHECKED: $why."
    echo "   The SHA-256 says this is the file of $where. It does not say who built it."
  else
    # The signature has to be of the release workflow of that repository, run on GitHub's
    # own runners for the tag itself: a workflow of a branch or of a fork signs as another.
    if ! gh attestation verify "$work/got/$archive" --repo "$REPOSITORY" \
      --signer-workflow "$REPOSITORY/$WORKFLOW" --source-ref "refs/tags/$version" \
      --deny-self-hosted-runners >"$work/attestation.log" 2>&1; then
      cat "$work/attestation.log" >&2
      refuse "GitHub has no proof that $archive was built by $WORKFLOW of $REPOSITORY from the tag $version." \
        "    (--attestation skip installs it on its SHA-256 alone.)"
    fi
    provenance="built by $WORKFLOW of $REPOSITORY from the tag $version (gh attestation verify)"
    echo "== build provenance: $provenance"
  fi

  # Plain files under the archive's own directory, and nothing else: no link, no device, no
  # name that leads out of it.
  tar -tzf "$work/got/$archive" >"$work/names" 2>/dev/null || refuse "$archive is not a gzipped tar archive"
  tar -tvzf "$work/got/$archive" 2>/dev/null | cut -c1 | sort -u >"$work/kinds"
  if [ "$(cat "$work/kinds")" != "-" ]; then refuse "$archive holds something that is not a plain file"; fi
  if grep -v "^$base/" "$work/names" | grep -q . || grep -E -q '(^|/)\.\.(/|$)' "$work/names"; then
    refuse "$archive holds files outside $base/"
  fi
  tar -xzf "$work/got/$archive" -C "$work/unpacked" --no-same-owner --no-same-permissions ||
    refuse "$archive does not unpack"
  manifest=$work/unpacked/$base/MANIFEST.txt
  [ -f "$manifest" ] || refuse "$archive has no MANIFEST.txt"
  field() { sed -n "s/^$1: //p" "$manifest" | head -n 1; }
  [ "$(field blood-aws-crt-manifest)" = 1 ] || refuse "$archive has a manifest this script does not read"
  [ "$(field version)" = "$version" ] || refuse "$archive says it is of $(field version), not of $version"
  [ "$(field platform)" = "$platform" ] || refuse "$archive says it is for $(field platform), not for $platform"
  case $platform in
    linux-*)
      floor=$(field glibc-min)
      [ -n "$floor" ] || refuse "$archive does not say which glibc it needs"
      at_least "$host_glibc" "$floor" ||
        unfit "$archive needs glibc $floor or newer (it calls $(field glibc-min-because)), and this system has glibc $host_glibc."
      ;;
    macos-*)
      floor=$(field macos-min)
      [ -n "$floor" ] || refuse "$archive does not say which macOS it needs"
      host=$(sw_vers -productVersion)
      at_least "$host" "$floor" ||
        unfit "$archive needs macOS $floor or newer, and this is macOS $host."
      ;;
  esac
  PREFIX=$work/unpacked/$base
  summary="$archive (SHA-256 $got; build provenance: $provenance)"
}

if [ "$mode" = prebuilt ]; then
  prebuilt
  # The copy needs root where /usr/local is root's. Only that is run through sudo.
  parent=$LIB
  while [ ! -e "$parent" ]; do parent=$(dirname -- "$parent"); done
  if [ "$WINDOWS" = no ] && [ "$(id -u)" -ne 0 ] && [ ! -w "$parent" ]; then
    command -v sudo >/dev/null 2>&1 || refuse "$LIB is not yours to write, and there is no sudo: run this as root"
    echo "== sudo, for the copy into $INCLUDE and $LIB"
    sudo env CRT_PREFIX="$PREFIX" CRT_INSTALL_ROOT="$DEST" sh "$SELF" ||
      refuse "the copy into $INCLUDE and $LIB failed"
    echo "== installed $summary"
    exit 0
  fi
else
  PREFIX=${CRT_PREFIX:-$ROOT/aws/crt/vendor}
  summary=''
fi

if [ ! -f "$PREFIX/lib/$probe" ] || [ ! -d "$PREFIX/include/aws" ]; then
  echo "install-crt.sh: no built CRT at $PREFIX: run scripts/build-crt.sh first" >&2
  exit 1
fi

# Each directory is copied next to its place and replaced whole, so that nothing of an older
# version stays behind. What is there is moved aside, the copies are moved in, and only then is
# the old install deleted: a run that is interrupted leaves the install that was there, both
# directories of it, and one that is not leaves the new one.
installing=yes
rm -rf "$new_include" "$new_lib" "$old_include" "$old_lib"
mkdir -p "$new_include" "$new_lib"
cp -R "$PREFIX/include/." "$new_include/"
cp "$PREFIX"/lib/*."$ext" "$new_lib/"
# What the libraries are and whose: the licences, and for an archive of a release its manifest.
if [ -d "$PREFIX/licenses" ]; then cp -R "$PREFIX/licenses" "$new_lib/licenses"; fi
if [ -f "$PREFIX/MANIFEST.txt" ]; then cp "$PREFIX/MANIFEST.txt" "$new_lib/MANIFEST.txt"; fi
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
if [ -n "$summary" ]; then echo "== installed $summary"; fi
