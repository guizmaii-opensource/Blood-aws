#!/bin/sh
# Checks the archive of the CRT that scripts/package-crt.sh made for this machine, and the
# installer that takes it: `scripts/install-crt.sh --prebuilt`.
#
#   scripts/package-crt.sh v0.7.0 OUT
#   scripts/check-prebuilt.sh OUT v0.7.0                          # then this checkout
#   scripts/check-prebuilt.sh OUT v0.7.0 github:OWNER/NAME COMMIT # then a commit of a server
#
# First what the installer has to refuse, each time into a directory of its own
# (CRT_INSTALL_ROOT), where it must then have left nothing: an archive that was changed, sums
# that were changed, a sum given with --sha256 that is another, an archive with a file
# outside its directory or with a link in it, one that says it is of another version, one
# that needs a newer system than this, a directory without an archive, and provenance that
# cannot be checked or does not hold. `gh` is played by a script here: what is checked is
# what this installer asks it and does with its answer, not GitHub.
#
# Then the archive is installed for real, under /usr/local (through sudo when that is not
# yours to write, as the installer does it), and scripts/check-consumer.sh, with the
# arguments that follow the version, builds and runs a program outside the workspace on it.
set -eu

case $# in
  2 | 4) ;;
  *)
    echo "usage: check-prebuilt.sh DIR VERSION [REPOSITORY COMMIT|TAG]" >&2
    exit 2
    ;;
esac
dir=$(CDPATH='' cd -- "$1" && pwd -P)
version=$2
shift 2

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd -P)
install=$ROOT/scripts/install-crt.sh

case "$(uname -s) $(uname -m)" in
  "Linux x86_64") platform=linux-x86_64 ;;
  "Linux aarch64" | "Linux arm64") platform=linux-arm64 ;;
  "Darwin arm64") platform=macos-arm64 ;;
  MINGW*" x86_64" | MSYS*" x86_64" | CYGWIN*" x86_64") platform=windows-x86_64 ;;
  *) echo "check-prebuilt.sh: no archive is made for $(uname -s) $(uname -m)" >&2; exit 1 ;;
esac
base=blood-aws-crt-$version-$platform
archive=$base.tar.gz
if [ ! -f "$dir/$archive" ] || [ ! -f "$dir/SHA256SUMS" ]; then
  echo "check-prebuilt.sh: $dir holds no $archive with its SHA256SUMS: run scripts/package-crt.sh $version $dir" >&2
  exit 1
fi

sha256() {
  if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | cut -d' ' -f1; else shasum -a 256 "$1" | cut -d' ' -f1; fi
}
say() { printf '== %s\n' "$*"; }

work=$(mktemp -d "${TMPDIR:-/tmp}/crt-check.XXXXXX")
trap 'rm -rf "$work"' EXIT
trap 'exit 1' HUP INT QUIT PIPE TERM
echo 0 >"$work/count"

# attempt STATUS TEXT WHAT -- ARGUMENTS...: the installer, into a root of its own, ends with
# STATUS and says TEXT. With a status other than 0 it has installed nothing.
attempt() {
  status=$1 text=$2 what=$3
  shift 4
  # Counted in a file: some attempts run in a subshell, with a PATH of their own.
  count=$(($(cat "$work/count") + 1))
  echo "$count" >"$work/count"
  root=$work/root-$count
  set +e
  CRT_INSTALL_ROOT=$root "$install" --prebuilt "$@" >"$work/out" 2>&1
  got=$?
  set -e
  if [ "$got" -ne "$status" ] || ! grep -q -e "$text" "$work/out"; then
    echo "check-prebuilt.sh: $what: expected status $status and '$text', got status $got and:" >&2
    cat "$work/out" >&2
    exit 1
  fi
  if [ "$status" -ne 0 ] && [ -e "$root" ]; then
    echo "check-prebuilt.sh: $what: it was refused, and yet something was installed:" >&2
    find "$root" | head -n 20 >&2
    exit 1
  fi
  say "$what: status $got, \"$(grep -e "$text" "$work/out" | head -n 1 | sed 's/^install-crt.sh: //; s/^== //')\""
}

