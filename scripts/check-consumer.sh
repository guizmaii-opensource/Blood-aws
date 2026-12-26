#!/bin/sh
# Checks that a program outside this workspace can depend on the packages the way a user
# would: `blood pkg add` from a Git repository, then check, build and run.
#
#   scripts/build-crt.sh && sudo scripts/install-crt.sh   # once (or install-crt.sh --prebuilt)
#   scripts/check-consumer.sh                             # this checkout
#   scripts/check-consumer.sh github:OWNER/NAME COMMIT    # a commit, as a server has it
#   scripts/check-consumer.sh github:OWNER/NAME TAG       # a release, the same way
#
# Without arguments, the repository the program depends on is a copy of this checkout's
# tracked files, committed and tagged in a scratch directory and named by a file:// URL.
# From there on everything goes the way it goes for a repository on a server: the fetch,
# the lock file, the capabilities each package asks for, the C code of aws.crt. The copy is
# made with SHA-1 object ids whatever Git's default is here: Blood reads commit ids of 40
# hexadecimal digits and finds no revision in a SHA-256 repository (0.0.23 still does not).
#
# With a repository and the full id of one of its commits, the packages are fetched from
# there instead, which is what a user's `blood pkg add` does. CI runs it both ways. Anything
# that is not forty hexadecimal digits is taken for a tag: CI runs it that way too when a
# release is tagged, which is how the documented `blood pkg add ...@vX.Y.Z` is checked.
#
# The program lists SQS queues. It runs with made-up credentials against a local port
# nothing listens on, so it gets as far as a signed request and a refused connection.
#
# It pins the Blood that this checkout's workspace.blood pins. To check an older release
# with the Blood it was written for, say which: BLOOD_TOOLCHAIN=0.0.19 before the command.
set -eu

case $# in
  0) source='' ;;
  2) source=$1 revision=$2 ;;
  *)
    echo "usage: check-consumer.sh [REPOSITORY COMMIT|TAG]" >&2
    exit 2
    ;;
esac

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd -P)
PATH="$HOME/.blood/bin:$PATH"
export PATH
CAPS=Clock,Env,Random

version=$(sed -n 's/.*toolchain: *"\([0-9][0-9.]*\)".*/\1/p' "$ROOT/workspace.blood")
if [ -z "$version" ]; then
  echo "check-consumer.sh: workspace.blood pins no toolchain" >&2
  exit 1
fi

work=$(mktemp -d "${TMPDIR:-/tmp}/aws-consumer.XXXXXX")
# On Windows, in Git Bash, the CRT is on a drive: the one of the program that is built here,
# because that is where the compiler looks (see scripts/install-crt.sh). A program is an .exe.
case $(uname -s) in
  MINGW* | MSYS* | CYGWIN*)
    crt=$(cd "$work" && pwd -W | cut -c1-2)/usr/local/lib/blood-aws-crt/aws-c-auth.lib
    exe=.exe
    ;;
  *)
    crt=/usr/local/lib/blood-aws-crt/libaws-c-auth.a
    exe=
    ;;
esac
if [ ! -f "$crt" ]; then
  rmdir "$work"
  echo "check-consumer.sh: no CRT at $crt:" \
    "run scripts/build-crt.sh and scripts/install-crt.sh, or scripts/install-crt.sh --prebuilt" >&2
  exit 1
fi
trap 'rm -rf "$work"' EXIT
trap 'exit 1' HUP INT QUIT PIPE TERM

say() { printf '== %s\n' "$*"; }

# From here on "$@" is how the revision is named to `blood pkg add`.
if [ -z "$source" ]; then
  say "a repository with one tag, from the tracked files of $ROOT"
  mkdir "$work/repo"
  (cd "$ROOT" && git ls-files -z | tar --null -T - -cf -) | tar -xf - -C "$work/repo"
  # The scratch repository takes nothing from the caller's git: no signing, no hooks.
  git -C "$work/repo" init -q --object-format=sha1 -b main
  git -C "$work/repo" add -A
  git -C "$work/repo" -c user.name=check -c user.email=check@example.invalid \
    -c commit.gpgsign=false -c core.hooksPath=/dev/null commit -q -m "The checkout"
  git -C "$work/repo" -c tag.gpgsign=false tag v0.0.0
  # A Windows program is given the directory as Windows names it, with its drive.
  if [ -n "$exe" ]; then
    source="file:///$(cd "$work/repo" && pwd -W)"
  else
    source="file://$work/repo"
  fi
  set -- --tag v0.0.0

  # The packages of one repository depend on each other, and only a direct dependency may
  # be a local URL unless Blood is told otherwise. An https:// URL needs no such thing.
  BLOOD_PKG_ALLOW_LOCAL=1
  export BLOOD_PKG_ALLOW_LOCAL
