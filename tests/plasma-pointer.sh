#!/usr/bin/env bash
set -euo pipefail
ulimit -c 0
if [[ "${1-}" != "--isolated" ]]; then
  exec dbus-run-session -- bash "$0" --isolated "$@"
fi
cd "$(dirname "$0")/.."

TMPDIR=$(mktemp -d)
KWIN_PID=""

cleanup() {
    [[ -n "$KWIN_PID" ]] && kill "$KWIN_PID" 2>/dev/null || true
    if [[ -n "$KWIN_PID" ]]; then wait "$KWIN_PID" || true; fi
    rm -rf "$TMPDIR"
}
trap cleanup EXIT

unset DISPLAY WAYLAND_SOCKET WAYLAND_DISPLAY

export PIPEWIRE_RUNTIME_DIR="${PIPEWIRE_RUNTIME_DIR:-$XDG_RUNTIME_DIR}"
export XDG_RUNTIME_DIR="$TMPDIR/run"
export XDG_CONFIG_HOME="$TMPDIR/config"
export XDG_CACHE_HOME="$TMPDIR/cache"
mkdir -m 700 -p "$XDG_RUNTIME_DIR" "$XDG_CONFIG_HOME" "$XDG_CACHE_HOME"

g++ -std=c++20 -Isrc \
    tests/plasma-pointer.cpp \
    build-host/CMakeFiles/qilanterdp.dir/src/plasma.cpp.o \
    build-host/CMakeFiles/qilanterdp.dir/src/capture.cpp.o build-host/CMakeFiles/qilanterdp.dir/*.c.o \
    $(pkg-config --libs --cflags sdl2 wayland-client xkbcommon freerdp3 winpr3 gstreamer-app-1.0 gstreamer-video-1.0 gio-2.0 libpipewire-0.3 xfixes x11) \
    -o "$TMPDIR/test-runner"

kwin_wayland --virtual --width 800 --height 600 --socket wayland-qilante &
KWIN_PID=$!
export QILANTE_KWIN_PID=$KWIN_PID

SOCKET_PATH="$XDG_RUNTIME_DIR/wayland-qilante"
for i in $(seq 1 50); do
    [[ -S "$SOCKET_PATH" ]] && break
    sleep 0.1
done

if [[ ! -S "$SOCKET_PATH" ]]; then
    echo "kwin_wayland socket never appeared" >&2
    exit 1
fi

export WAYLAND_DISPLAY=wayland-qilante

timeout 10 "$TMPDIR/test-runner"
