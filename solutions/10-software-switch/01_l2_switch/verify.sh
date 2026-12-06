#!/usr/bin/env bash
set -euo pipefail

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
root=$(cd "$here/../../.." && pwd)
ex="$root/chapters/10-software-switch/exercises/01_l2_switch"
id="10-software-switch/01_l2_switch"

usage() {
    cat <<'EOF'
usage: ./verify.sh [--negative|--keep|--lint-only]

  (default)    lint, overlay the reference solution, run clablings test, restore
  --negative   run the skeleton first (must fail), then the solution (must pass)
  --keep       overlay the solution, skip the test, print commands for a manual run
  --lint-only  only run clablings lint
EOF
}

mode=default
keep=0
for arg in "$@"; do
    case "$arg" in
        --lint-only) mode=lint ;;
        --negative) mode=negative ;;
        --keep) keep=1 ;;
        -h|--help) usage; exit 0 ;;
        *) echo "verify.sh: unknown argument: $arg" >&2; usage >&2; exit 2 ;;
    esac
done

if [[ "$keep" -eq 1 && "$mode" == "negative" ]]; then
    echo "verify.sh: --keep and --negative are mutually exclusive" >&2
    exit 2
fi

if [[ -n "${CLABLINGS_BIN:-}" ]]; then
    bin=$CLABLINGS_BIN
elif bin=$(command -v clablings 2>/dev/null); then
    :
else
    echo "verify.sh: clablings not found; set CLABLINGS_BIN or put it on PATH" >&2
    exit 1
fi
case "$bin" in
    /*) ;;
    *) bin="$(pwd)/$bin" ;;
esac

if [[ "$(id -u)" -eq 0 ]]; then
    run_clablings() { "$bin" "$@"; }
else
    run_clablings() { sudo "$bin" "$@"; }
fi

"$bin" lint --root "$root"

if [[ "$mode" == "lint" ]]; then
    exit 0
fi

backup=$(mktemp -d)
cp "$ex/src/br_fdb.c" "$backup/br_fdb.c"
cp "$ex/src/br_forward.c" "$backup/br_forward.c"

restore() {
    if [[ "$keep" -eq 0 ]]; then
        cp "$backup/br_fdb.c" "$ex/src/br_fdb.c"
        cp "$backup/br_forward.c" "$ex/src/br_forward.c"
    fi
    rm -rf "$backup"
}
trap restore EXIT

overlay() {
    cp "$here/src/br_fdb.c" "$ex/src/br_fdb.c"
    cp "$here/src/br_forward.c" "$ex/src/br_forward.c"
}

if [[ "$mode" == "negative" ]]; then
    echo "== skeleton (expected to fail) =="
    if run_clablings test "$id" --root "$root"; then
        echo "verify.sh: skeleton unexpectedly passed" >&2
        exit 1
    fi
fi

overlay

if [[ "$keep" -eq 1 ]]; then
    cat <<EOF
Solution copied into $ex/src.

Run it interactively:
  $([[ "$(id -u)" -eq 0 ]] && echo "$bin" || echo "$bin --sudo") run $id --root $root

Then, in another terminal:
  docker ps --filter label=clab-node-name=sw2 --format '{{.Names}}'
  docker exec <sw2> cat /tmp/l2-switch.log
  docker exec <h1> ip neigh flush all
  docker exec <h1> ping -c 3 10.0.10.3
  docker exec <sw2> tcpdump -i eth4 -e -nn
  docker exec <sw2> tcpdump -i eth3 -e -nn

Restore the skeleton:
  git -C $root checkout -- chapters/10-software-switch/exercises/01_l2_switch/src
EOF
    exit 0
fi

echo "== reference solution =="
run_clablings test "$id" --root "$root"
