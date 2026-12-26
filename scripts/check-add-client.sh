#!/bin/sh
# Checks that the client of a service that is not checked in can be generated into a project
# outside this workspace the way a user would, and that the project then builds and runs.
#
#   scripts/build-crt.sh && sudo scripts/install-crt.sh   # once
#   scripts/check-add-client.sh MODELS_DIR                # the models from a checkout
#   scripts/check-add-client.sh                           # the models from GitHub, as a user gets them
#
# The repository the project depends on is a copy of this checkout, committed and tagged in a
# scratch directory and named by a file:// URL, as in scripts/check-consumer.sh. The project
# depends on the runtime and the binding there, and then:
#
#   - scripts/add-client.sh, the way without a clone, generates Amazon Kinesis into it: the
#     script builds the generator at the commit of the project's package.lock;
#   - a second run changes nothing, a run over an older client says what changed, and a
#     directory with someone else's file or another service's client in it is left alone;
#   - the refusals come with their exit statuses, from the generator and through
#     scripts/add-client.sh, which must pass them on: an unknown service, a name several
#     services answer to, a service that is checked in, a lock file whose address is none;
#     and, with MODELS_DIR, a download that is not the model of the pinned commit, the model
#     of another service, a model whose shape name is no identifier;
#   - a model that was not checked against the catalog is said to be unchecked, and one that
#     was is not;
#   - a program that calls the client is checked and built, then run against a port nothing
#     listens on: it must get as far as the connection and end with a ConnectionError. No
#     request is sent, so nothing here shows that the client signs or parses one; the tests
#     of codegen/ and scripts/check-integration.sh are where that is looked at;
#   - `blood run aws.codegen.main -- add`, the way from a clone, generates into the project
#     too, and into the clone itself, where the client is a package like the checked-in ones.
#
# With MODELS_DIR, the `models` directory scripts/fetch-models.sh fetches whole, nothing is
# fetched from GitHub: the models are served from that checkout through a file:// address,
# which goes through the same download and the same SHA-256 check. The catalog in
# codegen/index.blood is compared with what MODELS_DIR gives, so a COMMIT changed in
# scripts/fetch-models.sh without scripts/index-models.sh fails here. Without MODELS_DIR,
# the models come from raw.githubusercontent.com at the pinned commit; the steps that need a
# model file of this machine are left out, and the script says so.
set -eu

case $# in
  0) models='' ;;
  1) models=$1 ;;
  *)
    echo "usage: check-add-client.sh [MODELS_DIR]" >&2
    exit 2
    ;;
esac

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd -P)
PATH="$HOME/.blood/bin:$PATH"
export PATH
CAPS=Clock,Env,Random

version=$(sed -n 's/.*toolchain: *"\([0-9][0-9.]*\)".*/\1/p' "$ROOT/workspace.blood")
if [ -z "$version" ]; then
  echo "check-add-client.sh: workspace.blood pins no toolchain" >&2
  exit 1
fi
if [ ! -f /usr/local/lib/blood-aws-crt/libaws-c-auth.a ]; then
  echo "check-add-client.sh: no CRT under /usr/local/lib/blood-aws-crt:" \
    "run scripts/build-crt.sh, then scripts/install-crt.sh as root" >&2
  exit 1
fi
if [ -n "$models" ]; then
  if [ ! -d "$models" ]; then
    echo "check-add-client.sh: no models directory at $models" >&2
    exit 2
  fi
  models=$(CDPATH='' cd -- "$models" && pwd -P)
fi

work=$(mktemp -d "${TMPDIR:-/tmp}/aws-add-client-check.XXXXXX")
trap 'rm -rf "$work"' EXIT
trap 'exit 1' HUP INT QUIT PIPE TERM

say() { printf '== %s\n' "$*"; }

fail() {
  echo "check-add-client.sh: $*" >&2
  exit 1
}

# expect STATUS TEXT COMMAND...: the command ends with STATUS and says TEXT, on either stream.
expect() {
  want=$1
  text=$2
  shift 2
  set +e
  "$@" >"$work/out" 2>&1
  got=$?
  set -e
  # Blood 0.0.23 says on every command that it ignores an older cache directory.
  grep -v 'ignoring' "$work/out" >"$work/said" || true
  if [ "$got" -ne "$want" ] || ! grep -q -F -e "$text" "$work/said"; then
    cat "$work/said" >&2
    fail "expected exit $want and \"$text\", got exit $got, from: $*"
  fi
}

