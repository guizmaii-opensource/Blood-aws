#!/bin/sh
# Puts the AWS Common Runtime where a program that depends on aws.crt from Git finds it: the
# headers in /usr/local/include/blood-aws-crt, the archives in /usr/local/lib/blood-aws-crt.
# Work on this workspace does not need it: aws/crt/package.blood names aws/crt/vendor first,
# which scripts/build-crt.sh fills, or --vendor below without a build. On Windows --vendor
# is all there is: see "Windows".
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
# From the same archive into aws/crt/vendor of this clone, in place of scripts/build-crt.sh:
#
#   scripts/install-crt.sh --prebuilt --version v0.7.0 --vendor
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
# What is installed is 0755 and 0644, whatever the umask, the modes of what is copied or
# those an archive gives. It is root's when it is installed through sudo or as root;
# otherwise it is yours. sudo is used only where it is needed: where /usr/local/include and
# /usr/local/lib are yours to write (Homebrew on an Intel Mac, a member of the group staff
# on Debian, any CRT_INSTALL_ROOT of yours), nothing is run as root and nothing changes
# owner. The line that ends an install says whose it is, and a warning says when one of the
# two directories it was put in is not root's alone to write: whoever can write there can
# replace what every build on the machine links, whoever owns the files.
#
# How root comes into it. Without sudo in front, everything is prepared as you, in a
# temporary directory only you can read (mktemp -d, mode 0700), and one command is then run
# through sudo: /bin/sh with a text that is written in this file, that takes the prepared
# directory and the two places as arguments, and that copies into directories it has just
# made itself, under names nobody can tell beforehand, sets owner and modes, and moves into
# place. This script is never run again as root, and that command depends on
# nothing of yours: not on how this script was started, not on PATH, not on the environment.
# What it copies is what was checked, out of a directory that only you, the one who asked
# for the install, could have changed in between.
#
# --prebuilt
#
# The archive is blood-aws-crt-VERSION-PLATFORM.tar.gz, an asset of the release VERSION of
# $CRT_REPOSITORY (default guizmaii-opensource/blood-aws), for linux-x86_64, linux-arm64,
# macos-arm64 and windows-x86_64. scripts/package-crt.sh makes it and
# .github/workflows/release-crt.yml attaches it. --version is not guessed: it is the tag your
# project depends on (v0.7.0, or v0.7.0-rc.1 for a release before it), because the C file of
# aws.crt at that tag is compiled against these headers.
#
# This mode reads no other file of the repository, so this script is enough, as a file or on
# the standard input of sh:
#
#   sh install-crt.sh --prebuilt --version v0.7.0
#   sh -s -- --prebuilt --version v0.7.0 < install-crt.sh
#
# It is then this script that you trust to do the checking below: take it from the tag you
# install, over HTTPS from the repository, and read it if you have doubts.
#
# It is run without sudo (see "How root comes into it"). These are checked before anything
# is installed, and each one that fails stops it there:
#
#   1. The SHA-256 of the archive is the one the release publishes in its SHA256SUMS, or
#      the one you give with --sha256 HEX, in which case SHA256SUMS is not read at all.
#      That says the file is the one the release holds. It does not say who put it there:
#      whoever can change the release's assets can change both files. A sum you wrote down
#      from an earlier install, given with --sha256, is not theirs to change.
#   2. Its build provenance, when GitHub's CLI is installed and logged in:
#      `gh attestation verify` checks a signature that says this very file was built by
#      .github/workflows/release-crt.yml of that repository, on GitHub's own runners, from
#      the tag VERSION. Nobody who can only edit a release can make one.
#        --attestation require   stops when it cannot be checked.
#        --attestation skip      never asks.
#        --source-digest COMMIT  asks in addition that the tag was that commit (40
#                                hexadecimal digits) when the archive was built: a tag can
#                                be moved, a commit cannot. It makes the check required.
#      Without them, and without a usable `gh`, the archive is installed on its SHA-256
#      alone, and the last line this script prints says so in capitals:
#      BUILD PROVENANCE: NOT CHECKED.
#   3. The archive unpacks to at most 200 MiB in at most 2000 files, all of them plain
#      files with plain names under the archive's own directory: no link, no device, no name
#      that leads elsewhere.
#   4. Its manifest names this version and this system, lists every file that was unpacked
#      with its SHA-256, and each file is that. This system is not older than the one it
#      was built for (glibc on Linux, the version of macOS).
#
# --from DIR takes the archive, and SHA256SUMS, from a directory of this machine in place
# of the release: for a machine without a network, and for the checks of this repository.
#
# --provenance FILE --version VERSION [--source-digest COMMIT] does check 2 alone, on any
# archive of that release whatever system it is for, and installs nothing: the release
# workflow asks it about each archive before it attaches them, with the very words an
# install uses.
#
# When no archive fits (another system or processor, a libc that is not glibc, a glibc or a
# macOS that is too old, a release without archives) it says which, installs nothing and
# ends with status 3. The way from source above always remains.
#
# --vendor
#
# With --prebuilt: the archive, checked as above, is unpacked into aws/crt/vendor of the
# checkout this script is in, which is where scripts/build-crt.sh would have built the same
# libraries. Nothing leaves the clone and nothing needs sudo, CMake or a C compiler besides
# the one Blood brings: clone, run this, and `blood build examples.list.main` links. It is
# run as the file of that clone, not from the standard input of sh.
#
#   5. The archive has to be of the libraries this checkout pins: every library its
#      manifest names is, at that tag and that commit, a line of `scripts/build-crt.sh
#      --pins`, and its patches are the files of aws/crt/patches, byte for byte. Otherwise
#      it is refused, and not with a warning: aws/crt/shim.c of this checkout would be
#      compiled against the headers of other versions and linked with their libraries, and
#      what that gives may compile, link, and be wrong. Check out the tag of the archive, or
#      build. That shim.c itself is not the one of the tag is the usual state of a clone
#      between two releases, and is said in one line.
#
# aws/crt/vendor is replaced whole, by include/, lib/, licenses/ and the MANIFEST.txt of the
# archive. It gets none of the .built-NAME files of scripts/build-crt.sh, which say with
# which compiler and flags this machine built a library: nothing was built. So a later
# scripts/build-crt.sh does not take the archive for its own work: it finds MANIFEST.txt,
# clears the directory and builds all of it. The other way round nothing is cleared: a
# vendor directory that holds a build of this machine is refused, to be removed by hand,
# and so is one that is a symbolic link, whatever it points to.
#
# Windows
#
# Run it in Git Bash, as scripts/build-crt.sh is. Only two things exist there: --prebuilt
# with --vendor, and --provenance. Nothing is installed outside a clone, because a program
# that depends on aws.crt from Git cannot link on Windows wherever the libraries are put:
# Blood 0.0.23 resolves /usr/local/include/blood-aws-crt to the drive (C:/usr/local/...),
# no longer counts it among the system directories a package may name, and stops with
# "include directory C:/usr/local/include/blood-aws-crt resolves outside package root". So
# on Windows a program is built in a clone of this repository, as a package of its
# workspace, against aws/crt/vendor.
#
# Status: 0 installed, removed or verified, 1 refused or failed, 2 called wrongly, 3 no
# archive fits.
set -eu
# What this makes on the way is nobody else's to read. What it installs gets its modes by name.
umask 077

