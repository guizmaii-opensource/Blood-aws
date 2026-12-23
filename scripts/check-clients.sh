#!/bin/sh
# Type-checks a workspace written by `scripts/generate.sh --all`:
#
#     scripts/check-clients.sh OUT_DIR          # every package
#     scripts/check-clients.sh OUT_DIR 2/8      # the second of eight shards
#
# Shard K/N is every Nth package in name order, starting at the Kth, type-checked together
# with the runtime. CI checks the shards in parallel jobs. The script rewrites
# OUT_DIR/workspace.blood to name the packages it checks.
set -eu

usage() {
    echo "usage: scripts/check-clients.sh OUT_DIR [SHARD/SHARDS]" >&2
    exit 2
}

[ "$#" -eq 1 ] || [ "$#" -eq 2 ] || usage
out=$1
shard=${2:-1/1}
k=${shard%/*}
n=${shard#*/}
case "$k$n" in
    *[!0-9]* | '') usage ;;
esac
[ "$k" -ge 1 ] && [ "$k" -le "$n" ] || usage
[ -d "$out/aws" ] || { echo "check-clients.sh: no generated workspace at $out" >&2; exit 2; }

PATH="$HOME/.blood/bin:$PATH"
LC_ALL=C
export PATH LC_ALL

members='"aws"'
seen=0
picked=0
for dir in "$out"/aws/*/; do
    [ -f "${dir}package.blood" ] || continue
    if [ $((seen % n)) -eq $((k - 1)) ]; then
        members="$members, \"aws/$(basename "$dir")\""
        picked=$((picked + 1))
    fi
    seen=$((seen + 1))
done
printf 'Workspace { members: [%s] }\n' "$members" > "$out/workspace.blood"

echo "== type-checking $picked of $seen packages in $out (shard $k/$n)"
(cd "$out" && blood check)