# sums DIRECTORY: its SHA256SUMS, written again for the archive that is in it.
sums() {
  for file in "$1"/blood-aws-crt-*.tar.gz; do
    printf '%s  %s\n' "$(sha256 "$file")" "${file##*/}"
  done >"$1/SHA256SUMS"
}

# repacked NAME: a directory $work/NAME with the archive unpacked in $work/NAME.tree, for a
# test to change before it calls pack NAME.
repacked() {
  mkdir "$work/$1" "$work/$1.tree"
  tar -xzf "$dir/$archive" -C "$work/$1.tree"
}
# Files and links only, as the real archive has no entry for a directory.
pack() {
  (cd "$work/$1.tree" && find . ! -type d | sed 's|^\./||' | LC_ALL=C sort | tar -czf "$work/$1/${2:-$archive}" -T -)
  sums "$work/$1"
}

good=$(sha256 "$dir/$archive")

# 1. The archive is not the one the sums are of.
mkdir "$work/changed"
cp "$dir/SHA256SUMS" "$work/changed/"
{ cat "$dir/$archive"; printf 'x'; } >"$work/changed/$archive"
attempt 1 "is not the file that was expected" "an archive that was changed" -- --version "$version" --from "$work/changed" --attestation skip

# 2. The sums are not those of the archive.
mkdir "$work/sums"
cp "$dir/$archive" "$work/sums/"
printf '%064d  %s\n' 0 "$archive" >"$work/sums/SHA256SUMS"
attempt 1 "is not the file that was expected" "sums that were changed" -- --version "$version" --from "$work/sums" --attestation skip

# 3. The sum the caller gives is another; and the right one needs no SHA256SUMS.
mkdir "$work/alone"
cp "$dir/$archive" "$work/alone/"
attempt 1 "the SHA-256 given with --sha256" "a sum given with --sha256 that is another" -- --version "$version" --from "$work/alone" --attestation skip --sha256 "$(printf '%064d' 1)"
attempt 0 "the SHA-256 given with --sha256" "the right sum given with --sha256, and no SHA256SUMS" -- --version "$version" --from "$work/alone" --attestation skip --sha256 "$good"

# 4. A file outside the archive's directory, and a link inside it. The sums are right.
repacked outside
echo x >"$work/outside.tree/beside"
pack outside
attempt 1 "holds files outside" "an archive with a file outside its directory" -- --version "$version" --from "$work/outside" --attestation skip
repacked link
# (To nowhere: where a link cannot be made, Git Bash copies what it points to instead.)
ln -s nowhere "$work/link.tree/$base/include/elsewhere" 2>/dev/null || :
if [ -L "$work/link.tree/$base/include/elsewhere" ]; then
  pack link
  attempt 1 "is not a plain file" "an archive with a link in it" -- --version "$version" --from "$work/link" --attestation skip
else
  say "an archive with a link in it: not tried, this system makes no links here"
fi

# 5. The archive of one version under the name of another.
repacked renamed
mv "$work/renamed.tree/$base" "$work/renamed.tree/blood-aws-crt-v999.0.0-$platform"
pack renamed "blood-aws-crt-v999.0.0-$platform.tar.gz"
attempt 1 "says it is of $version, not of v999.0.0" "an archive that is of another version" -- --version v999.0.0 --from "$work/renamed" --attestation skip

# 6. Built for a newer system than this one.
case $platform in
  linux-* | macos-*)
    repacked newer
    sed -e 's/^glibc-min: .*/glibc-min: 999.0/' -e 's/^macos-min: .*/macos-min: 999.0/' \
      "$work/newer.tree/$base/MANIFEST.txt" >"$work/manifest"
    cp "$work/manifest" "$work/newer.tree/$base/MANIFEST.txt"
    pack newer
    attempt 3 "999.0 or newer" "an archive that needs a newer system" -- --version "$version" --from "$work/newer" --attestation skip
    ;;