REPOSITORY=${CRT_REPOSITORY:-guizmaii-opensource/blood-aws}
WORKFLOW=.github/workflows/release-crt.yml
# What an archive may be. The one of Linux is 4 MiB, 17 MiB unpacked, in 300 files.
# scripts/package-crt.sh refuses to make one above these.
MAX_ARCHIVE=67108864
MAX_UNPACKED=209715200
MAX_ENTRIES=2000

usage() {
  cat >&2 <<'EOF'
usage: scripts/install-crt.sh
       scripts/install-crt.sh --prebuilt --version vX.Y.Z [--vendor] [--from DIR] [--sha256 HEX]
                              [--attestation auto|require|skip] [--source-digest COMMIT]
       scripts/install-crt.sh --provenance FILE --version vX.Y.Z [--source-digest COMMIT]
       scripts/install-crt.sh --remove
EOF
  exit 2
}

mode=copy
vendor=no
version=''
from=''
pin=''
attestation=auto
source_digest=''
subject=''
while [ "$#" -gt 0 ]; do
  case $1 in
    --remove) mode=remove ;;
    --prebuilt) mode=prebuilt ;;
    --vendor) vendor=yes ;;
    --version | --from | --sha256 | --attestation | --source-digest | --provenance)
      [ "$#" -ge 2 ] || usage
      case $1 in
        --version) version=$2 ;;
        --from) from=$2 ;;
        --sha256) pin=$2 ;;
        --attestation) attestation=$2 ;;
        --source-digest) source_digest=$2 ;;
        --provenance)
          mode=provenance
          subject=$2
          ;;
      esac
      shift
      ;;
    *) usage ;;
  esac
  shift
done
case $mode in
  prebuilt) [ -z "$subject" ] || usage ;;
  provenance) if [ -n "$from$pin" ] || [ "$attestation" != auto ] || [ "$vendor" = yes ]; then usage; fi ;;
  *) if [ -n "$version$from$pin$source_digest" ] || [ "$attestation" != auto ] || [ "$vendor" = yes ]; then usage; fi ;;
esac

case "$(uname -s)" in
  MINGW* | MSYS* | CYGWIN*)
    if [ "$mode" != provenance ] && [ "$vendor" = no ]; then
      echo "install-crt.sh: on Windows only --prebuilt --version vX.Y.Z --vendor exists: it unpacks the archive" \
        "into aws/crt/vendor of this clone, for programs built in the clone." >&2
      echo "    Nothing is installed outside a clone there, because a program that depends on aws.crt from Git" \
        "cannot link on Windows: Blood 0.0.23 refuses a directory outside the package" \
        "(\"include directory C:/usr/local/include/blood-aws-crt resolves outside package root\")." >&2
      exit 1
    fi
    ext=lib
    probe=aws-c-auth.lib
    ;;
  *)
    ext=a
    probe=libaws-c-auth.a
    ;;