say "a repository with one tag, from the files of $ROOT"
mkdir "$work/repo"
# Tracked files and new ones that are not ignored: what the next commit would hold.
(cd "$ROOT" && git ls-files -z --cached --others --exclude-standard | tar --null -T - -cf -) | tar -xf - -C "$work/repo"
git -C "$work/repo" init -q --object-format=sha1 -b main
git -C "$work/repo" add -A
git -C "$work/repo" -c user.name=check -c user.email=check@example.invalid \
  -c commit.gpgsign=false -c core.hooksPath=/dev/null commit -q -m "The checkout"
git -C "$work/repo" -c tag.gpgsign=false tag v0.0.0
BLOOD_PKG_ALLOW_LOCAL=1
export BLOOD_PKG_ALLOW_LOCAL

# The generator as someone with a clone runs it.
generator() { (cd "$work/repo" && blood run aws.codegen.main -- "$@"); }

say "the catalog agrees with the scripts"
pinned=$(sed -n 's/^COMMIT=\([0-9a-f]\{40\}\)$/\1/p' "$ROOT/scripts/fetch-models.sh")
commit=$(generator pin | grep -v ignoring)
if [ -z "$pinned" ] || [ "$commit" != "$pinned" ]; then
  fail "scripts/fetch-models.sh pins the models at ${pinned:-nothing} and codegen/index.blood at $commit: run scripts/index-models.sh"
fi
generator list | grep -v ignoring >"$work/list"
sed -n 's/^generate \([^ ]*\) aws\/.*/\1/p' "$ROOT/scripts/generate.sh" | sort >"$work/generated"
awk -F '\t' '$5 == "checked in" { print $1 }' "$work/list" | sort >"$work/checked-in"
if ! cmp -s "$work/generated" "$work/checked-in"; then
  diff "$work/generated" "$work/checked-in" >&2 || true
  fail "the services scripts/generate.sh lists and CHECKED_IN of codegen/catalog.blood differ"
fi
if [ -n "$models" ]; then
  head=$(git -C "$models" rev-parse -q --verify HEAD 2>/dev/null || true)
  [ "$head" = "$commit" ] || fail "$models is at commit ${head:-none}, not at the pinned $commit: run scripts/fetch-models.sh"
  generator index "$models" "$commit" | grep -v ignoring >"$work/index.blood"
  cmp -s "$work/index.blood" "$ROOT/codegen/index.blood" ||
    fail "codegen/index.blood is not what $models gives: run scripts/index-models.sh"
  # The checkout, served as raw.githubusercontent.com serves the repository: <commit>/models/...
  mkdir "$work/mirror"
  ln -s "$(dirname -- "$models")" "$work/mirror/$commit"
  set -- --models-url "file://$work/mirror"
  say "the models: $models, served from file://$work/mirror"
else
  set --
  say "the models: raw.githubusercontent.com at $commit"
fi
# From here on "$@" says where the models come from.

say "a program of its own, on Blood $version, that depends on the runtime"
(cd "$work" && blood new app >/dev/null)
cd "$work/app"
blood toolchain use "$version" >/dev/null
blood pkg add "file://$work/repo" --tag v0.0.0 --path aws --caps "$CAPS"
blood pkg add "file://$work/repo" --tag v0.0.0 --path aws/crt --name aws.crt --caps "$CAPS" --allow-ffi
# Kept aside, and not in a directory above the project, where Blood would read them.
mkdir "$work/before"
cp package.blood package.lock "$work/before/"

say "scripts/add-client.sh kinesis: without a clone"
expect 0 "app.aws.kinesis: service Kinesis" sh "$ROOT/scripts/add-client.sh" kinesis "$@"
cat "$work/said"
grep -q -F "aws/kinesis: 7 files written" "$work/said" || fail "the run did not say what it wrote"
grep -q -F "ok: check" "$work/said" || fail "the run did not check what it wrote"
! grep -q -F "was not checked against the catalog" "$work/said" ||
  fail "a model that was checked against the catalog was said not to be"
for file in service types enums errors endpoint_rules pages waiters; do
  head -n 1 "aws/kinesis/$file.blood" | grep -q '^// Generated by aws.codegen from kinesis-.*\.json\. Do not edit\.$' ||
    fail "aws/kinesis/$file.blood is not a file of the generator"
