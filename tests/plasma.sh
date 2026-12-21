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
export XDG_CONFIG_HOME="$dir/config" XDG_CACHE_HOME="$dir/cache"
QILANTE_DESKTOP=plasma scripts/virtual-desktop.sh --control --bitmap16 --username test --password secret --port 43389 \
    --cert "$dir/server.crt" --key "$dir/server.key" &
pid=$!
sleep 6
kill -0 "$pid"
QILANTE_CHECK_CURSOR=1 build-host/loopback-client secret 5 bitmap16
build-host/loopback-client secret 6 bitmap16
