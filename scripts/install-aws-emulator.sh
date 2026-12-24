#!/bin/sh
# Installs AWS Emulator (https://github.com/aws/aws-emulator) from AWS's Debian package:
#
#     scripts/install-aws-emulator.sh
#
# It takes the current long-term-support release. Before anything is installed, the package's
# signature is checked against the key AWS publishes beside it, and that key against the
# fingerprint the AWS Emulator User Guide gives ("Getting started on Linux").
#
# For Debian and Ubuntu on x86-64 and arm64. Needs curl, gpg and root, through sudo when it is
# not run as root. `apt-get remove aws-emulator` takes it away again.
set -eu

FINGERPRINT=98BCF336A3BE53B734E967C52E5BF49BD940F624
PACKAGES=https://downloads.aws.com/aws-emulator/packages/aws-emulator/LTS/latest
KEY=https://downloads.aws.com/keys/gpg/current.asc

architecture=$(dpkg --print-architecture)
case $architecture in
  amd64 | arm64) package=aws-emulator_$architecture.deb ;;
  *)
    echo "AWS Emulator has no Debian package for $architecture" >&2
    exit 1
    ;;
esac

work=$(mktemp -d "${TMPDIR:-/tmp}/aws-emulator.XXXXXX")
trap 'rm -rf "$work"' EXIT
trap 'exit 1' HUP INT QUIT PIPE TERM
# A keyring of its own: the only key in it is the one fetched here.
export GNUPGHOME="$work/gnupg"
mkdir -m 700 "$GNUPGHOME"

echo "== fetching $PACKAGES/$package"
curl -fsSL --retry 3 -o "$work/$package" "$PACKAGES/$package"
curl -fsSL --retry 3 -o "$work/$package.sig" "$PACKAGES/$package.sig"
curl -fsSL --retry 3 -o "$work/key.asc" "$KEY"

gpg --quiet --batch --import "$work/key.asc"
if ! gpg --batch --with-colons --fingerprint | grep -q "^fpr:.*:$FINGERPRINT:"; then
  echo "the key at $KEY is not $FINGERPRINT: nothing was installed" >&2
  gpg --batch --fingerprint >&2
  exit 1
fi
# Three things have to hold: gpg itself accepts the signature, it calls it good (GOODSIG: a
# signature of an expired or revoked key is EXPKEYSIG or REVKEYSIG, though it verifies), and
# the primary key that vouches for it, which ends the VALIDSIG line, is the one pinned above.
if ! gpg --batch --status-fd 3 --verify "$work/$package.sig" "$work/$package" 3>"$work/status" 2>"$work/verify.log" ||
  ! grep -q '^\[GNUPG:\] GOODSIG ' "$work/status" ||
  ! grep -q "^\[GNUPG:\] VALIDSIG .* $FINGERPRINT\$" "$work/status"; then
  echo "$package is not signed by $FINGERPRINT: nothing was installed" >&2
  cat "$work/verify.log" >&2
  exit 1
fi
echo "== $package carries a good signature of $FINGERPRINT"

if [ "$(id -u)" -eq 0 ]; then
  dpkg --install "$work/$package"
else
  sudo dpkg --install "$work/$package"
fi
aws-emulator --version