esac
# CRT_INSTALL_ROOT is a directory to install under, as DESTDIR is, for a look at what would
# be installed and for the checks of this repository: Blood does not find anything there.
DEST=${CRT_INSTALL_ROOT-}
INCLUDE=$DEST/usr/local/include/blood-aws-crt
LIB=$DEST/usr/local/lib/blood-aws-crt
case $INCLUDE in
  /*) ;;
  *)
    echo "install-crt.sh: CRT_INSTALL_ROOT is '$DEST': write a full path" >&2
    exit 2
    ;;
esac

work=''
notice=''
# --vendor: the directory that is filled, and what is beside it while it is replaced.
VENDOR=''
new=''
old=''
finish() {
  if [ -n "$work" ]; then rm -rf "$work"; fi
  if [ -n "$new" ]; then
    # Interrupted: what was there is back, unless the archive is in already.
    rm -rf "$new"
    if [ -e "$old" ] && [ ! -e "$VENDOR" ]; then mv "$old" "$VENDOR"; else rm -rf "$old"; fi
  fi
}
trap finish EXIT
trap 'exit 130' INT
trap 'exit 143' TERM HUP

if [ "$vendor" = yes ]; then
  from_source="scripts/build-crt.sh"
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

# sha256 FILE...: as sha256sum prints them, a sum, two blanks and the name on each line.
if command -v sha256sum >/dev/null 2>&1; then
  SUM=sha256sum
elif command -v shasum >/dev/null 2>&1; then
  SUM='shasum -a 256'
else
  SUM=''
fi
sha256() {
  [ -n "$SUM" ] || refuse "neither sha256sum nor shasum is installed: nothing can be checked"
  $SUM "$@"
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

# The two commands that write under /usr/local, run through sudo where that is root's. Each
# is the whole of what root runs: a text of this file, given to /bin/sh with an empty
# environment, that takes places as arguments and looks for its tools in the system's
# directories only. They hold no single quote: they are written between two here.

# COMMIT STAGE INCLUDE LIB OWNER: STAGE/include and STAGE/lib become INCLUDE and LIB.
# Each is copied next to its place and replaced whole, so that nothing of an older version
# stays behind. The copy goes into a directory that mktemp has just made, which fails rather
# than take a name that is there: a link put under a name that could be told beforehand
# would send what root copies elsewhere. What is there is moved aside, the copies are moved in, and only then is the
# old install deleted: a run that is interrupted leaves the install that was there, both
# directories of it, and one that is not leaves the new one. What an interrupted run of
# before left beside them goes first.
# shellcheck disable=SC2016
COMMIT='
set -eu
umask 022
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH
stage=$1 include=$2 lib=$3 owner=$4
tag=$$
new_include=
new_lib=
finished=no
include_moved=no
lib_moved=no
back() {
  [ "$finished" = no ] || return 0
  if [ "$include_moved" = yes ]; then rm -rf "$include"; fi
  if [ -e "$include.old.$tag" ]; then mv "$include.old.$tag" "$include"; fi
  if [ "$lib_moved" = yes ]; then rm -rf "$lib"; fi
  if [ -e "$lib.old.$tag" ]; then mv "$lib.old.$tag" "$lib"; fi
  if [ -n "$new_include" ]; then rm -rf "$new_include"; fi
  if [ -n "$new_lib" ]; then rm -rf "$new_lib"; fi
}
trap back EXIT
trap "exit 130" INT
trap "exit 143" TERM HUP
mkdir -p "${include%/*}" "${lib%/*}"
rm -rf "$include".new.* "$include".old.* "$lib".new.* "$lib".old.*
new_include=$(mktemp -d "$include.new.XXXXXXXX")
new_lib=$(mktemp -d "$lib.new.XXXXXXXX")
cp -R "$stage/include/." "$new_include/"
cp -R "$stage/lib/." "$new_lib/"
if [ -n "$(find "$new_include" "$new_lib" ! -type f ! -type d | head -n 1)" ]; then
  echo "install-crt.sh: what was prepared holds something that is neither a file nor a directory" >&2
  exit 1
fi
if [ -n "$owner" ]; then chown -R "$owner" "$new_include" "$new_lib"; fi
chmod -R a-st "$new_include" "$new_lib"
find "$new_include" "$new_lib" -type d -exec chmod u=rwx,go=rx {} +
find "$new_include" "$new_lib" -type f -exec chmod u=rw,go=r {} +
if [ -e "$include" ] || [ -L "$include" ]; then mv "$include" "$include.old.$tag"; fi
include_moved=yes
mv "$new_include" "$include"
if [ -e "$lib" ] || [ -L "$lib" ]; then mv "$lib" "$lib.old.$tag"; fi
lib_moved=yes
mv "$new_lib" "$lib"
finished=yes
rm -rf "$include.old.$tag" "$lib.old.$tag"
'

# REMOVE INCLUDE LIB: both go, with what an interrupted install left beside them.
# shellcheck disable=SC2016
REMOVE='
set -eu
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH
rm -rf "$1" "$2" "$1".new.* "$1".old.* "$2".new.* "$2".old.*
'

# as_owner TEXT ARGUMENT...: runs one of the two, as you where the places are yours to
# replace, and through sudo where they are not. Its last argument is whose the install
# becomes: root's, where root does it. A place is replaced and removed by a rename in the
# directory it is in, so that one has to be yours to write (or, where it is not there yet,
# the nearest one above it that is); and the place itself too, if it is there, for what is
# in it to be deleted.
as_owner() {
  need=no
  owner=''
  if [ "$(id -u)" -eq 0 ]; then
    owner=0:0
  else
    for place in "$INCLUDE" "$LIB"; do
      if [ -e "$place" ] || [ -L "$place" ]; then
        [ -w "$place" ] || need=yes
      fi
      place=$(dirname -- "$place")
      while [ ! -e "$place" ]; do place=$(dirname -- "$place"); done
      [ -w "$place" ] || need=yes
    done
  fi
  if [ "$need" = yes ]; then
    command -v sudo >/dev/null 2>&1 ||
      refuse "$INCLUDE and $LIB are not yours to replace, and there is no sudo: run this as root"
    echo "== sudo, for $INCLUDE and $LIB: one command, /bin/sh with a text of this script"
    sudo /usr/bin/env -i /bin/sh -c "$1" sh "$2" "$3" "${4:-}" 0:0
  else
    /bin/sh -c "$1" sh "$2" "$3" "${4:-}" "$owner"
  fi
}

# whose: sets $whose to whom the two places belong now, as the line that ends an install
# says it, and $open to a warning for each directory they are in that is not root's alone
# to write.
whose() {
  open=
  # shellcheck disable=SC2012
  uids=$(ls -ldn "$INCLUDE" "$LIB" | awk '{ print $3 }' | sort -u | tr '\n' ' ')
  uids=${uids% }
  if [ "$uids" = 0 ]; then
    whose="They are root's."
  elif [ "$uids" = "$(id -u)" ]; then
    whose="They are yours ($(id -un), uid $uids), not root's: both places were yours to write, so sudo was not used and no owner was changed."
  else
    whose="They belong to uid $uids, not to root."
  fi
  for place in "$INCLUDE" "$LIB"; do
    place=$(dirname -- "$place")
    # shellcheck disable=SC2012
    line=$(ls -ldn "$place")
    uid=$(printf '%s\n' "$line" | awk '{ print $3 }')
    why=''
    if [ "$uid" != 0 ]; then why="belongs to uid $uid"; fi
    # As ls writes modes: the sixth character is the group's w, the ninth everybody's.
    case $line in
      ????????w*) why="${why:+$why and }can be written by everybody" ;;
      ?????w*) why="${why:+$why and }can be written by its group (gid $(printf '%s\n' "$line" | awk '{ print $4 }'))" ;;
    esac
    if [ -n "$why" ]; then
      open="${open:+$open
}install-crt.sh: WARNING: $place $why: whoever can write there can replace ${INCLUDE##*/} in it, and with it what every build on this machine compiles and links, whoever owns the files."
    fi
  done
}

