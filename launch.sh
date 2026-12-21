#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")"
exec ./scripts/virtual-desktop.sh --pam --control --nvenc --address 192.168.1.19 --port 3390 --cert certs-lan/server.crt --key certs-lan/server.key --verbose "$@"