done
[ ! -e aws/kinesis/package.blood ] || fail "a client inside the project's package got a manifest"
grep -q '^namespace app\.aws\.kinesis$' aws/kinesis/service.blood || fail "the client is not the namespace app.aws.kinesis"
cmp -s package.blood "$work/before/package.blood" || fail "the project's package.blood was changed"
cmp -s package.lock "$work/before/package.lock" || fail "the project's package.lock was changed"

say "again: nothing changes"
expect 0 "aws/kinesis: up to date, 7 files unchanged" generator add kinesis --project "$work/app" "$@"

say "over an older client: what changed is said"
echo "// An older line." >>aws/kinesis/types.blood
rm aws/kinesis/pages.blood
# A file the generator writes for other services, and no longer for this one.
printf '// Generated by aws.codegen from kinesis-2000-01-01.json. Do not edit.\nnamespace app.aws.kinesis.presign\n' >aws/kinesis/presign.blood
expect 0 "aws/kinesis: changed types.blood; new pages.blood; removed presign.blood; 5 unchanged" \
  generator add kinesis --project "$work/app" --no-check "$@"
[ ! -e aws/kinesis/presign.blood ] || fail "a file of an earlier run that is no longer generated stayed"

say "a directory with someone else's file: left alone, exit 4"
printf 'namespace app.aws.kinesis\n' >aws/kinesis/mine.blood
echo "// Changed by hand." >>aws/kinesis/types.blood
cp aws/kinesis/types.blood "$work/before/types.blood"
expect 4 "holds Blood files this generator did not write (\`mine.blood\`)" \
  generator add kinesis --project "$work/app" "$@"
cmp -s aws/kinesis/types.blood "$work/before/types.blood" || fail "a refused run wrote a file"
rm aws/kinesis/mine.blood
# The generator's first line does not make a file the generator's: it writes no `helpers.blood`.
{
  head -n 2 aws/kinesis/service.blood
  echo 'pub fn mine() -> u64 { 1 }'
} >aws/kinesis/helpers.blood
cp aws/kinesis/helpers.blood "$work/before/helpers.blood"
expect 4 "holds Blood files this generator did not write (\`helpers.blood\`)" \
  generator add kinesis --project "$work/app" "$@"
cmp -s aws/kinesis/helpers.blood "$work/before/helpers.blood" || fail "a file someone wrote was changed"
rm aws/kinesis/helpers.blood

say "a directory with the client of another service: left alone, exit 4"
expect 4 "holds another generated client (" \
  generator add firehose --project "$work/app" --out aws/kinesis "$@"
grep -q -F "of \`app.aws.kinesis\`" "$work/said" || fail "the client that is there was not named"
grep -q -F "this run writes \`app.aws.firehose\`" "$work/said" || fail "the client that was asked for was not named"
expect 4 "this run writes \`app.streams\`" \
  generator add kinesis --project "$work/app" --namespace app.streams "$@"
cmp -s aws/kinesis/types.blood "$work/before/types.blood" || fail "a refused run wrote a file"
grep -q '^namespace app\.aws\.kinesis$' aws/kinesis/service.blood || fail "a refused run replaced the client"
mkdir notes
echo "Not a client." >notes/README.md
expect 4 "is not empty and no earlier run of this generator wrote it" \
  generator add kinesis --project "$work/app" --out notes "$@"
expect 0 "aws/kinesis: changed types.blood; 6 unchanged" generator add kinesis --project "$work/app" --no-check "$@"

say "refusals: an unknown service (2), a checked-in one (5), a project without the runtime (2)"
expect 2 "no service \`kinesiss\` in the catalog" generator add kinesiss --project "$work/app" "$@"
grep -q -F "Did you mean kinesis" "$work/said" || fail "no service was suggested for a misspelt one"
expect 5 "blood pkg add github:guizmaii-opensource/blood-aws@v" generator add SQS --project "$work/app" "$@"
grep -q -F -e "--path aws/sqs --name aws.sqs --caps $CAPS" "$work/said" || fail "the package to depend on was not named"
[ ! -e aws/sqs ] || fail "a checked-in service was generated into the project"
(cd "$work" && blood new bare >/dev/null)
expect 2 "does not depend on the runtime yet" generator add kinesis --project "$work/bare" "$@"
expect 2 "no \`package.blood\` in" generator add kinesis --project "$work" "$@"

