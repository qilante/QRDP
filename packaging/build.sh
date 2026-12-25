#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
engine=${CONTAINER_ENGINE:-podman}
if [[ $# -gt 1 || ( $# == 1 && $1 != --deb ) ]]; then
    echo "Usage: scripts/build.sh --bundle [--deb]" >&2
    exit 2
fi
mkdir -p build-release .deps
if [[ ! -d .deps/FreeRDP ]]; then
    git clone --depth 1 --branch 3.33.1 https://github.com/FreeRDP/FreeRDP.git .deps/FreeRDP
fi
[[ $(git -C .deps/FreeRDP rev-parse HEAD) == 65bcca1913a28cbdd7eb913599f692bd2b707991 ]] ||
    { echo "Expected FreeRDP 3.33.1 in .deps/FreeRDP" >&2; exit 1; }
"$engine" run --rm --platform linux/amd64 -w /tmp \
    -v "$PWD:/source:ro" -v "$PWD/.deps/FreeRDP:/freerdp:ro" -v "$PWD/build-release:/out" \
    docker.io/library/debian:bookworm-slim bash -ec '
        bash /source/packaging/deps.sh
        bash /source/packaging/freerdp.sh
        bash /source/packaging/app.sh "$@"
    ' builder "$@"
