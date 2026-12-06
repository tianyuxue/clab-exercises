#!/usr/bin/env bash
set -euo pipefail

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
root=$(cd "$here/../../.." && pwd)
ex="$root/chapters/10-software-switch/exercises/02_l3_switch"
id="10-software-switch/02_l3_switch"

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
cp "$ex/src/br_l3.c" "$backup/br_l3.c"

restore() {
    if [[ "$keep" -eq 0 ]]; then
        cp "$backup/br_l3.c" "$ex/src/br_l3.c"
    fi
    rm -rf "$backup"
}
trap restore EXIT

overlay() {
    cp "$here/src/br_l3.c" "$ex/src/br_l3.c"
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
  docker ps --filter label=clab-node-name=sw --format '{{.Names}}'
  docker exec <h1> ip neigh flush all
  docker exec <h1> ping -c 5 10.0.20.1
  docker exec <sw> tcpdump -i eth3 -e -vv -nn

Restore the skeleton:
  git -C $root checkout -- $ex/src
EOF
    exit 0
fi

echo "== reference solution =="
run_clablings test "$id" --root "$root"