if [ "$mode" = remove ]; then
  as_owner "$REMOVE" "$INCLUDE" "$LIB"
  echo "removed $INCLUDE and $LIB"
  exit 0
fi

# check_version: $version is the tag of a release, v0.7.0 or v0.7.0-rc.1, and
# $source_digest, when given, a commit.
check_version() {
  case $version in
    '') echo "install-crt.sh: --version is needed: the tag your project depends on, as in --version v0.7.0" >&2; exit 2 ;;
    *[!A-Za-z0-9.+-]*) echo "install-crt.sh: '$version' holds more than letters, digits, '.', '+' and '-'" >&2; exit 2 ;;
  esac
  if ! printf '%s\n' "$version" |
    grep -E -q -x 'v[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z-]+(\.[0-9A-Za-z-]+)*)?(\+[0-9A-Za-z-]+(\.[0-9A-Za-z-]+)*)?'; then
    echo "install-crt.sh: '$version' is not a version: write it as the tag is, v0.7.0 or v0.7.0-rc.1" >&2
    exit 2
  fi
  if [ -n "$source_digest" ]; then
    source_digest=$(printf '%s' "$source_digest" | tr 'A-F' 'a-f')
    case $source_digest in
      *[!0-9a-f]*) echo "install-crt.sh: --source-digest takes the 40 hexadecimal digits of a commit" >&2; exit 2 ;;
    esac
    [ "${#source_digest}" -eq 40 ] || { echo "install-crt.sh: --source-digest takes the 40 hexadecimal digits of a commit" >&2; exit 2; }
  fi
}

