#!/usr/bin/env bash
# Real FreeRDP decoder against isolated Plasma with a disposable PAM policy.
set -euo pipefail
cd "$(dirname "$0")/.."
dir=$(mktemp -d)
unset QILANTE_LOG_FILE
cleanup() {
    for pid in "${client:-}" "${server:-}" "${xpid:-}"; do
        if [[ -n $pid ]]; then kill "$pid" 2>/dev/null || true; wait "$pid" 2>/dev/null || true; fi
    done
    rm -rf "$dir"
}
trap cleanup EXIT
source tests/desktop-fixture.sh
cp scripts/virtual-desktop.sh scripts/resize-plasma.py scripts/seed-plasma.sh "$dir/scripts/"
export PIPEWIRE_RUNTIME_DIR="${PIPEWIRE_RUNTIME_DIR:-$XDG_RUNTIME_DIR}"
export XDG_CONFIG_HOME="$dir/config" XDG_CACHE_HOME="$dir/cache" XDG_RUNTIME_DIR="$dir"
export XAUTHORITY="$dir/authority"
unset DISPLAY WAYLAND_DISPLAY
touch "$XAUTHORITY"
cookie=$(mcookie)
xauth -q add :0 . "$cookie"
xvfb=$(command -v Xvfb || echo "$PWD/.deps/xvfb/usr/bin/Xvfb")
size=1280x720
if [[ ${1:-} == fullscreen ]]; then size=5120x1440; fi
"$xvfb" -displayfd 3 -screen 0 "${size}x24" -auth "$XAUTHORITY" -nolisten tcp -noreset 3>"$dir/display" &
xpid=$!
for ((i=0;i<100;i++)); do [[ -s $dir/display ]] && break; sleep .05; done
read -r number <"$dir/display"
[[ $number =~ ^[0-9]+$ ]]
export DISPLAY=":$number"
xauth -q add "$DISPLAY" . "$cookie"
if [[ ${1:-} == resize || ${1:-} == fullscreen ]]; then export QT_QUICK_BACKEND=software; fi
"$dir/scripts/virtual-desktop.sh" --pam --control --nvenc --verbose --port 43394 \
    --cert "$dir/server.crt" --key "$dir/server.key" >"$dir/server.log" 2>&1 &
server=$!
sleep .6
pass=fixture
display_args=(/f)
if [[ ${1:-} == resize ]]; then
    display_args=(+dynamic-resolution)
    pass=""
elif [[ ${1:-} == prompt || ${1:-} == fullscreen ]]; then pass=""; fi
xfreerdp3 /v:127.0.0.1:43394 /u:"$(id -un)" /p:"$pass" /sec:tls /cert:ignore /size:"$size" /gfx:AVC420 /bpp:32 "${display_args[@]}" -clipboard >"$dir/client.log" 2>&1 &
client=$!
if [[ -z $pass ]]; then
    for ((i=0;i<60;i++)); do grep -q 'Sign-in screen sent' "$dir/server.log" && break; sleep .1; done
    if ! grep -q 'Sign-in screen sent' "$dir/server.log"; then
        tail -n 10 "$dir/"*.log
        exit 1
    fi
    win=$(timeout 5 xdotool search --sync --onlyvisible --limit 1 --pid "$client")
    xdotool windowfocus --sync "$win"
    if [[ ${1:-} == resize ]]; then
        xdotool windowsize "$win" 1120 680
        for ((i=0;i<80;i++)); do grep -q 'sign-in: queued desktop size 1120x680' "$dir/server.log" && break; sleep .1; done
        grep -q 'sign-in: queued desktop size 1120x680' "$dir/server.log" || { tail -n 30 "$dir/"*.log; exit 1; }
    fi
    grep -q 'activation: sign-in panel 1280x720' "$dir/server.log"
    sleep .4
    xdotool type fixture
    xdotool key Return
fi
sleep 5
if ! kill -0 "$client" || ! grep -q 'NVENC active' "$dir/server.log"; then
    tail -n 20 "$dir/"*.log
    exit 1
fi
if [[ ${1:-} == resize ]]; then
    for size in 5120x1440 1024x640; do
        xdotool windowsize "$win" "${size%x*}" "${size#*x}"
        for ((i=0;i<100;i++)); do
            grep -q "Capture $size -> RDP $size" "$dir/server.log" && break
            sleep .1
        done
        grep -q "NVENC active: $size," "$dir/server.log" || { tail -n 30 "$dir/"*.log; exit 1; }
        grep -q "Capture $size -> RDP $size" "$dir/server.log"
        sleep 1
        kill -0 "$client"
    done
fi
if [[ ${1:-} == fullscreen ]]; then
    grep -q "NVENC active: $size," "$dir/server.log"
fi
import -window root -resize 480x "$dir/screen.png"
magick "$dir/screen.png" -format '%[fx:standard_deviation]' info: | awk '$1 > 0.04 {ok=1} END{exit !ok}'
grep -E 'activation: sign-in|Capture |NVENC active|Stream ' "$dir/server.log"
echo "PAM and private Plasma NVENC display passed"
