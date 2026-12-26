#!/bin/sh
# Generates the client of one AWS service into a project of your own, without a clone of this
# repository. Run it in the project, which already depends on the runtime (`aws`) from Git:
#
#     sh add-client.sh kinesis               # writes aws/kinesis/, the client <package>.aws.kinesis
#     sh add-client.sh list [TEXT]           # the services, or those with TEXT in their name
#     sh add-client.sh kinesis --project DIR --out DIR --namespace NAME ...
#
# Everything after the script's name goes to the generator's `add` (or `list`) as it is:
# codegen/cli.blood has the options and the exit statuses.
#
# All this script does is build the generator, which is a Blood program of this repository,
# at the very commit the project has the runtime at: it reads that commit and the
# repository's address in the project's package.lock, makes a scratch project that depends
# on `aws` and `aws.codegen` there, and builds a five-line program that calls
# `aws.codegen.run`. A client is written against one release of the runtime, so the two are
# never taken apart. The scratch project is removed afterwards; Blood keeps what it fetched
# in its package cache.
#
# The same without this script, on any system Blood runs on: the five steps below, by hand.
set -eu

PATH="$HOME/.blood/bin:$PATH"
export PATH
CAPS=Clock,Env,Random

fail() {
  echo "add-client.sh: $*" >&2
  exit 2
}

[ "$#" -ge 1 ] || fail "usage: add-client.sh SERVICE [OPTIONS] | add-client.sh list [TEXT]"

# The project is where the generator will look too: --project DIR, or here.
project=.
previous=
for arg in "$@"; do
  if [ "$previous" = --project ]; then project=$arg; fi
  case $arg in
    --project=*) project=${arg#--project=} ;;
  esac
  previous=$arg
done
[ -d "$project" ] || fail "no project at $project"

# The lock file of the project, or of the workspace above it.
dir=$(CDPATH='' cd -- "$project" && pwd -P)
lock=
while :; do
  if [ -f "$dir/package.lock" ]; then lock=$dir/package.lock; break; fi
  [ "$dir" != / ] || break
  dir=$(dirname -- "$dir")
done
[ -n "$lock" ] || fail "no package.lock in $project or above it: the project has to depend on the runtime first, see https://guizmaii-opensource.github.io/blood-aws/guide/your-project"

# Where the project has `aws` from: the address and the commit of its LockedDep.
pinned=$(awk '
  /LockedDep *\{/ { name = ""; url = ""; commit = "" }
  /^ *name: *"/   { split($0, part, "\""); name = part[2] }
  /^ *url: *"/    { split($0, part, "\""); url = part[2] }
  /^ *commit: *"/ { split($0, part, "\""); commit = part[2] }
  /^ *\}/         { if (name == "aws" && url != "" && commit != "") { print url " " commit; exit } }
' "$lock")
[ -n "$pinned" ] || fail "$lock records no package \`aws\` with an address and a commit: the project has to depend on the runtime first"
url=${pinned% *}
commit=${pinned#* }

# The Blood the project pins, if it pins one: the generator is built by the same.
toolchain=$(sed -n 's/.*toolchain: *"\([0-9][0-9.]*\)".*/\1/p' "$(dirname -- "$lock")/workspace.blood" "$(dirname -- "$lock")/package.blood" 2>/dev/null | head -n 1)

work=$(mktemp -d "${TMPDIR:-/tmp}/aws-add-client.XXXXXX")
trap 'rm -rf "$work"' EXIT
trap 'exit 1' HUP INT QUIT PIPE TERM

# The five steps. What they print goes to a log that is shown only if one fails.
build() {
  cd "$work" &&
    blood new generator &&
    cd generator &&
    { [ -z "$toolchain" ] || blood toolchain use "$toolchain"; } &&
    blood pkg add "$url" --rev "$commit" --path aws --caps "$CAPS" &&
    blood pkg add "$url" --rev "$commit" --path codegen --name aws.codegen --caps "$CAPS,Fs,Stdio,Process" &&
    cat > main.blood <<'BLOOD' &&
namespace generator

pub fn main() -> u8 needs { std.sys.Host } {
    aws.codegen.run(std.os.args())
}
BLOOD
    blood build generator.main -o "$work/aws-codegen"
}
if ! (build) > "$work/build.log" 2>&1; then
  cat "$work/build.log" >&2
  echo "add-client.sh: could not build the generator of $url at $commit" >&2
  echo "add-client.sh: \`add\` is part of the generator since v0.7.0; an older release has none" >&2
  exit 1
fi

if [ "$1" = list ]; then
  "$work/aws-codegen" "$@"
else
  "$work/aws-codegen" add "$@"
fi