# gh_verify FILE: the one place that says what is asked of GitHub about an archive. The
# signature has to be of the release workflow of that repository, run on GitHub's own
# runners for the tag itself: a workflow of a branch or of a fork signs as another.
gh_verify() {
  set -- "$1" --repo "$REPOSITORY" --signer-workflow "$REPOSITORY/$WORKFLOW" \
    --source-ref "refs/tags/$version" --deny-self-hosted-runners
  if [ -n "$source_digest" ]; then set -- "$@" --source-digest "$source_digest"; fi
  gh attestation verify "$@"
}

# check_provenance FILE NAME: sets $provenance, and $notice when nothing was checked.
check_provenance() {
  why=''
  how=''
  if [ "$attestation" = skip ]; then
    why="--attestation skip was given"
    how="leave --attestation skip out, with GitHub's CLI installed and logged in"
  elif ! command -v gh >/dev/null 2>&1; then
    why="GitHub's CLI, gh, is not installed"
    how="install gh (https://cli.github.com), run gh auth login, and run this again; --attestation require stops instead of installing unchecked"
  elif [ "$attestation" = auto ] && ! gh auth status >"$work/auth.log" 2>&1; then
    why="gh is installed, but \`gh auth status\` fails: it is not logged in, or its token is no longer taken"
    how="run gh auth login, and run this again; --attestation require stops instead of installing unchecked"
    echo "install-crt.sh: \`gh auth status\` fails, and says:" >&2
    sed 's/^/    /' "$work/auth.log" >&2
  fi
  if [ -n "$why" ]; then
    [ "$attestation" != require ] || refuse "the build provenance of $2 cannot be checked: $why."
    provenance="not checked"
    notice="BUILD PROVENANCE: NOT CHECKED ($why). The SHA-256 says which file this is, not who built it. To check it: $how."
    echo "== build provenance: NOT CHECKED: $why." >&2
    return 0
  fi
  if ! gh_verify "$1" >"$work/attestation.log" 2>&1; then
    cat "$work/attestation.log" >&2
    if ! gh auth status >/dev/null 2>&1; then
      echo "install-crt.sh: \`gh auth status\` fails too: gh may not be logged in (gh auth login)." >&2
    fi
    refuse "GitHub has no proof that $2 was built by $WORKFLOW of $REPOSITORY from the tag $version${source_digest:+ at commit $source_digest}." \
      "    (--attestation skip installs an archive on its SHA-256 alone.)"
  fi
  provenance="built by $WORKFLOW of $REPOSITORY from the tag $version${source_digest:+ at commit $source_digest} (gh attestation verify)"
  echo "== build provenance: $provenance"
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
    # GitHub keeps the assets too, and the address is taken as it is written. The time it
    # may take goes with the size it may have: a minute, and a second for every 32 KiB.
    code=$(curl -q --silent --show-error --globoff --location --max-redirs 5 \
      --proto =https --proto-redir =https --retry 3 --connect-timeout 30 \
      --max-time "$((60 + $2 / 32768))" \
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
  case $attestation in
    auto | require | skip) ;;
    *) usage ;;
  esac
  if [ -n "$source_digest" ]; then
    # Asked for by name: installing without the answer would not be what was asked.
    if [ "$attestation" = skip ]; then
      echo "install-crt.sh: --source-digest and --attestation skip contradict each other" >&2
      exit 2
    fi
    attestation=require
  fi
  if [ -n "$pin" ]; then
    pin=$(printf '%s' "$pin" | tr 'A-F' 'a-f')
    case $pin in
      *[!0-9a-f]*) echo "install-crt.sh: --sha256 takes 64 hexadecimal digits" >&2; exit 2 ;;
    esac
    [ "${#pin}" -eq 64 ] || { echo "install-crt.sh: --sha256 takes 64 hexadecimal digits" >&2; exit 2; }
  fi
  if [ -n "$from" ]; then
    # By its full name from here on: a directory may be called -r.
    from=$(CDPATH='' cd -- "$from" 2>/dev/null && pwd -P) || {
      echo "install-crt.sh: --from: no such directory" >&2
      exit 2
    }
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
  work=$(mktemp -d "${TMPDIR:-/tmp}/crt-install.XXXXXX")
  mkdir "$work/got" "$work/unpacked"

  echo "== $archive, from $where"
  if [ -n "$pin" ]; then
    want=$pin
    anchor="the SHA-256 given with --sha256"
  else
    get SHA256SUMS 65536 ||
      unfit "$where has no SHA256SUMS: it carries no archives of the CRT."
    want=$(awk -v name="$archive" '$2 == name || $2 == "*" name { print $1 }' "$work/got/SHA256SUMS")
    [ -n "$want" ] || unfit "SHA256SUMS of $where names no $archive: there is no archive for this system in it."
    case $want in
      *[!0-9a-f]*) refuse "SHA256SUMS of $where does not give $archive one SHA-256" ;;
    esac
    [ "${#want}" -eq 64 ] || refuse "SHA256SUMS of $where does not give $archive one SHA-256"
    anchor="SHA256SUMS of $where"
  fi
  get "$archive" "$MAX_ARCHIVE" || unfit "$where has no $archive."
  got=$(sha256 "$work/got/$archive" | cut -d' ' -f1)
  if [ "$got" != "$want" ]; then
    refuse "$archive is not the file that was expected." \
      "    its SHA-256:  $got" \
      "    expected:     $want  ($anchor)"
  fi
  echo "== SHA-256 $got, as in $anchor"

  check_provenance "$work/got/$archive" "$archive"

  # How much it unpacks to, before anything is unpacked: the stream is cut one byte past
  # the bound, so an archive made to fill the disk costs no more than that. Every tar below
  # reads its standard input: GNU tar takes a name with a colon in it for another machine.
  unpacked=$(gzip -dc <"$work/got/$archive" 2>/dev/null | head -c "$((MAX_UNPACKED + 1))" | wc -c | tr -d ' ')
  [ "$unpacked" -le "$MAX_UNPACKED" ] ||
    refuse "$archive unpacks to more than $MAX_UNPACKED bytes: not what a release holds"
  gzip -dc <"$work/got/$archive" 2>/dev/null | tar -tf - >"$work/names" 2>/dev/null ||
    refuse "$archive is not a gzipped tar archive"
  [ -s "$work/names" ] || refuse "$archive is not a gzipped tar archive"
  gzip -dc <"$work/got/$archive" 2>/dev/null | tar -tvf - >"$work/listing" 2>/dev/null ||
    refuse "$archive is not a gzipped tar archive"
  entries=$(wc -l <"$work/listing" | tr -d ' ')
  [ "$entries" -le "$MAX_ENTRIES" ] ||
    refuse "$archive holds $entries entries, more than $MAX_ENTRIES: not what a release holds"
  # Plain files under the archive's own directory, and nothing else: no link of either
  # kind, no device, no pipe, no directory with modes of its own, no name that leads out.
  if [ "$(cut -c1 "$work/listing" | sort -u)" != "-" ]; then
    refuse "$archive holds something that is not a plain file"
  fi
  # The sizes the entries claim, which GNU tar prints third and bsdtar fifth.
  if tar --version 2>/dev/null | grep -q 'GNU tar'; then size_field=3; else size_field=5; fi
  claimed=$(awk -v f="$size_field" '
    $f !~ /^[0-9]+$/ { bad = 1 }
    { sum += $f }
    END { if (bad) print "unread"; else printf "%.0f\n", sum }' "$work/listing")
  [ "$claimed" != unread ] || refuse "the sizes in the listing of $archive cannot be read"
  [ "$claimed" -le "$MAX_UNPACKED" ] ||
    refuse "$archive says it unpacks to $claimed bytes, more than $MAX_UNPACKED: not what a release holds"
  if awk -v prefix="$base/" 'index($0, prefix) != 1 { found = 1 } END { exit !found }' "$work/names" ||
    grep -E -q '(^|/)\.\.(/|$)' "$work/names"; then
    refuse "$archive holds files outside $base/"
  fi
  if grep -v -E -q '^[A-Za-z0-9._+/-]+$' "$work/names" || grep -E -q '(^|/)\.?(/|$)' "$work/names"; then
    refuse "$archive holds a name with more than letters, digits, '.', '_', '+', '-' and '/' in it"
  fi
  [ -z "$(sort "$work/names" | uniq -d | head -n 1)" ] || refuse "$archive holds a name twice"
  gzip -dc <"$work/got/$archive" | tar -xf - -C "$work/unpacked" --no-same-owner --no-same-permissions ||
    refuse "$archive does not unpack"
  PREFIX=$work/unpacked/$base
  if [ -n "$(find "$work/unpacked" ! -type f ! -type d | head -n 1)" ]; then
    refuse "$archive unpacked to something that is not a plain file"
  fi
  manifest=$PREFIX/MANIFEST.txt
  [ -f "$manifest" ] || refuse "$archive has no MANIFEST.txt"
  field() { sed -n "s/^$1: //p" "$manifest" | head -n 1; }
  [ "$(field blood-aws-crt-manifest)" = 1 ] || refuse "$archive has a manifest this script does not read"
  [ "$(field version)" = "$version" ] || refuse "$archive says it is of $(field version), not of $version"
  [ "$(field platform)" = "$platform" ] || refuse "$archive says it is for $(field platform), not for $platform"

  # Every file that was unpacked is one the manifest lists, with that SHA-256, and the
  # manifest lists no other: headers, the libraries of this system, licences.
  (cd "$PREFIX" && find . -type f | sed 's|^\./||' | grep -v -x 'MANIFEST\.txt' | LC_ALL=C sort) >"$work/found" || :
  kinds='^(include|licenses)/[A-Za-z0-9._+/-]+$|^lib/[A-Za-z0-9._+-]+\.'$ext'$'
  if grep -v -E -q "$kinds" "$work/found"; then
    refuse "$archive holds a file that is no header, no library (lib/*.$ext) and no licence:" \
      "    $(grep -v -E "$kinds" "$work/found" | head -n 1)"
  fi
  [ -s "$work/found" ] || refuse "$archive holds nothing but a manifest"
  sed -n 's/^file: //p' "$manifest" >"$work/listed.raw"
  if grep -v -E -q '^[0-9a-f]{64}  [A-Za-z0-9._+/-]+$' "$work/listed.raw"; then
    refuse "the manifest of $archive has a line for a file that this script does not read"
  fi
  awk '{ print $2, $1 }' "$work/listed.raw" | LC_ALL=C sort >"$work/listed"
  [ -n "$SUM" ] || refuse "neither sha256sum nor shasum is installed: nothing can be checked"
  # The names hold no blank and no quote, so xargs hands them on as they are.
  # shellcheck disable=SC2086
  (cd "$PREFIX" && xargs $SUM <"$work/found") >"$work/summed.raw" ||
    refuse "the files of $archive could not be summed"
  awk '{ name = $2; sub(/^\*/, "", name); print name, $1 }' "$work/summed.raw" | LC_ALL=C sort >"$work/summed"
  if ! cmp -s "$work/listed" "$work/summed"; then
    refuse "$archive does not hold what its manifest lists. Where they differ (name, SHA-256;" \
      "    '<' is the manifest, '>' is what the archive holds):" \
      "$(diff "$work/listed" "$work/summed" | grep '^[<>]' | head -n 4 | sed 's/^/    /')"
  fi
  [ -f "$PREFIX/lib/$probe" ] ||
    refuse "$archive holds no lib/$probe: it is not an archive of the CRT's libraries for this system"
  echo "== $(wc -l <"$work/found" | tr -d ' ') files, each as the manifest lists it"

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
  summary="$archive (SHA-256 $got; build provenance: $provenance)"
}

