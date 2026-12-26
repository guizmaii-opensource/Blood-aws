#!/bin/sh
# Generates AWS service packages from their Smithy models.
#
#     scripts/generate.sh MODELS_DIR
#         Regenerates the service packages checked into this workspace, then type-checks it.
#         To add a service, add a `generate` line to the list near the end of this file;
#         `workspace.blood` picks up every package under aws/ by itself.
#
#     scripts/generate.sh --all [--no-check] MODELS_DIR OUT_DIR
#         Generates every service the generator supports into a scratch workspace at OUT_DIR,
#         next to a copy of the runtime, and type-checks the lot. This is how far the
#         generator and the runtime carry today; the check takes a few minutes. With
#         --no-check the workspace is only written: scripts/check-clients.sh type-checks it
#         later, whole or one shard at a time. OUT_DIR/report.tsv says what became of each
#         model, one line each: `generated` or `refused`, the model's directory, and the
#         generator's summary of the package or its reason for refusing. A model the
#         generator refuses is counted and the run goes on; anything else that goes wrong
#         with one, a crash or a file that cannot be written, stops the run.
#         OUT_DIR is new, empty, or what an earlier run of this wrote: its packages are then
#         removed first, so that none stays from a service no longer generated.
#
# MODELS_DIR is the `models` directory of a checkout of https://github.com/aws/api-models-aws,
# laid out as <service>/service/<version>/<service>-<version>.json. scripts/fetch-models.sh
# fetches the commit the checked-in packages were generated from. With --all, a directory of
# MODELS_DIR without a model laid out that way stops the run: a service that is silently left
# out would be missing from the report too.
set -eu

usage() {
    echo "usage: scripts/generate.sh MODELS_DIR" >&2
    echo "       scripts/generate.sh --all [--no-check] MODELS_DIR OUT_DIR" >&2
    exit 2
}

all=no
check=yes
if [ "${1:-}" = "--all" ]; then
    all=yes
    shift
    if [ "${1:-}" = "--no-check" ]; then
        check=no
        shift
    fi
    [ "$#" -eq 2 ] || usage
    out=$2
else
    [ "$#" -eq 1 ] || usage
fi
models=$1
root=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd -P)
PATH="$HOME/.blood/bin:$PATH"
export PATH

# The scratch workspaces below pin the Blood this repository pins. Without a pin they would be
# built by whichever Blood is this machine's default.
blood_version=$(sed -n 's/.*toolchain: *"\([0-9][0-9.]*\)".*/\1/p' "$root/workspace.blood")
if [ -z "$blood_version" ]; then
    echo "generate.sh: workspace.blood pins no toolchain" >&2
    exit 1
fi

if [ ! -d "$models" ]; then
    echo "generate.sh: no models directory at $models" >&2
    exit 2
fi
# Only a directory this script wrote is emptied: it holds a report and a workspace.
if [ "$all" = yes ] && [ -d "$out" ] && [ -n "$(ls -A "$out")" ]; then
    if [ ! -f "$out/report.tsv" ] || [ ! -f "$out/workspace.blood" ]; then
        echo "generate.sh: $out is not empty, and no earlier run of this script wrote it" >&2
        exit 2
    fi
    rm -rf "$out/aws" "$out/report.tsv"
fi

work=$(mktemp -d "${TMPDIR:-/tmp}/aws-codegen.XXXXXX")
trap 'rm -rf "$work"' EXIT
trap 'exit 1' HUP INT QUIT PIPE TERM

# The generator is built from a copy of its sources in a workspace of its own, so that it
# builds whatever state the generated packages are in: Blood refuses a whole workspace over
# one file that does not parse, and the generator's own tests depend on the generated
# packages.
# The runtime is copied with it: the generator reads the paths of the waiters with the
# runtime's JMESPath.
mkdir -p "$work/ws/codegen" "$work/ws/aws"
printf 'Workspace { members: ["aws", "codegen"], toolchain: "%s" }\n' "$blood_version" > "$work/ws/workspace.blood"
for file in "$root"/codegen/*.blood "$root"/aws/*.blood; do
    case $file in
        *_tests.blood) ;;
        *) cp "$file" "$work/ws/$(basename "$(dirname "$file")")/" ;;
    esac
done
(cd "$work/ws" && blood build aws.codegen.main --release -o "$work/aws-codegen" > /dev/null)

# The newest version of the model of SERVICE, a directory of MODELS_DIR; empty if it has none.
newest_model() {
    found=
    for candidate in "$models/$1"/service/*/"$1"-*.json; do
        if [ -f "$candidate" ]; then found=$candidate; fi
    done
    printf '%s' "$found"
}

# generate SERVICE OUT: OUT is the directory of the service's package in this workspace.
generate() {
    model=$(newest_model "$1")
    if [ -z "$model" ]; then
        echo "generate.sh: no model for $1 under $models/$1/service" >&2
        exit 1
    fi
    "$work/aws-codegen" "$model" "$root/$2"
}

if [ "$all" = yes ]; then
    mkdir -p "$out/aws"
    printf 'Workspace { members: ["aws", "aws/*"], toolchain: "%s" }\n' "$blood_version" > "$out/workspace.blood"
    for file in "$root"/aws/*.blood; do
        case $file in
            *_tests.blood) ;;
            *) cp "$file" "$out/aws/" ;;
        esac
    done
    generated=0
    : > "$work/refused"
    : > "$out/report.tsv"
    for dir in "$models"/*/; do
        service=$(basename "$dir")
        model=$(newest_model "$service")
        if [ -z "$model" ]; then
            # Not a service laid out as this script knows them: the report would lack it.
            echo "generate.sh: no model at $models/$service/service/<version>/$service-<version>.json" >&2
            exit 1
        fi
        package=$(printf '%s' "$service" | tr -d '-')
        status=0
        "$work/aws-codegen" "$model" "$out/aws/$package" > "$work/line" 2> "$work/reason" || status=$?
        if [ "$status" -eq 0 ]; then
            generated=$((generated + 1))
            cat "$work/line"
            printf 'generated\t%s\t%s\n' "$service" "$(tr '\n' ' ' < "$work/line" | sed 's/ *$//')" >> "$out/report.tsv"
        elif [ "$status" -eq 3 ]; then
            # The generator's status for a model it refuses.
            cat "$work/reason" >> "$work/refused"
            printf 'refused\t%s\t%s\n' "$service" "$(sed -e 's/^aws\.codegen: .*\.json: //' "$work/reason" | tr '\n' ' ' | sed 's/ *$//')" >> "$out/report.tsv"
        else
            echo "generate.sh: the generator failed on $model (status $status):" >&2
            cat "$work/reason" >&2
            exit 1
        fi
    done
    echo "== generated $generated services into $out; not generated, by reason:"
    sed -e 's/^aws\.codegen: .*\.json: //' -e 's/service `[^`]*` //' "$work/refused" | sort | uniq -c | sort -rn
    if [ "$check" = yes ]; then sh "$root/scripts/check-clients.sh" "$out"; fi
    exit
fi

generate sqs aws/sqs
generate dynamodb aws/dynamodb
generate scheduler aws/scheduler
generate lambda aws/lambda
generate s3 aws/s3
generate s3-control aws/s3control
generate sts aws/sts
generate iam aws/iam
generate sns aws/sns
generate ec2 aws/ec2
generate eventbridgev2 aws/eventbridgev2
generate bedrock-runtime aws/bedrockruntime

# The generated packages must type-check together with the runtime.
(cd "$root" && blood check)
