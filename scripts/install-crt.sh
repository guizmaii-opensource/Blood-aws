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
# What is installed belongs to root and is 0755 and 0644, whatever the umask, the modes of
# what is copied or those an archive gives: nobody but root can change what every build on
# the machine links. (On Windows: see below.)
#
# How root comes into it. Without sudo in front, everything is prepared as you, in a
# temporary directory only you can read (mktemp -d, mode 0700), and one command is then run
# through sudo: /bin/sh with a text that is written in this file, that takes the prepared
# directory and the two places as arguments, and that copies, sets owner and modes, and
# moves into place. This script is never run again as root, and that command depends on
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
# Windows
#
# Run it in Git Bash, as scripts/build-crt.sh is, and without sudo. Blood lets a package
# name no directory of Windows, so aws/crt/package.blood names the same two as elsewhere,
# and Windows reads a path that starts with a slash on the drive of the directory the
# compiler was started in. They are therefore made on one drive, the one of the directory
# this script is run in: C:/usr/local/include/blood-aws-crt and C:/usr/local/lib/blood-aws-crt
# when that is C:. A project on another drive does not find them:
# CRT_INSTALL_ROOT=D: scripts/install-crt.sh ... installs there. (Elsewhere, and on Windows
# when it is not a bare drive, CRT_INSTALL_ROOT is a directory to install under, as DESTDIR
# is, for a look at what would be installed: Blood does not find anything there.)
#
# The root of a drive is not /usr/local: as Windows sets a drive up, every user of the
# machine may make a directory there and change what others made. So on a drive this script:
#
#   - takes only a local volume that keeps access rules, NTFS or ReFS: not FAT or exFAT, a
#     network or a removable drive;
#   - refuses when X:\usr, X:\usr\local, its include or lib, or one of the two directories
#     of the CRT is there already and belongs to someone who is not you, Administrators or
#     SYSTEM, or when one of the first four lets anyone else write; and refuses when it
#     cannot read who owns one;
#   - gives each of those it makes, X:\usr included, and the two of the CRT each time, these
#     access rules and no inherited one: Administrators, SYSTEM and you everything, Users
#     read.
#
# It asks Windows PowerShell (powershell.exe) for owners and rules, and icacls sets them,
# started from PowerShell: nothing of that goes through the conversion Git Bash applies to
# arguments that look like paths (MSYS_NO_PATHCONV and MSYS2_ARG_CONV_EXCL are set for the
# one call of powershell.exe, which is given Windows paths).
#
# What remains. A directory planted before the install is refused here. But the build
# itself checks nothing: on a machine with other users, a project built on a drive where
# this script was never run links whatever X:\usr\local\lib\blood-aws-crt someone put there.
# Run this once on every drive you build on, or do not build on a drive others can write.
# And an administrator can always change what is installed, as root can elsewhere.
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
       scripts/install-crt.sh --prebuilt --version vX.Y.Z [--from DIR] [--sha256 HEX]
                              [--attestation auto|require|skip] [--source-digest COMMIT]
       scripts/install-crt.sh --provenance FILE --version vX.Y.Z [--source-digest COMMIT]
       scripts/install-crt.sh --remove
EOF
  exit 2
}

mode=copy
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
  provenance) if [ -n "$from$pin" ] || [ "$attestation" != auto ]; then usage; fi ;;
  *) if [ -n "$version$from$pin$source_digest" ] || [ "$attestation" != auto ]; then usage; fi ;;
esac

