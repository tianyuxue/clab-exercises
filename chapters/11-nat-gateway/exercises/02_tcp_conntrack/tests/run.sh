#!/usr/bin/env sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/.." && pwd)
out=$(mktemp)
trap 'rm -f "$out" "$out.bin"' EXIT
cc -I"$root/src" "$here/conntrack_test.c" "$root/src/nat_port.c" "$root/src/ct_table.c" "$root/src/conntrack.c" "$root/src/trace.c" -o "$out.bin"
"$out.bin"
