#!/usr/bin/env bash
set -eu
dir=$(mktemp -d)
cleanup() {
    if [[ -n ${pid:-} ]]; then kill "$pid" || true; wait "$pid" || true; fi
    rm -rf "$dir"
}
trap cleanup EXIT
bash "$(dirname "$0")/../scripts/generate-self-signed-cert.sh" "$dir" 2>/dev/null
export QILANTE_LOG_FILE="$dir/server.log"

check_log() {
    local mode=$1
    local log="$QILANTE_LOG_FILE"
    local perms

    if [[ ! -f "$log" ]]; then
        echo "check_log($mode): missing log file: $log" >&2
        exit 1
    fi

    perms=$(stat -c '%a' "$log" 2>/dev/null || stat -f '%Lp' "$log" 2>/dev/null || echo "?")
    if [[ "$perms" != "600" ]]; then
        echo "check_log($mode): expected log mode 600, got $perms" >&2
        exit 1
    fi

    if [[ ! -s "$log" ]]; then
        echo "check_log($mode): log file is empty: $log" >&2
        exit 1
    fi

    if grep -qE '(^|[^A-Za-z0-9_])(secret|wrong)([^A-Za-z0-9_]|$)' "$log"; then
        echo "check_log($mode): log leaks secret material (password secret or probe wrong)" >&2
        exit 1
    fi

    if ! grep -qE '(^| )pid=[0-9]+' "$log"; then
        echo "check_log($mode): log missing pid= field" >&2
        exit 1
    fi

    if ! grep -qE '(^| )tid=[0-9]+' "$log"; then
        echo "check_log($mode): log missing tid= field" >&2
        exit 1
    fi
}

for mode in static demo legacy bitmap bitmap16; do
    args=()
    if [[ $mode == demo ]]; then args+=(--demo); fi
    if [[ $mode == legacy ]]; then args+=(--legacy-tls); fi
    if [[ $mode == bitmap* ]]; then args+=("--$mode"); fi
    "$1" --verbose --port 43389 --username test --password secret --cert "$dir/server.crt" \
        --key "$dir/server.key" "${args[@]}" &
    pid=$!
    sleep 0.4
    kill -0 "$pid"
    "$2" wrong 0
    case "$mode" in
        static) "$2" secret 0 tls10; "$2" secret 1 ;;
        demo) "$2" secret 2 ;;
        legacy) "$2" secret 1 tls10 ;;
        bitmap) "$2" secret 1 bitmap; "$2" secret 1 bitmap-client16 ;;
        bitmap16) "$2" secret 1 bitmap16 ;;
    esac
    kill "$pid"
    wait "$pid" || true
    check_log "$mode"
    unset pid
done