if [ "$mode" = provenance ]; then
  check_version
  case $subject in
    /* | [A-Za-z]:*) ;;
    *) subject=./$subject ;;
  esac
  [ -f "$subject" ] || { echo "install-crt.sh: --provenance: no such file" >&2; exit 2; }
  command -v gh >/dev/null 2>&1 || refuse "GitHub's CLI, gh, is not installed: it checks the build provenance"
  work=$(mktemp -d "${TMPDIR:-/tmp}/crt-install.XXXXXX")
  attestation=require
  check_provenance "$subject" "${subject##*/}"
  exit 0
fi

# checkout HINT: the checkout this script is in, in $ROOT. Read from the standard input of
# sh, it is in none.
checkout() {
  case $0 in
    */install-crt.sh | install-crt.sh) ;;
    *)
      echo "install-crt.sh: started as '$0', this script cannot tell which checkout it is of:" \
        "run it as scripts/install-crt.sh$1" >&2
      exit 2
      ;;
  esac
  ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd -P)
}

# vendor_pins: check 5 of the header. The archive that was unpacked is of the libraries this
# checkout pins, with its patches.
vendor_pins() {
  sed -n 's/^library: //p' "$manifest" >"$work/theirs"
  [ -s "$work/theirs" ] || refuse "$archive does not say which libraries it holds"
  pins=$("$ROOT/scripts/build-crt.sh" --pins) || refuse "scripts/build-crt.sh --pins of this checkout fails"
  # As the manifest writes a library: name, tag, commit, repository.
  printf '%s\n' "$pins" | awk -F'|' '{ print $1, $3, $4, $2 }' >"$work/pins"
  awk '
    NR == FNR { pin[$1] = $0; next }
    pin[$1] != $0 {
      print "    the archive:   " $0
      print "    this checkout: " (($1 in pin) ? pin[$1] : "no library " $1)
    }' "$work/pins" "$work/theirs" >"$work/other"
  if [ -s "$work/other" ]; then
    refuse "$archive is not of the libraries this checkout pins (name, tag, commit, repository):" \
      "$(head -n 8 "$work/other")" \
      "    aws/crt/shim.c of this checkout would be compiled against the headers of other versions." \
      "    Check out $version, or build what this checkout pins: scripts/build-crt.sh"
  fi
  # The names are those of this checkout's table from here on: the lines were the same.
  sed -n 's/^patch: //p' "$manifest" | LC_ALL=C sort >"$work/patches.theirs"
  for name in $(cut -d' ' -f1 "$work/theirs"); do
    for patch in "$ROOT/aws/crt/patches/$name"/*.patch; do
      [ -f "$patch" ] || continue
      printf '%s  %s\n' "$(sha256 "$patch" | cut -d' ' -f1)" "aws/crt/patches/$name/${patch##*/}"
    done
  done | LC_ALL=C sort >"$work/patches.mine"
  if ! cmp -s "$work/patches.theirs" "$work/patches.mine"; then
    refuse "$archive was built with other patches than this checkout holds in aws/crt/patches" \
      "    (SHA-256, file; '<' is the archive, '>' is this checkout):" \
      "$(diff "$work/patches.theirs" "$work/patches.mine" | grep '^[<>]' | head -n 8 | sed 's/^/    /')" \
      "    Check out $version, or build what this checkout holds: scripts/build-crt.sh"
  fi
  echo "== of the libraries this checkout pins ($(wc -l <"$work/theirs" | tr -d ' ')), with its patches ($(wc -l <"$work/patches.mine" | tr -d ' '))"
  if [ "$(field shim | cut -d' ' -f1)" != "$(sha256 "$ROOT/aws/crt/shim.c" | cut -d' ' -f1)" ]; then
    echo "== aws/crt/shim.c of this checkout is not the one of $version, as between two releases: it is compiled against these headers"
  fi
}

