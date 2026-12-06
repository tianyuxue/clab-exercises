#!/usr/bin/env sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/.." && pwd)
out=$(mktemp)
trap 'rm -f "$out" "$out.bin"' EXIT
cc -I"$root/src" "$here/trace_test.c" "$root/src/trace.c" -o "$out.bin"
"$out.bin" "$out"
test "$(wc -l < "$out")" -eq 2
jq -e 'select(.ev=="rx" and .port=="eth1" and .vid==10 and .tagged==false)' "$out" >/dev/null
jq -e 'select(.ev=="drop" and .reason=="vlan_not_member")' "$out" >/dev/null
seqs=$(jq -s 'map(.seq) | . == [1,2]' "$out")
test "$seqs" = "true"
echo "trace test ok"