else
  # Blood takes a commit by its full id only, so forty hexadecimal digits are a commit and
  # anything else is a tag.
  case $revision in
    *[!0-9a-f]*) full=no ;;
    *) if [ "${#revision}" -eq 40 ]; then full=yes; else full=no; fi ;;
  esac
  if [ "$full" = yes ]; then
    say "the repository $source at commit $revision"
    set -- --rev "$revision"
  else
    say "the repository $source at tag $revision"
    set -- --tag "$revision"
  fi
fi

say "a program of its own, on Blood $version"
(cd "$work" && blood new app >/dev/null)
cd "$work/app"
# It pins the compiler, as a project does. Without a pin it would be checked by whichever
# Blood is this machine's default, which need not be the one these packages are written for.
blood toolchain use "$version" >/dev/null

# Asked for plainly, a package is not added: Blood names the capabilities it wants first.
if blood pkg add "$source" "$@" --path aws >"$work/asked.out" 2>&1; then
  echo "check-consumer.sh: aws was added without its capabilities being asked for" >&2
  exit 1
fi
if ! grep -q -e "--caps $CAPS" "$work/asked.out"; then
  echo "check-consumer.sh: blood pkg add did not ask for --caps $CAPS:" >&2
  cat "$work/asked.out" >&2
  exit 1
fi

say "blood pkg add: the runtime, the binding to the CRT, one generated client"
blood pkg add "$source" "$@" --path aws --caps "$CAPS"
blood pkg add "$source" "$@" --path aws/crt --name aws.crt --caps "$CAPS" --allow-ffi
blood pkg add "$source" "$@" --path aws/sqs --name aws.sqs --caps "$CAPS"

cat >main.blood <<'BLOOD'
namespace app

priv fn queues() -> u64 needs { aws.sqs.Sqs } fails { aws.Error } {
    let page = aws.sqs.Sqs.list_queues(aws.sqs.ListQueuesRequest {})?
    (page.queue_urls ?? []).len()
}

pub fn main() -> u8 needs { std.sys.Host } {
    try {
        let config = aws.Config.from_env()?
        provide {
            aws.crt.Native,
            aws.crt.Live(aws.crt.Options.from_env()),
            aws.Call.Live(config),
            aws.sqs.Sqs.Live,
        } {
            let count = queues()?
            std.sys.Stdio.write_out("${count} queues\n") ?? ()
        }
        0
    } catch {
        e => {
            std.sys.Stdio.eprintln(e.describe())
            1
        },
    }
}
BLOOD

say "blood check"
blood check
say "blood build"
blood build app.main -o "$work/program$exe"

say "run: a signed request to a port nothing listens on"
# The request has to go to that port: the caller's proxy and the switches that pick another
# endpoint stay out of it.
unset AWS_SESSION_TOKEN AWS_USE_FIPS_ENDPOINT AWS_USE_DUALSTACK_ENDPOINT
set +e
out=$(AWS_REGION=us-east-1 AWS_ENDPOINT_URL=http://127.0.0.1:1 \
  AWS_ACCESS_KEY_ID=AKIDCONSUMERCHECK AWS_SECRET_ACCESS_KEY=not-a-secret \
  NO_PROXY=127.0.0.1 no_proxy=127.0.0.1 \
  "$work/program$exe" 2>&1)
code=$?
set -e
printf '%s\n' "$out"
if [ "$code" -ne 1 ] || ! printf '%s' "$out" | grep -q "ConnectionError"; then
  echo "check-consumer.sh: expected exit 1 with a ConnectionError, got exit $code" >&2
  exit 1
fi
say "ok: a program outside the workspace fetches, checks, builds and runs"