case "$(uname -s)" in
  MINGW* | MSYS* | CYGWIN*)
    WINDOWS=yes
    drive=$(pwd -W 2>/dev/null | cut -c1-2)
    case $drive in
      [A-Za-z]:) ;;
      *)
        if [ -z "${CRT_INSTALL_ROOT+set}" ] && [ "$mode" != provenance ]; then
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
case $INCLUDE in
  /* | [A-Za-z]:/*) ;;
  *)
    echo "install-crt.sh: CRT_INSTALL_ROOT is '$DEST': write a full path" >&2
    exit 2
    ;;
esac
# A bare drive of Windows is the place Blood reads there, and gets the care of the header.
case "$WINDOWS $DEST" in
  "yes "[A-Za-z]:) GUARDED=yes ;;
  *) GUARDED=no ;;
esac

work=''
notice=''
finish() {
  if [ -n "$work" ]; then rm -rf "$work"; fi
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
# stays behind. What is there is moved aside, the copies are moved in, and only then is the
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
finished=no
include_moved=no
lib_moved=no
back() {
  [ "$finished" = no ] || return 0
  if [ "$include_moved" = yes ]; then rm -rf "$include"; fi
  if [ -e "$include.old.$tag" ]; then mv "$include.old.$tag" "$include"; fi
  if [ "$lib_moved" = yes ]; then rm -rf "$lib"; fi
  if [ -e "$lib.old.$tag" ]; then mv "$lib.old.$tag" "$lib"; fi
  rm -rf "$include.new.$tag" "$lib.new.$tag"
}
trap back EXIT
trap "exit 130" INT
trap "exit 143" TERM HUP
mkdir -p "${include%/*}" "${lib%/*}"
rm -rf "$include".new.* "$include".old.* "$lib".new.* "$lib".old.*
cp -R "$stage/include" "$include.new.$tag"
cp -R "$stage/lib" "$lib.new.$tag"
if [ -n "$(find "$include.new.$tag" "$lib.new.$tag" ! -type f ! -type d | head -n 1)" ]; then
  echo "install-crt.sh: what was prepared holds something that is neither a file nor a directory" >&2
  exit 1
fi
if [ -n "$owner" ]; then chown -R "$owner" "$include.new.$tag" "$lib.new.$tag"; fi
chmod -R a-st "$include.new.$tag" "$lib.new.$tag"
find "$include.new.$tag" "$lib.new.$tag" -type d -exec chmod u=rwx,go=rx {} +
find "$include.new.$tag" "$lib.new.$tag" -type f -exec chmod u=rw,go=r {} +
if [ -e "$include" ] || [ -L "$include" ]; then mv "$include" "$include.old.$tag"; fi
include_moved=yes
mv "$include.new.$tag" "$include"
if [ -e "$lib" ] || [ -L "$lib" ]; then mv "$lib" "$lib.old.$tag"; fi
lib_moved=yes
mv "$lib.new.$tag" "$lib"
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
# write, and through sudo where they are not. Its last argument is whose the install
# becomes: root's, where root does it.
as_owner() {
  need=no
  owner=''
  if [ "$WINDOWS" = no ] && [ "$(id -u)" -eq 0 ]; then owner=0:0; fi
  if [ "$WINDOWS" = no ] && [ "$(id -u)" -ne 0 ]; then
    for place in "$INCLUDE" "$LIB"; do
      while [ ! -e "$place" ]; do place=$(dirname -- "$place"); done
      [ -w "$place" ] || need=yes
    done
  fi
  if [ "$need" = yes ]; then
    command -v sudo >/dev/null 2>&1 ||
      refuse "$INCLUDE and $LIB are not yours to write, and there is no sudo: run this as root"
    echo "== sudo, for $INCLUDE and $LIB: one command, /bin/sh with a text of this script"
    sudo /usr/bin/env -i /bin/sh -c "$1" sh "$2" "$3" "${4:-}" 0:0
  else
    /bin/sh -c "$1" sh "$2" "$3" "${4:-}" "$owner"
  fi
}

# Windows. guard ACTION PATH asks PowerShell: the text below, written into the temporary
# directory. Its status says what it found, and what it prints says who or what.
guard_ready=no
guard() {
  if [ "$guard_ready" = no ]; then
    command -v powershell.exe >/dev/null 2>&1 ||
      refuse "powershell.exe is not found: it reads who owns the directories on $DEST, and nothing is installed there unread"
    command -v cygpath >/dev/null 2>&1 || refuse "cygpath is not found: run this in Git Bash"
    cat >"$work/guard.ps1" <<'POWERSHELL'
param([string]$Action, [string]$Path)
$ErrorActionPreference = 'Stop'
try {
    $me = [System.Security.Principal.WindowsIdentity]::GetCurrent().User.Value
    # Administrators, SYSTEM, and whoever runs this.
    $trusted = @('S-1-5-32-544', 'S-1-5-18', $me)
    $sidType = [System.Security.Principal.SecurityIdentifier]
    # Every right that changes a directory or what is in it: add file, add directory, write
    # extended attributes, delete child, write attributes, delete, change rules, take
    # ownership, and the generic "all" and "write" that inherited rules are written with.
    $write = 0x2 -bor 0x4 -bor 0x10 -bor 0x40 -bor 0x100 -bor 0x10000 -bor 0x40000 -bor 0x80000 -bor 0x10000000 -bor 0x40000000

    function Get-OwnerSid([string]$Target) {
        return (Get-Acl -LiteralPath $Target).GetOwner($sidType).Value
    }
    # Who else may write, or nothing. CREATOR OWNER (S-1-3-0) is whoever makes something
    # inside, and only those named otherwise can.
    function Get-OtherWriter([string]$Target) {
        $acl = Get-Acl -LiteralPath $Target
        foreach ($rule in $acl.GetAccessRules($true, $true, $sidType)) {
            if ($rule.AccessControlType -ne [System.Security.AccessControl.AccessControlType]::Allow) { continue }
            $who = $rule.IdentityReference.Value
            if (($trusted -contains $who) -or ($who -eq 'S-1-3-0')) { continue }
            $rights = [int]$rule.FileSystemRights
            if (($rights -band $write) -ne 0) { return ($who + ' (rights ' + $rights + ')') }
        }
        return ''
    }
    function Set-Rules([string]$Target) {
        $grants = @('*S-1-5-32-544:(OI)(CI)F', '*S-1-5-18:(OI)(CI)F', ('*' + $me + ':(OI)(CI)F'), '*S-1-5-32-545:(OI)(CI)RX')
        $said = & icacls.exe $Target /inheritance:r /grant:r $grants
        if ($LASTEXITCODE -ne 0) { throw ('icacls could not set the rules of ' + $Target + ': ' + ($said -join ' ')) }
    }
    function Assert-Ours([string]$Target) {
        $owner = Get-OwnerSid $Target
        if ($trusted -notcontains $owner) { Write-Output $owner; exit 3 }
    }
    function Assert-Closed([string]$Target) {
        $other = Get-OtherWriter $Target
        if ($other) { Write-Output $other; exit 4 }
    }

    switch ($Action) {
        'volume' {
            $drive = New-Object System.IO.DriveInfo($Path.Substring(0, 1))
            Write-Output ([string]$drive.DriveType + ' ' + [string]$drive.DriveFormat)
            if ($drive.DriveType -ne [System.IO.DriveType]::Fixed) { exit 6 }
            if (@('NTFS', 'ReFS') -notcontains $drive.DriveFormat) { exit 6 }
        }
        'parent' {
            if (Test-Path -LiteralPath $Path) {
                Assert-Ours $Path
                Assert-Closed $Path
            } else {
                [System.IO.Directory]::CreateDirectory($Path) | Out-Null
                Set-Rules $Path
                # Made by someone else in the same instant, or filled before it was closed.
                Assert-Ours $Path
                Assert-Closed $Path
                if (@(Get-ChildItem -LiteralPath $Path -Force).Count -ne 0) { exit 7 }
                Write-Output 'made'
            }
        }
        'leaf' {
            if (Test-Path -LiteralPath $Path) { Assert-Ours $Path }
        }
        'close' {
            Assert-Ours $Path
            $said = & icacls.exe $Path /reset /T /C /Q
            if ($LASTEXITCODE -ne 0) { throw ('icacls could not reset the rules under ' + $Path + ': ' + ($said -join ' ')) }
            Set-Rules $Path
            Assert-Closed $Path
        }
        default { throw ('unknown action ' + $Action) }
    }
    exit 0
} catch {
    Write-Output $_.Exception.Message
    exit 9
}
POWERSHELL
    guard_script=$(cygpath -w "$work/guard.ps1")
    guard_ready=yes
  fi
  # The one call that leaves Git Bash. Its arguments are Windows paths and plain words, and
  # Git Bash is told to convert none of them.
  set +e
  MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*' powershell.exe -NoProfile -NonInteractive \
    -ExecutionPolicy Bypass -File "$guard_script" "$1" "$2" </dev/null >"$work/guard.out" 2>&1
  code=$?
  set -e
  said=$(tr -d '\r' <"$work/guard.out" | tr '\n' ' ' | sed 's/ *$//')
  case $code in
    0) ;;
    3) refuse "$2 is there already and belongs to $said: not to you, to Administrators or to SYSTEM." \
      "    Whoever made it decides what a build on this drive links. If it is not yours, have an" \
      "    administrator look at it and remove it, and run this again." ;;
    4) refuse "$2 lets someone else write: $said." \
      "    Whoever can write there decides what a build on this drive links. To keep the directory," \
      "    close it, in PowerShell or cmd (in Git Bash, with MSYS2_ARG_CONV_EXCL='*' in front):" \
      "      icacls \"$2\" /inheritance:r /grant:r \"*S-1-5-32-544:(OI)(CI)F\" \"*S-1-5-18:(OI)(CI)F\" \"%USERNAME%:(OI)(CI)F\" \"*S-1-5-32-545:(OI)(CI)RX\"" \
      "    and remove any other rule that lets someone write (icacls \"$2\" shows them)." ;;
    6) refuse "the drive $2 is '$said': only a local NTFS or ReFS volume keeps the rules that say who may" \
      "    change what is installed. On FAT or exFAT, a network or a removable drive, anyone can." ;;
    7) refuse "$2 was made just now and something is in it already: someone else is writing there." ;;
    *) refuse "cannot tell who owns $2 or who may write there (status $code): $said" \
      "    Nothing is installed where that cannot be read." ;;
  esac
}

# guard_places: the drive, then the four directories above the two of the CRT, outermost
# first, then those two, as Windows names them.
guard_places() {
  wdest=$(printf '%s' "$DEST" | tr '[:lower:]' '[:upper:]')
  guard volume "$wdest"
  for place in "\\usr" "\\usr\\local" "\\usr\\local\\include" "\\usr\\local\\lib"; do
    guard parent "$wdest$place"
  done
  guard leaf "$wdest\\usr\\local\\include\\blood-aws-crt"
  guard leaf "$wdest\\usr\\local\\lib\\blood-aws-crt"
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

if [ "$mode" = prebuilt ]; then
  check_version
  prebuilt
else
  if [ -n "${CRT_PREFIX:-}" ]; then
    PREFIX=$CRT_PREFIX
  else
    # The build of the checkout this script is in. Read from the standard input of sh, it
    # is in none.
    case $0 in
      */install-crt.sh | install-crt.sh) ;;
      *)
        echo "install-crt.sh: started as '$0', this script cannot tell which checkout it is of:" \
          "run it as scripts/install-crt.sh, or name the build with CRT_PREFIX" >&2
        exit 2
        ;;
    esac
    PREFIX=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd -P)/aws/crt/vendor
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

if [ "$GUARDED" = yes ]; then
  guard_places
fi
as_owner "$COMMIT" "$work/stage" "$INCLUDE" "$LIB" ||
  refuse "the copy into $INCLUDE and $LIB failed"
if [ "$GUARDED" = yes ]; then
  # Nothing inherited, and nobody else writes. Should that not hold, nothing stays.
  if ! (
    guard close "$wdest\\usr\\local\\include\\blood-aws-crt"
    guard close "$wdest\\usr\\local\\lib\\blood-aws-crt"
  ); then
    as_owner "$REMOVE" "$INCLUDE" "$LIB" || :
    echo "install-crt.sh: the access rules of what was installed could not be set, so it was removed again." >&2
    exit 1
  fi
  echo "== $DEST/usr and what is under it: Administrators, SYSTEM and you may write, Users read"
elif [ "$WINDOWS" = yes ]; then
  echo "== $DEST is not a drive: Blood reads nothing there, and its access rules are as they were"
fi
echo "installed the headers into $INCLUDE and the archives into $LIB"
if [ -n "$summary" ]; then echo "== installed $summary"; fi
if [ -n "$notice" ]; then printf '%s\n' "$notice" >&2; fi