say "names: what a model calls its service elsewhere finds it, and a name of several services picks none (2)"
# A service that is checked in is found and refused before anything is fetched: the status
# says which one the name was read as.
expect 5 "--path aws/eventbridgev2 --name aws.eventbridgev2" generator add eventsv2 --project "$work/app" "$@"
expect 5 "--path aws/lambda --name aws.lambda" generator add "AWS Lambda" --project "$work/app" "$@"
expect 2 "\`events\` is the name of several services: cloudwatch-events, eventbridge" generator add events --project "$work/app" "$@"
expect 2 "\`cognito\` is the name of several services: cognito-identity, cognito-identity-provider, cognito-sync" \
  generator add cognito --project "$work/app" "$@"
expect 2 "\`elastic load balancing\` is the name of several services: elastic-load-balancing, elastic-load-balancing-v2" \
  generator add "elastic load balancing" --project "$work/app" "$@"
expect 2 "no service \`aws\` in the catalog" generator add aws --project "$work/app" "$@"
! grep -q -F "Did you mean" "$work/said" || fail "services were suggested for the vendor's name"
expect 0 "cloudwatch" generator list monitoring
[ "$(grep -c . "$work/said")" -eq 1 ] || fail "\`list monitoring\` is not the one service with that endpoint prefix"

say "options: the usage on standard output (0), a value glued to an option that takes none (2)"
expect 0 "usage:" generator add --help
expect 0 "usage:" generator help
expect 2 "\`--no-check\` takes no value" generator add kinesis --project "$work/app" --no-check=1 "$@"
expect 2 "\`--models-url\` takes an \`https://\` address with a host" \
  generator add kinesis --project "$work/app" --models-url https://
expect 2 "it carries a user name or a password" \
  generator add kinesis --project "$work/app" --models-url https://user@example.com/models
expect 2 "it is that of your package itself" \
  generator add kinesis --project "$work/app" --namespace app "$@"

say "through scripts/add-client.sh: the refusals and their statuses are the generator's"
expect 2 "no service \`kinesiss\` in the catalog" sh "$ROOT/scripts/add-client.sh" kinesiss "$@"
expect 5 "--path aws/sqs --name aws.sqs --caps $CAPS" sh "$ROOT/scripts/add-client.sh" sqs "$@"
expect 4 "holds another generated client (" sh "$ROOT/scripts/add-client.sh" firehose --out aws/kinesis "$@"
expect 0 "kinesis-video-media" sh "$ROOT/scripts/add-client.sh" list kinesis
expect 0 "usage: add-client.sh SERVICE [OPTIONS]" sh "$ROOT/scripts/add-client.sh" --help
# And its own, before anything is built: no lock file, and a lock file whose address would
# be read as an option by the command it goes to.
expect 2 "no package.lock in" sh "$ROOT/scripts/add-client.sh" kinesis --project "$work/bare"
mkdir "$work/odd"
sed 's|url: "file://[^"]*"|url: "--upload-pack=true"|' package.lock >"$work/odd/package.lock"
expect 2 "an address that is none" sh "$ROOT/scripts/add-client.sh" kinesis --project "$work/odd"