if [ "$vendor" = yes ]; then
  checkout ": --vendor fills aws/crt/vendor of a clone"
  VENDOR=$ROOT/aws/crt/vendor
  if [ ! -f "$ROOT/scripts/build-crt.sh" ] || [ ! -f "$ROOT/aws/crt/shim.c" ]; then
    echo "install-crt.sh: $ROOT is not a checkout of the repository: --vendor fills aws/crt/vendor of a clone" >&2
    exit 2
  fi
  if [ -L "$VENDOR" ]; then
    refuse "$VENDOR is a symbolic link: this script cannot tell what is behind it, and would replace the link, not fill what it points to." \
      "    Unpack into a directory: remove the link first (rm aws/crt/vendor), or build into what it points to with scripts/build-crt.sh"
  fi
  if [ -n "$(find "$VENDOR" -maxdepth 1 -name '.built-*' 2>/dev/null | head -n 1)" ]; then
    refuse "$VENDOR holds a build of this machine (scripts/build-crt.sh)." \
      "    To take the archive in its place, remove it first: rm -rf aws/crt/vendor"
  fi
  check_version
  prebuilt
  vendor_pins
  # Beside its place, then in: the directory is replaced whole, and holds what the archive
  # holds and nothing else. Yours to read and write, as a build would be.
  new=$VENDOR.new.$$
  old=$VENDOR.old.$$
  rm -rf "$VENDOR".new.* "$VENDOR".old.*
  cp -R "$PREFIX" "$new"
  find "$new" -type d -exec chmod u=rwx,go=rx {} +
  find "$new" -type f -exec chmod u=rw,go=r {} +
  if [ -e "$VENDOR" ] || [ -L "$VENDOR" ]; then mv "$VENDOR" "$old"; fi
  mv "$new" "$VENDOR"
  rm -rf "$old"
  new=''
  echo "unpacked into $VENDOR: programs built in this clone link against it"
  echo "== unpacked $summary"
  if [ -n "$notice" ]; then printf '%s\n' "$notice" >&2; fi
  exit 0
