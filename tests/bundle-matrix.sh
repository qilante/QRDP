#!/bin/bash
set -euo pipefail
engine=${CONTAINER_ENGINE:-podman}
here=$(cd "$(dirname "$0")" && pwd)
bundle=$(realpath "${1:?Pass the path to the generated bundle}")
for image in docker.io/library/{ubuntu:24.04,ubuntu:26.04,archlinux:latest,debian:bookworm-slim} \
             registry.fedoraproject.org/fedora:latest; do
    echo "Testing $image"
    "$engine" run --rm --network none -v "$bundle:/installer:ro" \
        -v "$here/bundle.sh:/test:ro" "$image" bash /test /installer
done
