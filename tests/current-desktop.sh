#!/usr/bin/env bash
# Run only against a disposable PAM configuration in an isolated launcher copy.
set -euo pipefail
cd "$(dirname "$0")/.."
dir=$(mktemp -d)
cleanup() {
    if [[ -n ${pid:-} ]]; then kill "$pid" 2>/dev/null || true; wait "$pid" || true; fi
    for child in "${term:-}" "${xpid:-}"; do
        if [[ -n $child ]]; then kill "$child" 2>/dev/null || true; wait "$child" || true; fi
    done
    rm -rf "$dir"
}
trap cleanup EXIT
source tests/desktop-fixture.sh
export XAUTHORITY="$dir/authority" XDG_RUNTIME_DIR="$dir" XDG_SESSION_TYPE=x11
unset DISPLAY WAYLAND_DISPLAY
touch "$XAUTHORITY"
cookie=$(mcookie)
xauth -q add :0 . "$cookie"
xvfb=$(command -v Xvfb || echo "$PWD/.deps/xvfb/usr/bin/Xvfb")
"$xvfb" -displayfd 3 -screen 0 1280x720x24 -auth "$XAUTHORITY" -nolisten tcp -noreset 3>"$dir/display" &
xpid=$!
for ((i=0;i<100;i++)); do [[ -s $dir/display ]] && break; sleep .05; done
read -r number <"$dir/display"
[[ $number =~ ^[0-9]+$ ]]
export DISPLAY=":$number"
xauth -q add "$DISPLAY" . "$cookie"
xterm -bg '#102238' -geometry 70x20+10+10 -e sleep 60 &
term=$!
"$dir/scripts/current-desktop.sh" --control --port 43389 --cert "$dir/server.crt" --key "$dir/server.key" &
pid=$!
sleep 1
kill -0 "$xpid" "$term" "$pid"
export QILANTE_TEST_USER="$(id -un)" QILANTE_TEST_SIZE=1280x720
client=build-host/loopback-client
"$client" wrong 0
sleep 2.1
xdotool mousemove 1000 500
QILANTE_CHECK_CURSOR=1 QILANTE_CHECK_NO_EMBEDDED_CURSOR=1 "$client" fixture 3
"$client" fixture 8
xdotool getmouselocation | grep -q 'x:450 y:350'
[[ ! -e $dir/events ]]
kill "$pid"
wait "$pid" || true
unset pid
kill -0 "$term" "$xpid"
echo "Existing X11 desktop capture, PAM and control passed"