esac

# 7. Nothing to take: no sums, and sums that name no archive for this system.
mkdir "$work/empty"
attempt 3 "has no SHA256SUMS" "a directory with no archives" -- --version "$version" --from "$work/empty" --attestation skip
mkdir "$work/other"
echo "$good  blood-aws-crt-$version-plan9-mips.tar.gz" >"$work/other/SHA256SUMS"
attempt 3 "there is no archive for this system" "sums that name no archive for this system" -- --version "$version" --from "$work/other" --attestation skip

# 8. Provenance. Each `gh` below is a script that answers as said and writes down what it
# was asked.
gh_that() {
  mkdir -p "$work/gh-$1"
  {
    echo '#!/bin/sh'
    echo "echo \"\$*\" >>'$work/gh-$1/asked'"
    echo "case \$1 in auth) exit $2 ;; attestation) echo 'the answer of a gh that is played'; exit $3 ;; esac"
  } >"$work/gh-$1/gh"
  chmod +x "$work/gh-$1/gh"
}
gh_that out 1 1
gh_that no 0 1
gh_that yes 0 0
(
  PATH="$work/gh-out:$PATH"
  attempt 1 "cannot be checked" "--attestation require, and a gh that is not logged in" -- --version "$version" --from "$dir" --attestation require
  attempt 0 "build provenance: NOT CHECKED" "the same gh, and nothing said about attestation" -- --version "$version" --from "$dir"
)
(
  PATH="$work/gh-no:$PATH"
  attempt 1 "GitHub has no proof" "a gh that finds no attestation" -- --version "$version" --from "$dir"
)
(
  PATH="$work/gh-yes:$PATH"
  CRT_REPOSITORY=someone/somewhere
  export CRT_REPOSITORY
  attempt 0 "build provenance: built by" "a gh that verifies" -- --version "$version" --from "$dir" --attestation require
)
asked=$(grep '^attestation verify' "$work/gh-yes/asked")
for part in "--repo someone/somewhere" "--signer-workflow someone/somewhere/.github/workflows/release-crt.yml" \
  "--source-ref refs/tags/$version" "--deny-self-hosted-runners"; do
  case $asked in
    *"$part"*) ;;
    *)
      echo "check-prebuilt.sh: gh was not asked for '$part': $asked" >&2
      exit 1
      ;;
  esac
done

# 9. What a good install leaves is what the archive holds, file for file.
attempt 0 "build provenance: not checked (--attestation skip)" "the archive as it is" -- --version "$version" --from "$dir" --attestation skip
(cd "$root" && find usr -type f | LC_ALL=C sort) >"$work/installed"
tar -tzf "$dir/$archive" | sed \
  -e "s|^$base/include/|usr/local/include/blood-aws-crt/|" \
  -e "s|^$base/lib/|usr/local/lib/blood-aws-crt/|" \
  -e "s|^$base/licenses/|usr/local/lib/blood-aws-crt/licenses/|" \
  -e "s|^$base/MANIFEST.txt\$|usr/local/lib/blood-aws-crt/MANIFEST.txt|" | LC_ALL=C sort >"$work/packed"
if ! cmp -s "$work/installed" "$work/packed"; then
  echo "check-prebuilt.sh: what is installed is not what the archive holds:" >&2
  diff "$work/packed" "$work/installed" >&2 || :
  exit 1
fi
say "$(wc -l <"$work/installed" | tr -d ' ') files installed, the ones the archive holds"

say "the archive, installed for this machine"
case $platform in
  windows-*)
    # On the drive where scripts/check-consumer.sh makes its program, which is the one of
    # the temporary directory: that is where the compiler will look.
    CRT_INSTALL_ROOT=$(cd "$work" && pwd -W | cut -c1-2)
    export CRT_INSTALL_ROOT
    ;;
esac
"$install" --prebuilt --version "$version" --from "$dir" --attestation skip

"$ROOT/scripts/check-consumer.sh" "$@"
say "ok: the archive is refused when it should be, installs, and a program links against it"
