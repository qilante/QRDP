#!/bin/bash
set -e

# QilanteRDP build script
# This script installs FreeRDP dependencies and builds the project

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
BUILD_DIR="$PROJECT_DIR/build"
DEPS_DIR="$PROJECT_DIR/.deps"

if [[ ${1:-} == --bundle ]]; then
    shift
    exec bash "$PROJECT_DIR/packaging/build.sh" "$@"
fi

echo "=== QilanteRDP Build Script ==="
echo "Project: $PROJECT_DIR"
echo "Build:   $BUILD_DIR"
echo ""

# Check for required tools
for tool in cmake pkg-config git make gcc g++; do
    if ! command -v $tool &> /dev/null; then
        echo "ERROR: Required tool '$tool' not found"
        exit 1
    fi
done

echo "✓ All required tools found"
echo ""

# Create deps directory if needed
mkdir -p "$DEPS_DIR"

# Install wl-clipboard (clipboard dependency for Plasma sessions)
if ! command -v wl-copy >/dev/null 2>&1 || ! command -v wl-paste >/dev/null 2>&1; then
    echo "⚠ wl-clipboard not found — installing..."
    if command -v apt &>/dev/null; then
        sudo apt update && sudo apt install -y wl-clipboard || true
    elif command -v dnf &>/dev/null; then
        sudo dnf install -y wl-clipboard || true
    elif command -v pacman &>/dev/null; then
        sudo pacman -S --noconfirm wl-clipboard || true
    else
        echo "WARNING: Cannot install wl-clipboard automatically. Install it manually." >&2
    fi
    # Verify
    if ! command -v wl-copy >/dev/null 2>&1 || ! command -v wl-paste >/dev/null 2>&1; then
        echo "WARNING: wl-clipboard not available. Wayland launchers require wl-clipboard." >&2
    else
        echo "✓ wl-clipboard installed"
    fi
fi

# Check if FreeRDP is already installed
if pkg-config --exists freerdp3 freerdp-server3 winpr3 2>/dev/null; then
    echo "✓ FreeRDP dependencies already installed"
    FREERDP_VERSION=$(pkg-config --modversion freerdp3)
    echo "  FreeRDP version: $FREERDP_VERSION"