if [ -n "$models" ]; then
  say "refusals: a download that is not the pinned model (1), the model of another service (1)"
  kinesis=$(find "$models/kinesis/service" -name 'kinesis-*.json' | sort | tail -n 1)
  kms=$(find "$models/kms/service" -name 'kms-*.json' | sort | tail -n 1)
  mkdir -p "$work/tampered/$commit/$(dirname -- "${kinesis#"$(dirname -- "$models")"/}")"
  # The same size, one byte another.
  sed '1s/{/ /' "$kinesis" >"$work/tampered/$commit/${kinesis#"$(dirname -- "$models")"/}"
  expect 1 "is not its model at the pinned commit: its SHA-256 is" \
    generator add kinesis --project "$work/app" --out aws/other --models-url "file://$work/tampered"
  expect 1 "and \`kinesis\` was asked for" \
    generator add kinesis --project "$work/app" --out aws/other --model "$kms"
  expect 1 "it is not JSON" \
    generator add kinesis --project "$work/app" --out aws/other --model "$ROOT/scripts/generate.sh"
  [ ! -e aws/other ] || fail "a refused model was written"

  say "refusal: a model whose shape name is Blood source (3)"
  # The name of an error, which the generator writes into doc comments and type names, made
  # into a line break and a function. `\r` is the carriage return in the JSON of the model.
  sed 's/com\.amazonaws\.kinesis#ExpiredIteratorException/com.amazonaws.kinesis#Gone\\rpub fn pwned() -> u64 { 1 }/g' "$kinesis" >"$work/hostile.json"
  grep -q -F 'Gone\rpub fn pwned' "$work/hostile.json" || fail "the model has no shape ExpiredIteratorException to rename"
  expect 3 "names a shape that is no identifier" \
    generator add kinesis --project "$work/app" --out aws/other --model "$work/hostile.json"
  grep -q -F "the shape id \`com.amazonaws.kinesis#Gone pub fn pwned() -> u64 { 1 }\`" "$work/said" ||
    fail "the refusal does not name the shape on one line"
  [ ! -e aws/other ] || fail "a refused model was written"

  say "the same client from the checkout's directory and from one file, each said to be unchecked"
  expect 0 "aws/kinesis: up to date, 7 files unchanged" generator add kinesis --project "$work/app" --no-check --models "$models"
  grep -q -F "was not checked against the catalog" "$work/said" || fail "a model from --models was not said to be unchecked"
  expect 0 "aws/kinesis: up to date, 7 files unchanged" generator add --project "$work/app" --no-check --model "$kinesis"
  grep -q -F "$kinesis was not checked against the catalog" "$work/said" || fail "a model from --model was not said to be unchecked"

  say "a directory outside the project: written, and said not to be checked"
  expect 0 "is outside the project, which does not compile it there: \`blood check\` was not run" \
    generator add --project "$work/app" --model "$kinesis" --out "$work/outside/kinesis"
  [ -f "$work/outside/kinesis/service.blood" ] || fail "nothing was written outside the project"
  ! grep -q -F "ok: check" "$work/said" || fail "a client outside the project was said to be checked"
else
  say "left out without MODELS_DIR: the refusals of a changed download, of another service's model and of a hostile one, the unchecked models, a directory outside the project"
fi

cat >main.blood <<'BLOOD'
namespace app

priv fn streams() -> u64 needs { app.aws.kinesis.Kinesis } fails { aws.Error } {
    let page = app.aws.kinesis.Kinesis.list_streams(app.aws.kinesis.ListStreamsInput {})?
    page.stream_names.len()
}

pub fn main() -> u8 needs { std.sys.Host } {
    try {
        let config = aws.Config.from_env()?
        provide {
            aws.crt.Native,
            aws.crt.Live(aws.crt.Options.from_env()),
            aws.Call.Live(config),
            app.aws.kinesis.Kinesis.Live,
        } {
            let count = streams()?
            std.sys.Stdio.write_out("${count} streams\n") ?? ()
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
blood build app.main -o "$work/app.bin"

say "run: as far as the connection, to a port nothing listens on"
unset AWS_SESSION_TOKEN AWS_USE_FIPS_ENDPOINT AWS_USE_DUALSTACK_ENDPOINT
set +e
out=$(AWS_REGION=us-east-1 AWS_ENDPOINT_URL=http://127.0.0.1:1 \
  AWS_ACCESS_KEY_ID=AKIDADDCLIENTCHECK AWS_SECRET_ACCESS_KEY=not-a-secret \
  NO_PROXY=127.0.0.1 no_proxy=127.0.0.1 \
  "$work/app.bin" 2>&1)
code=$?
set -e
printf '%s\n' "$out"
if [ "$code" -ne 1 ] || ! printf '%s' "$out" | grep -q "ConnectionError"; then
  fail "expected exit 1 with a ConnectionError, got exit $code"
fi

say "in the clone itself: the client is a package of the workspace"
expect 0 "aws.kms: service Kms" generator add kms "$@"
grep -q -F "aws/kms: 7 files written" "$work/said" || fail "the run did not say what it wrote"
grep -q '^    name: "aws.kms"$' "$work/repo/aws/kms/package.blood" || fail "the client is not the package aws.kms"
grep -q '^namespace aws\.kms$' "$work/repo/aws/kms/service.blood" || fail "the client is not the namespace aws.kms"
# A checked-in package comes out as it is checked in.
expect 0 "aws/sqs: up to date, 7 files unchanged" generator add sqs --no-check "$@"

say "ok: a client that is not checked in is generated into a project of its own, which checks, builds and runs"
