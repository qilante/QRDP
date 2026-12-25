set -eu
rm -rf /tmp/stage
export PKG_CONFIG_PATH=/usr/lib/qilanterdp/pkgconfig
cmake -G Ninja -S /source -B app -DPLASMA_PROTOCOLS=/source/packaging/protos \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_RPATH='$ORIGIN/../lib'
cmake --build app -j8
ctest --test-dir app --output-on-failure
cmake --install app --prefix /tmp/stage/opt/qilanterdp
python3 /source/packaging/package.py "$@"
