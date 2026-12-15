#!/usr/bin/env bash
set -euo pipefail

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
root=$(cd "$here/../../.." && pwd)
ex="$root/chapters/11-nat-gateway/exercises/02_tcp_conntrack"
id="11-nat-gateway/02_tcp_conntrack"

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
cp "$ex/src/conntrack.c" "$backup/conntrack.c"

restore() {
    if [[ "$keep" -eq 0 ]]; then
        cp "$backup/conntrack.c" "$ex/src/conntrack.c"
    fi
    rm -rf "$backup"
}
trap restore EXIT

overlay() {
    cp "$here/src/conntrack.c" "$ex/src/conntrack.c"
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
  docker exec <sw> sh -c 'grep -E "\"ev\":\"ct_(lookup|create|state|expire|destroy)\"" /tmp/trace.jsonl'
  docker exec <sw> tcpdump -r /tmp/eth3.pcap -nn "tcp and port 8080"
  docker exec <h1> python3 -c 'import socket; s=socket.socket(); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1); s.bind(("0.0.0.0",42000)); s.settimeout(4); s.connect(("203.0.113.10",8080)); s.sendall(b"hello"); print(s.recv(4096)); s.close()'

Restore the skeleton:
  git -C $root checkout -- $ex/src/conntrack.c
EOF
    exit 0
fi

echo "== reference solution =="
run_clablings test "$id" --root "$root"
