#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")/.."
dir=$(mktemp -d)
cleanup() {
    if [[ -n ${pid:-} ]]; then kill "$pid" || true; wait "$pid" || true; fi
    rm -rf "$dir"
}
trap cleanup EXIT
bash scripts/generate-self-signed-cert.sh "$dir" 2>/dev/null
QILANTE_DESKTOP=openbox scripts/virtual-desktop.sh --control --bitmap16 --username test --password secret --port 43389 \
    --cert "$dir/server.crt" --key "$dir/server.key" &
pid=$!
sleep 2
kill -0 "$pid"
build-host/loopback-client secret 4 bitmap16
build-host/loopback-client secret 3 bitmap16
