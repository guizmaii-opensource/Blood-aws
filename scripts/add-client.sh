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
# never taken apart. `list` is built the same way and so needs the project's package.lock
# too: the services it prints are those the release the project has can generate. The
# scratch project is removed afterwards; Blood keeps what it fetched in its package cache.
#
# The same without this script, on any system Blood runs on: the five steps below, by hand.
#
# The whole script is one function, called on its last line: a copy that was cut short on its
# way, as `curl ... | sh` can cut one, runs nothing.

main() {
  set -eu

  PATH="$HOME/.blood/bin:$PATH"
  export PATH
  CAPS=Clock,Env,Random

  usage='usage: add-client.sh SERVICE [OPTIONS]   the client of SERVICE, into the project here or at --project DIR
       add-client.sh list [TEXT]          the services, or those with TEXT in their name
Both need the package.lock of the project, or of the workspace above it: the generator that
is built and run is that of the release of the runtime the project depends on.'

  fail() {
    echo "add-client.sh: $*" >&2
    exit 2
  }

  if [ "$#" -lt 1 ]; then
    printf '%s\n' "$usage" >&2
    exit 2
  fi
  case $1 in
    -h | --help | help)
      printf '%s\n' "$usage"
      exit 0
      ;;
  esac

  # The project is where the generator will look too: --project DIR, or here. A model that
  # is read from this machine is not downloaded, and `list` downloads nothing.
  project=.
  downloads=yes
  previous=
  for arg in "$@"; do
    if [ "$previous" = --project ]; then project=$arg; fi
    case $arg in
      --project=*) project=${arg#--project=} ;;
      --model | --model=* | --models | --models=*) downloads=no ;;
    esac
    previous=$arg
  done
  [ "$1" != list ] || downloads=no

  # What is needed, before anything is made.
  command -v blood >/dev/null 2>&1 ||
    fail "no \`blood\` on the PATH or in $HOME/.blood/bin: install Blood first, see https://github.com/anomalyco/blood"
  if [ "$downloads" = yes ]; then
    command -v curl >/dev/null 2>&1 ||
      fail "no \`curl\` on the PATH, and the generator downloads the model with it: install curl, or name a copy of the model on this machine with --model FILE or --models DIR"
  fi
  [ -d "$project" ] || fail "no project at $project"

  # The lock file of the project, or of the workspace above it.
  dir=$(CDPATH='' cd -- "$project" && pwd -P)
  lock=
  while :; do
    if [ -f "$dir/package.lock" ]; then
      lock=$dir/package.lock
      break
    fi
    [ "$dir" != / ] || break
    dir=$(dirname -- "$dir")
  done
  [ -n "$lock" ] || fail "no package.lock in $project or above it: the project has to depend on the runtime first, see https://guizmaii-opensource.github.io/blood-aws/guide/your-project"

  # Where the project has `aws` from: the commit, the version and the address of its LockedDep.
  pinned=$(awk '
    /LockedDep *\{/  { name = ""; url = ""; commit = ""; version = "" }
    /^ *name: *"/    { split($0, part, "\""); name = part[2] }
    /^ *url: *"/     { split($0, part, "\""); url = part[2] }
    /^ *commit: *"/  { split($0, part, "\""); commit = part[2] }
    /^ *version: *"/ { split($0, part, "\""); version = part[2] }
    /^ *\}/          { if (name == "aws" && url != "" && commit != "") { print commit "\t" version "\t" url; exit } }
  ' "$lock")
  [ -n "$pinned" ] || fail "$lock records no package \`aws\` with an address and a commit: the project has to depend on the runtime first"
  tab=$(printf '\t')
  commit=${pinned%%"$tab"*}
  rest=${pinned#*"$tab"}
  release=${rest%%"$tab"*}
  url=${rest#*"$tab"}

  # The lock file is a file of the project, and what it says goes to commands. The address
  # has to be one of those Blood writes there, none of which can be taken for an option, and
  # the commit a full commit id.
  case $url in
    -* | *[[:space:]]* | *[[:cntrl:]]*)
      fail "$lock gives the package \`aws\` an address that is none: \"$(printf '%s' "$url" | tr -c '[:print:]' '?')\""
      ;;
    https://?* | ssh://?* | file:///?* | git@?*:?*) ;;
    *)
      fail "$lock gives the package \`aws\` the address \"$url\": an https://, ssh://, git@host:path or file:/// address is expected, as Blood writes them"
      ;;
  esac
  case $commit in
    *[!0-9a-f]*) fail "$lock gives the package \`aws\` the commit \"$commit\", which is no commit id" ;;
  esac
  [ "${#commit}" -eq 40 ] || fail "$lock gives the package \`aws\` the commit \"$commit\", which is no full commit id"
  # The version is only ever printed.
  case $release in
    *[!0-9A-Za-z.+-]*) release= ;;
  esac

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
    # What Blood said, as it said it: the reason is there.
    cat "$work/build.log" >&2
    echo "add-client.sh: could not build the generator of $url at $commit: Blood's own words are above" >&2
    # The one reason this script can name: a release whose generator no program can call.
    if grep -q 'unbound_name: aws\.codegen' "$work/build.log"; then
      echo "add-client.sh: the project has the runtime at ${release:+version $release, }a release whose generator has no \`add\` yet: move the project to a later release of the runtime, see https://guizmaii-opensource.github.io/blood-aws/guide/your-project" >&2
    fi
    exit 1
  fi

  if [ "$1" = list ]; then
    "$work/aws-codegen" "$@"
  else
    "$work/aws-codegen" add "$@"
  fi
}

main "$@"
