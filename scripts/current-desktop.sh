#!/usr/bin/env bash
# Share the desktop session of the terminal that starts this script.
set -euo pipefail
umask 077
root=$(cd "$(dirname "$0")/.." && pwd)
if [[ -f /.flatpak-info ]]; then
    exec flatpak-spawn --host "$root/scripts/current-desktop.sh" "$@"
fi
server="$root/build-host/qilanterdp"
if [[ ${1:-} == --help ]]; then exec "$server" --help; fi
if [[ $EUID == 0 ]]; then echo "Run as your desktop user." >&2; exit 1; fi
if [[ ${XDG_SESSION_TYPE:-} == wayland || ( -n ${WAYLAND_DISPLAY:-} && ${XDG_SESSION_TYPE:-} != x11 ) ]]; then
    socket=${WAYLAND_DISPLAY:-wayland-0}
    [[ $socket == /* ]] || socket="${XDG_RUNTIME_DIR:?Missing Wayland runtime directory}/$socket"
    [[ -S $socket && -O $socket ]] || { echo "No local Wayland session at $socket" >&2; exit 1; }
    if ! command -v wl-copy >/dev/null || ! command -v wl-paste >/dev/null; then
        echo "ERROR: Install wl-clipboard (wl-copy and wl-paste) to share Wayland sessions." >&2
        exit 1
    fi
    export XDG_SESSION_TYPE=wayland
    echo "Wayland sharing starts after PAM login. Approve locally if prompted."
elif [[ ${XDG_SESSION_TYPE:-x11} == x11 && ${DISPLAY:-} =~ ^:[0-9]+(\.[0-9]+)?$ ]]; then
    xdpyinfo >/dev/null
    export XDG_SESSION_TYPE=x11
    echo "Sharing current X11 display $DISPLAY after PAM authentication."
else
    echo "Run from a terminal in your own Wayland or X11 desktop session." >&2
    exit 1
fi
for option in "$@"; do
    if [[ $option == --prepare-share ]]; then exec "$server" "$@"; fi
done
dir=$(mktemp -d "${XDG_RUNTIME_DIR:-/tmp}/qilante-share.XXXXXXXX")
cleanup() {
    trap - EXIT INT TERM
    if [[ -n ${pid:-} ]]; then kill "$pid" 2>/dev/null || true; wait "$pid" || true; fi
    rm -rf "$dir"
}
trap cleanup EXIT
trap 'exit 130' INT TERM
mkdir "$dir/pam.d"
cp "$root/scripts/qilanterdp.pam" "$dir/pam.d/qilanterdp"
for policy in system-remote-login system-login system-auth other; do
    [[ -r /etc/pam.d/$policy ]] || { echo "Missing PAM policy $policy" >&2; exit 1; }
    ln -s "/etc/pam.d/$policy" "$dir/pam.d/$policy"
done
export QILANTE_SHARE_RUNTIME="$dir"
echo "Local and remote users see the same desktop."
"$server" --current-desktop --pam "$@" &
pid=$!
wait "$pid"
