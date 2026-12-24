#!/bin/sh
# Fetches AWS's Smithy models (https://github.com/aws/api-models-aws) at the commit the
# checked-in service packages were generated from:
#
#     scripts/fetch-models.sh DIR [SERVICE...]
#
# The models land in DIR/models, which is the MODELS_DIR scripts/generate.sh takes. With
# SERVICEs (directories of models/: sqs, dynamodb) only those are checked out, and without
# any, all of them: also in a DIR that held only some before. Running it again with the same
# arguments does nothing.
#
# MODELS_COMMIT picks another commit, to try newer models: regenerate, look at the diff,
# and when it is good, change COMMIT below in the same change.
set -eu

COMMIT=b62fee37db08daa9e8155b8217b59c755bf40ea0
REPO=https://github.com/aws/api-models-aws

[ "$#" -ge 1 ] || { echo "usage: scripts/fetch-models.sh DIR [SERVICE...]" >&2; exit 2; }
dir=$1
shift
commit=${MODELS_COMMIT:-$COMMIT}

if [ ! -d "$dir/.git" ]; then
    mkdir -p "$dir"
    git -C "$dir" init -q
    git -C "$dir" remote add origin "$REPO"
fi
narrowed=$(git -C "$dir" config --get core.sparseCheckout || true)
if [ "$#" -gt 0 ]; then
    paths=
    for service in "$@"; do paths="$paths models/$service"; done
    # $paths is a list of directories, split on purpose.
    # shellcheck disable=SC2086
    git -C "$dir" sparse-checkout set $paths
fi
if [ "$(git -C "$dir" rev-parse -q --verify HEAD 2>/dev/null || true)" != "$commit" ]; then
    git -C "$dir" fetch -q --depth 1 --filter=blob:none origin "$commit"
    git -C "$dir" -c advice.detachedHead=false checkout -q FETCH_HEAD
elif [ "$#" -gt 0 ]; then
    # The commit is there already; a longer SERVICE list may still need its files.
    git -C "$dir" -c advice.detachedHead=false checkout -q HEAD
fi
if [ "$#" -gt 0 ]; then
    echo "AWS API models at ${commit} in $dir/models (only: $*)"
else
    # An earlier run may have kept the checkout to some services; this one asks for all.
    if [ "$narrowed" = true ]; then git -C "$dir" sparse-checkout disable; fi
    echo "AWS API models at ${commit} in $dir/models"
fi