fi

if [ "$mode" = prebuilt ]; then
  check_version
  prebuilt
else
  if [ -n "${CRT_PREFIX:-}" ]; then
    # By its full name from here on: a directory may be called -r.
    PREFIX=$(CDPATH='' cd -- "$CRT_PREFIX" 2>/dev/null && pwd -P) || {
      echo "install-crt.sh: no built CRT at $CRT_PREFIX (CRT_PREFIX): no such directory" >&2
      exit 1
    }
  else
    checkout ", or name the build with CRT_PREFIX"
    PREFIX=$ROOT/aws/crt/vendor
  fi
  summary=''
  if [ ! -f "$PREFIX/lib/$probe" ] || [ ! -d "$PREFIX/include/aws" ]; then
    echo "install-crt.sh: no built CRT at $PREFIX: run scripts/build-crt.sh first" >&2
    exit 1
  fi
  work=$(mktemp -d "${TMPDIR:-/tmp}/crt-install.XXXXXX")
fi

# What will be installed, whole, before any of it is: the headers, the libraries, and what
# they are and whose (the licences, and for an archive of a release its manifest).
mkdir "$work/stage" "$work/stage/include" "$work/stage/lib"
cp -R "$PREFIX/include/." "$work/stage/include/"
cp "$PREFIX"/lib/*."$ext" "$work/stage/lib/"
if [ -d "$PREFIX/licenses" ]; then cp -R "$PREFIX/licenses" "$work/stage/lib/licenses"; fi
if [ -f "$PREFIX/MANIFEST.txt" ]; then cp "$PREFIX/MANIFEST.txt" "$work/stage/lib/MANIFEST.txt"; fi
if [ -n "$(find "$work/stage" ! -type f ! -type d | head -n 1)" ]; then
  refuse "$PREFIX holds something that is neither a file nor a directory:" \
    "    $(find "$work/stage" ! -type f ! -type d | head -n 1 | sed "s|^$work/stage/||")"
fi

as_owner "$COMMIT" "$work/stage" "$INCLUDE" "$LIB" ||
  refuse "the copy into $INCLUDE and $LIB failed"
whose
echo "installed the headers into $INCLUDE and the archives into $LIB. $whose"
if [ -n "$summary" ]; then echo "== installed $summary"; fi
if [ -n "$open" ]; then printf '%s\n' "$open" >&2; fi
if [ -n "$notice" ]; then printf '%s\n' "$notice" >&2; fi