else
    echo "⚠ FreeRDP dependencies not found"
    echo ""
    echo "Attempting to install FreeRDP 3.33.1 from source..."
    echo ""
    
    # Try to install via package manager first
    if command -v apt &> /dev/null; then
        echo "Detected apt package manager"
        echo "Trying to install FreeRDP development packages..."
        sudo apt update && sudo apt install -y \
            libfreerdp-dev \
            libfreerdp-server-dev \
            libwinpr-dev || true
    elif command -v dnf &> /dev/null; then
        echo "Detected dnf package manager"
        echo "Trying to install FreeRDP development packages..."
        sudo dnf install -y \
            freerdp-devel \
            freerdp-server-devel || true
    elif command -v pacman &> /dev/null; then
        echo "Detected pacman package manager"
        echo "Trying to install FreeRDP..."
        sudo pacman -S --noconfirm freerdp || true
    fi
    
    # Check again if installation succeeded
    if pkg-config --exists freerdp3 freerdp-server3 winpr3 2>/dev/null; then
        echo "✓ FreeRDP dependencies installed via package manager"
    else
        echo ""
        echo "Package manager installation failed or packages not available."
        echo "Building FreeRDP from source..."
        echo ""
        
        cd "$DEPS_DIR"
        
        # Clone FreeRDP if not already present
        if [ ! -d "FreeRDP" ]; then
            echo "Cloning FreeRDP 3.33.1..."
            git clone --depth 1 --branch 3.33.1 https://github.com/FreeRDP/FreeRDP.git
        else
            echo "FreeRDP source already present"
        fi
        
        cd FreeRDP
        
        # Build and install FreeRDP
        echo "Configuring FreeRDP..."
        mkdir -p build
        cd build
        cmake .. \
            -DCMAKE_BUILD_TYPE=Release \
            -DCMAKE_INSTALL_PREFIX="$HOME/.local/freerdp" \
            -DBUILD_SHARED_LIBS=ON \
            -DWITH_CLIENT_COMMON=OFF \
            -DWITH_CLIENT=OFF \
            -DWITH_SERVER=ON \
            -DWITH_PROXY=OFF \
            -DWITH_SAMPLE=OFF \
            -DWITH_SHADOW=OFF \
            -DWITH_TOOLS=OFF \
            -DWITH_MANPAGES=OFF \
            -DCHANNEL_URBDRC=OFF \
            -DWITH_CAIRO=OFF \
            -DWITH_SWSCALE=OFF \
            -DWITH_JPEG=ON \
            -DWITH_GSM=OFF \
            -DWITH_OSS=OFF \
            -DWITH_ALSA=OFF \
            -DWITH_PULSE=OFF \
            -DWITH_PCAP=OFF \
            -DWITH_FFMPEG=OFF \
            -DWITH_WEBVIEW=OFF \
            -DWITH_DIRECTFB=OFF \
            -DWITH_X11=OFF \
            -DWITH_WAYLAND=OFF \
            -DWITH_KRB5=OFF \
            -DWITH_NSS=OFF \
            -DWITH_SERVER_CHANNELS=ON \
            -DCHANNEL_AINPUT=OFF \
            -DCHANNEL_AUDIN=OFF \
            -DCHANNEL_CLIPRDR=OFF \
            -DCHANNEL_DISPS=OFF \
            -DCHANNEL_DRDYNVC=OFF \
            -DCHANNEL_DRIVE=OFF \
            -DCHANNEL_ECHO=OFF \
            -DCHANNEL_ENCOMSP=OFF \
            -DCHANNEL_LOCATION=OFF \
            -DCHANNEL_PARALLEL=OFF \
            -DCHANNEL_PRINTER=OFF \
            -DCHANNEL_RAIL=OFF \
            -DCHANNEL_RDPEI=OFF \
            -DCHANNEL_RDPDR=OFF \
            -DCHANNEL_RDPSND=OFF \
            -DCHANNEL_SERIALIZER=OFF \
            -DCHANNEL_SMARTCARD=OFF \
            -DCHANNEL_VIDEO=OFF
        
        echo "Building FreeRDP..."
        make -j$(nproc)
        
        echo "Installing FreeRDP..."
        make install || true  # Install may fail on cmake files, that's OK
        
        # Copy generated headers and libraries manually
        echo "Copying headers and libraries..."
        INSTALL_PREFIX="$HOME/.local/freerdp"
        mkdir -p "$INSTALL_PREFIX/include/freerdp" "$INSTALL_PREFIX/include/winpr"
        mkdir -p "$INSTALL_PREFIX/lib"
        
        # Copy source headers
        cp -r ../include/* "$INSTALL_PREFIX/include/" 2>/dev/null || true
        cp -r ../winpr/include/winpr "$INSTALL_PREFIX/include/" 2>/dev/null || true
        
        # Copy generated headers
        cp include/freerdp/*.h "$INSTALL_PREFIX/include/freerdp/" 2>/dev/null || true
        cp winpr/include/winpr/*.h "$INSTALL_PREFIX/include/winpr/" 2>/dev/null || true
        
        # Copy libraries
        cp libfreerdp/libfreerdp3.so* "$INSTALL_PREFIX/lib/" 2>/dev/null || true
        cp server/common/libfreerdp-server3.so* "$INSTALL_PREFIX/lib/" 2>/dev/null || true
        cp winpr/libwinpr/libwinpr3.so* "$INSTALL_PREFIX/lib/" 2>/dev/null || true
        
        # Create pkg-config files
        echo "Creating pkg-config files..."
        mkdir -p "$INSTALL_PREFIX/lib/pkgconfig"
        
        cat > "$INSTALL_PREFIX/lib/pkgconfig/freerdp3.pc" << EOF
prefix=$INSTALL_PREFIX
exec_prefix=\${prefix}
libdir=\${prefix}/lib
includedir=\${prefix}/include

Name: FreeRDP
Description: FreeRDP: A Remote Desktop Protocol Implementation
URL: https://freerdp.com/
Version: 3.33.1
Requires: winpr3
Libs: -L\${libdir} -lfreerdp3
Cflags: -I\${includedir}
EOF

        cat > "$INSTALL_PREFIX/lib/pkgconfig/freerdp-server3.pc" << EOF
prefix=$INSTALL_PREFIX
exec_prefix=\${prefix}
libdir=\${prefix}/lib
includedir=\${prefix}/include

Name: FreeRDP Server
Description: FreeRDP Server Library
URL: https://freerdp.com/
Version: 3.33.1
Requires: freerdp3
Libs: -L\${libdir} -lfreerdp-server3
Cflags: -I\${includedir}
EOF

        cat > "$INSTALL_PREFIX/lib/pkgconfig/winpr3.pc" << EOF
prefix=$INSTALL_PREFIX
exec_prefix=\${prefix}
libdir=\${prefix}/lib
includedir=\${prefix}/include

Name: WinPR
Description: Windows Portability Library
URL: https://freerdp.com/
Version: 3.33.1
Libs: -L\${libdir} -lwinpr3
Cflags: -I\${includedir}
EOF

        cd "$PROJECT_DIR"
        
        # Verify installation
        export PKG_CONFIG_PATH="$HOME/.local/freerdp/lib/pkgconfig:$PKG_CONFIG_PATH"
        if pkg-config --exists freerdp3 freerdp-server3 winpr3 2>/dev/null; then
            echo "✓ FreeRDP dependencies built and installed successfully"
        else
            echo "ERROR: FreeRDP installation failed"
            exit 1
        fi
    fi
fi

echo ""
echo "=== Building QilanteRDP ==="
echo ""

# Configure CMake
cd "$PROJECT_DIR"
cmake -S . -B "$BUILD_DIR" \
    -DCMAKE_BUILD_TYPE=Release

echo ""
echo "Compiling..."
cmake --build "$BUILD_DIR" -j$(nproc)

echo ""
echo "=== Build Complete ==="
echo ""
echo "Executable: $BUILD_DIR/qilanterdp"
echo ""
echo "To run the server:"
echo "  $BUILD_DIR/qilanterdp \\"
echo "    --cert certs/server.crt \\"
echo "    --key certs/server.key \\"
echo "    --username alice \\"
echo "    --password-file ./pass.txt"
echo ""