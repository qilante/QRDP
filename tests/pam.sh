#!/usr/bin/env bash
# Run only against a disposable PAM configuration in an isolated launcher copy.
set -euo pipefail
cd "$(dirname "$0")/.."
dir=$(mktemp -d)
cleanup() {
    if [[ -n ${pid:-} ]]; then kill "$pid" 2>/dev/null || true; wait "$pid" || true; fi
    rm -rf "$dir"
}
trap cleanup EXIT
mkdir "$dir/scripts"
cp scripts/virtual-desktop.sh scripts/resize-plasma.py scripts/seed-plasma.sh "$dir/scripts/"
ln -s "$PWD/build-host" "$dir/build-host"
bash scripts/generate-self-signed-cert.sh "$dir" 2>/dev/null
cat > "$dir/check" <<'CHECK'
case "$PAM_TYPE" in
    auth)
        IFS= read -r -d '' value || true
        [[ $value == 'fixture' ]] ;;
    account) [[ ! -e "$1/deny" ]] ;;
    *) echo "$PAM_TYPE" >> "$1/events" ;;
esac
CHECK
cat > "$dir/scripts/qilanterdp.pam" <<POLICY
auth required pam_exec.so expose_authtok /bin/bash $dir/check $dir
auth required pam_permit.so
account required pam_exec.so /bin/bash $dir/check $dir
session required pam_exec.so /bin/bash $dir/check $dir
POLICY
export PIPEWIRE_RUNTIME_DIR="${PIPEWIRE_RUNTIME_DIR:-$XDG_RUNTIME_DIR}"
export XDG_CONFIG_HOME="$dir/config" XDG_CACHE_HOME="$dir/cache" XDG_RUNTIME_DIR="$dir"
mode=(bitmap16)
codec=(--bitmap16)
if [[ ${1:-} == --frames ]]; then
    export QILANTE_TEST_NSC=1 QILANTE_LOG_FILE="$dir/frames.log"
fi
if [[ ${QILANTE_TEST_NSC:-0} == 1 ]]; then mode=(); codec=(); fi
args=(--pam --control "${codec[@]}" --port 43389 --cert "$dir/server.crt" --key "$dir/server.key")
if build-host/qilanterdp --virtual-desktop "${args[@]}" --legacy-tls >"$dir/reject" 2>&1; then exit 1; fi
grep -q "TLS 1.2" "$dir/reject"
QILANTE_DESKTOP=plasma "$dir/scripts/virtual-desktop.sh" "${args[@]}" &
pid=$!
sleep .5
kill -0 "$pid"
client=build-host/loopback-client
if [[ ${1:-} == --frames ]]; then
    export QILANTE_TEST_USER="$(id -un)" QILANTE_TEST_SIZE=5120x1440
    "$client" "" 9 nsc-client16
    grep -q 'sign-in: first surface frame acknowledged' "$QILANTE_LOG_FILE"
    QILANTE_TEST_NO_MARKERS=1 "$client" "" 9 nsc-client16
    grep -q 'sign-in: frame markers=0' "$QILANTE_LOG_FILE"
    QILANTE_TEST_DUAL=1 "$client" "" 9 nsc-client16
    QILANTE_TEST_SIZE=1280x720 "$client" "" 9 nsc-client16
    echo "Sign-in frame tests passed"
    exit 0
fi
QILANTE_TEST_USER=wrong-user "$client" fixture 0 "${mode[@]}"
export QILANTE_TEST_USER="$(id -un)"
"$client" wrong 0 "${mode[@]}"
sleep 2.1
touch "$dir/deny"
"$client" fixture 0 "${mode[@]}"
[[ ! -e $dir/events ]] && ! compgen -G "$dir/qilante.*/wayland-qilante" >/dev/null || exit 1
sleep 2.1
unlink "$dir/deny"
QILANTE_HIDE_POINTER=1 QILANTE_TYPE_USER="$(id -un)" QILANTE_TEST_USER="" QILANTE_TEST_SIZE=1280x1024 "$client" "" 9 "${mode[@]}"
if [[ ${QILANTE_TEST_NSC:-0} == 1 ]]; then
    QILANTE_TEST_SIZE=1280x1024 "$client" "" 9 nsc-client16
    QILANTE_TEST_SIZE=5120x1440 "$client" "" 9 nsc-client16
    QILANTE_TEST_DUAL=1 QILANTE_TEST_SIZE=5120x1440 "$client" "" 9 nsc-client16
    QILANTE_TEST_SIZE=2560x1440 "$client" "" P nsc-client16
    sleep 2.1
fi
QILANTE_TEST_SIZE=1366x768 "$client" "" P "${mode[@]}"
sleep 2.1
QILANTE_TYPE_USER="$(id -un)" QILANTE_TEST_USER=wrong-user QILANTE_TEST_SIZE=1366x768 "$client" "" 9 "${mode[@]}"
"$client" wrong 0 "${mode[@]}"
sleep 2.1
QILANTE_TEST_SIZE=1366x768 "$client" fixture 6 "${mode[@]}"
[[ $(cat "$dir/events") == open_session ]]
kill "$pid"
wait "$pid" || true
unset pid
for ((i=0;i<80;i++)); do
    if grep -q close_session "$dir/events"; then break; fi
    sleep .1
done
[[ $(cat "$dir/events") == $'open_session\nclose_session' ]]
echo "PAM lifecycle passed"
