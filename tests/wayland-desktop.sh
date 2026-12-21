#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
if [[ ${1:-} != isolated ]]; then
    exec dbus-run-session -- bash "$0" isolated
fi
dir=$(mktemp -d)
children=()
cleanup() {
    for pid in "${children[@]}"; do kill "$pid" 2>/dev/null || true; done
    wait || true
    rm -rf "$dir"
}
trap cleanup EXIT
source tests/desktop-fixture.sh
export QILANTE_TEST_BUS="$DBUS_SESSION_BUS_ADDRESS"
export XDG_RUNTIME_DIR="$dir" PIPEWIRE_RUNTIME_DIR="$dir" XDG_STATE_HOME="$dir" XDG_CONFIG_HOME="$dir"
export XDG_SESSION_TYPE=wayland WAYLAND_DISPLAY=wayland-test
unset DISPLAY
pipewire >"$dir/pipewire.log" 2>&1 & children+=("$!")
sleep .4
wireplumber >"$dir/wireplumber.log" 2>&1 & children+=("$!")
gst-launch-1.0 -q videotestsrc is-live=true ! video/x-raw,format=RGB,width=1280,height=720,framerate=30/1 ! pipewiresink mode=provide stream-properties="props,node.name=qilante-test" &
children+=("$!")
sleep 1
python3 tests/desktop-portal.py >"$dir/portal.log" & children+=("$!")
for ((i=0;i<60;i++)); do [[ -e $dir/ready ]] && break; sleep .1; done
[[ -e $dir/ready ]]
launch() {
    "$dir/scripts/current-desktop.sh" "$@" --port 43389 --cert "$dir/server.crt" --key "$dir/server.key" &
    server=$!
    children+=("$server")
    sleep .5
    kill -0 "$server"
}
export QILANTE_TEST_USER="$(id -un)" QILANTE_TEST_SIZE=1280x720
client=build-host/loopback-client
launch --control
"$client" wrong 0
[[ ! -s $dir/portal.log ]]
sleep 2.1
touch "$dir/deny-input"
"$client" fixture 0
grep -q SelectDevices "$dir/portal.log"
! grep -q OpenPipeWireRemote "$dir/portal.log" || exit 1
rm "$dir/deny-input"
QILANTE_HIDE_POINTER=0 "$client" fixture 7
"$client" fixture 8
sleep .3
cat "$dir/portal.log"
grep -q 'NotifyPointerMotionAbsolute.*450.0, 350.0' "$dir/portal.log"
grep -q 'NotifyPointerAxis ' "$dir/portal.log"
grep -q 'NotifyKeyboardKeysym.*233, 1' "$dir/portal.log"
grep -q 'NotifyKeyboardKeycode.*42, 0' "$dir/portal.log"
grep -q 'NotifyPointerButton.*272, 0' "$dir/portal.log"
grep -q '^Close' "$dir/portal.log"
kill "$server"
wait "$server" || true
touch "$dir/remember"
before=$(grep -c ^OpenPipeWireRemote "$dir/portal.log")
"$dir/scripts/current-desktop.sh" --prepare-share --control
[[ $(grep -c ^OpenPipeWireRemote "$dir/portal.log") == "$before" ]]
cmp "$dir/qilanterdp/remote-desktop.token" "$dir/control-grant"
launch --control --remember-share
"$client" fixture 6
control="$dir/qilanterdp/remote-desktop.token"
cmp "$control" "$dir/control-grant"
[[ $(stat -c %a "$control") == 600 ]]
kill "$server"
wait "$server" || true
launch --control --remember-share
"$client" fixture 6
cmp "$control" "$dir/control-grant"
grep -q '^Restore control' "$dir/portal.log"
touch "$dir/no-renewal"
"$client" fixture 6
[[ ! -e $control ]]
rm "$dir/no-renewal"
kill "$server"
wait "$server" || true
touch "$dir/view"
launch --remember-share
QILANTE_HIDE_POINTER=0 "$client" fixture 6
"$client" fixture 6
cmp "$dir/qilanterdp/screencast.token" "$dir/view-grant"
grep -q '^Restore view' "$dir/portal.log"
echo "Persistent sharing, token rotation, non-renewal and independent scopes passed"
echo "Wayland portal control, view-only, denial and disconnect passed"
