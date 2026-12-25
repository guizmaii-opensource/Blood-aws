#!/bin/sh
# Type-checks a workspace written by `scripts/generate.sh --all`:
#
#     scripts/check-clients.sh OUT_DIR          # every package
#     scripts/check-clients.sh OUT_DIR 2/8      # the second of eight shards
#
# Shard K/N is every Nth package in name order, starting at the Kth, type-checked together
# with the runtime. CI checks the shards in parallel jobs. The script rewrites
# OUT_DIR/workspace.blood to name the packages it checks. A workspace or a shard without a
# package is an error: nothing would have been checked.
set -eu

usage() {
    echo "usage: scripts/check-clients.sh OUT_DIR [SHARD/SHARDS]" >&2
    exit 2
}

[ "$#" -eq 1 ] || [ "$#" -eq 2 ] || usage
out=$1
shard=${2:-1/1}
case $shard in
    */*) ;;
    *) usage ;;
esac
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
# The pin is the one `generate.sh --all` gave the workspace: the Blood of the repository the
# packages were generated from.
blood_version=$(sed -n 's/.*toolchain: *"\([0-9][0-9.]*\)".*/\1/p' "$out/workspace.blood")
if [ -z "$blood_version" ]; then
    echo "check-clients.sh: $out/workspace.blood pins no toolchain: generate it again" >&2
    exit 1
fi
printf 'Workspace { members: [%s], toolchain: "%s" }\n' "$members" "$blood_version" > "$out/workspace.blood"

if [ "$picked" -eq 0 ]; then
    echo "check-clients.sh: shard $k/$n of the $seen packages in $out holds none" >&2
    exit 1
fi
echo "== type-checking $picked of $seen packages in $out (shard $k/$n)"
(cd "$out" && blood check)
