#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")/.."
dir=$(mktemp -d)
cleanup() {
    if [[ -n ${probe:-} ]]; then kill "$probe" 2>/dev/null || true; fi
    if [[ -n ${pid:-} ]]; then kill "$pid" || true; wait "$pid" || true; fi
    rm -rf "$dir"
}
trap cleanup EXIT
bash scripts/generate-self-signed-cert.sh "$dir" 2>/dev/null
export PIPEWIRE_RUNTIME_DIR="${PIPEWIRE_RUNTIME_DIR:-$XDG_RUNTIME_DIR}"
export XDG_CONFIG_HOME="$dir/config" XDG_CACHE_HOME="$dir/cache" XDG_RUNTIME_DIR="$dir"
QILANTE_DESKTOP=plasma scripts/virtual-desktop.sh --control --bitmap16 --username test --password secret --port 43389 \
    --cert "$dir/server.crt" --key "$dir/server.key" &
pid=$!
sleep 7
kill -0 "$pid"
sockets=("$dir"/qilante.*/wayland-qilante)
[[ -S ${sockets[0]} ]]
NO_AT_BRIDGE=1 WAYLAND_DISPLAY="${sockets[0]}" GDK_BACKEND=wayland dbus-run-session -- python3 tests/input-window.py &
probe=$!
for ((i=0;i<60;i++)); do
    [[ -f $dir/input-ready ]] && break
    kill -0 "$probe"
    sleep .1
done
[[ -f $dir/input-ready ]] || { echo "Test window did not receive focus" >&2; exit 1; }
sleep .5
build-host/loopback-client secret 8 bitmap16
build-host/loopback-client secret 7 bitmap16
wait "$probe"
unset probe
