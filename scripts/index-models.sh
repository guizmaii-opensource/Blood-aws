#!/bin/sh
# Writes codegen/index.blood, the catalog the generator's `add` and `list` read: for each
# service of AWS's models repository its directory, API version, sdkId, title, service shape,
# the names its model has for it elsewhere (endpoint prefix, signing name, ARN namespace),
# and the size and SHA-256 of its model file, with the commit all of that holds for.
#
#     scripts/fetch-models.sh DIR          # every service, at the pinned commit
#     scripts/index-models.sh DIR/models
#
# Run it when COMMIT changes in scripts/fetch-models.sh, in the same change: `add` fetches a
# model at the commit the catalog names and checks it against the catalog's SHA-256.
# scripts/check-add-client.sh fails while the two disagree.
#
# MODELS_DIR has to be a whole checkout at that commit: this script asks Git, and refuses a
# checkout of another commit, one narrowed to some services, and one with changed files.
# MODELS_COMMIT names another commit, as it does for scripts/fetch-models.sh.
set -eu

[ "$#" -eq 1 ] || { echo "usage: scripts/index-models.sh MODELS_DIR" >&2; exit 2; }
models=$1
root=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd -P)
PATH="$HOME/.blood/bin:$PATH"
export PATH

pinned=$(sed -n 's/^COMMIT=\([0-9a-f]\{40\}\)$/\1/p' "$root/scripts/fetch-models.sh")
if [ -z "$pinned" ]; then
    echo "index-models.sh: scripts/fetch-models.sh pins no commit" >&2
    exit 1
fi
commit=${MODELS_COMMIT:-$pinned}

if [ ! -d "$models" ]; then
    echo "index-models.sh: no models directory at $models" >&2
    exit 2
fi
head=$(git -C "$models" rev-parse -q --verify HEAD 2>/dev/null || true)
if [ "$head" != "$commit" ]; then
    echo "index-models.sh: $models is at commit ${head:-none}, not at $commit:" \
        "run scripts/fetch-models.sh first" >&2
    exit 1
fi
# A checkout narrowed to some services (scripts/fetch-models.sh DIR SERVICE...) lacks the rest.
tracked=$(git -C "$models" ls-tree -d --name-only HEAD ./ | sort)
present=$(cd "$models" && for dir in */; do printf '%s\n' "${dir%/}"; done | sort)
if [ "$tracked" != "$present" ]; then
    echo "index-models.sh: $models does not hold every service of commit $commit; the catalog" \
        "needs all: run scripts/fetch-models.sh without a service" >&2
    exit 1
fi
if [ -n "$(git -C "$models" status --porcelain -- .)" ]; then
    echo "index-models.sh: $models has files that differ from commit $commit" >&2
    exit 1
fi

blood_version=$(sed -n 's/.*toolchain: *"\([0-9][0-9.]*\)".*/\1/p' "$root/workspace.blood")
if [ -z "$blood_version" ]; then
    echo "index-models.sh: workspace.blood pins no toolchain" >&2
    exit 1
fi

work=$(mktemp -d "${TMPDIR:-/tmp}/aws-index.XXXXXX")
trap 'rm -rf "$work"' EXIT
trap 'exit 1' HUP INT QUIT PIPE TERM

# The generator is built from a copy of its sources, as scripts/generate.sh builds it.
mkdir -p "$work/ws/codegen" "$work/ws/aws"
printf 'Workspace { members: ["aws", "codegen"], toolchain: "%s" }\n' "$blood_version" > "$work/ws/workspace.blood"
for file in "$root"/codegen/*.blood "$root"/aws/*.blood; do
    case $file in
        *_tests.blood) ;;
        *) cp "$file" "$work/ws/$(basename "$(dirname "$file")")/" ;;
    esac
done
(cd "$work/ws" && blood build aws.codegen.main --release -o "$work/aws-codegen" > /dev/null)

"$work/aws-codegen" index "$models" "$commit" > "$work/index.blood"
if cmp -s "$work/index.blood" "$root/codegen/index.blood"; then
    echo "codegen/index.blood is up to date: $(grep -c '^    "' "$work/index.blood") services at $commit"
else
    cp "$work/index.blood" "$root/codegen/index.blood"
    echo "codegen/index.blood written: $(grep -c '^    "' "$work/index.blood") services at $commit"
fi
