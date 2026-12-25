set -e
export DEBIAN_FRONTEND=noninteractive
apt-get update
apt-get install -y --no-install-recommends  \
    build-essential cmake ninja-build pkg-config libssl-dev libpam0g-dev \
    libgstreamer1.0-dev libgstreamer-plugins-base1.0-dev libpipewire-0.3-dev libxtst-dev \
    libxfixes-dev libcairo2-dev libxkbcommon-dev wayland-protocols \
    plasma-wayland-protocols libwayland-dev libopus-dev libjpeg-dev zlib1g-dev \
    libusb-1.0-0-dev libudev-dev uuid-dev libglib2.0-dev gstreamer1.0-plugins-base \
    openssl libjson-c-dev patchelf libicu-dev wl-clipboard x11-utils \
    gstreamer1.0-plugins-good libpipewire-0.3-modules libspa-0.2-modules xkb-data \
    python3 gstreamer1.0-pulseaudio pipewire-bin
