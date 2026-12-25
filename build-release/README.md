# QilanteRDP 0.1.0 for Linux x86-64

[Download the bundle](QilanteRDP-0.1.0-linux-x86_64.bundle?raw=true) and [SHA256SUMS](SHA256SUMS). In the directory containing both files, run the following commands.

```sh
sha256sum -c SHA256SUMS
chmod +x QilanteRDP-0.1.0-linux-x86_64.bundle
./QilanteRDP-0.1.0-linux-x86_64.bundle --check
sudo ./QilanteRDP-0.1.0-linux-x86_64.bundle --install
```

Start `qilanterdp-share` as the desktop user. The server initially listens on loopback. See the [installation guide](../README.md#portable-linux-release) for host requirements, unattended setup, upgrades and removal.

## Verification

The installer passed offline lifecycle tests on Ubuntu 24.04, Ubuntu 26.04, Debian 12, Arch Linux and Fedora 45 containers. Tests included rejection of damaged archives, certificate generation, rollback after an injected failure, configuration retention and uninstall. The optional DEB passed installation and removal on Debian 12.

The installed server passed loopback and X11 tests. The extracted runtime passed the Wayland portal suite on EndeavourOS. On Debian 12, the Wayland fixture timed out waiting for a frame on reconnect with both packaged and unpackaged servers. Full desktop sessions were not tested on every distribution.

## Release maintenance

Build from the repository root with `scripts/build.sh --bundle`. Add `--deb` to generate the optional DEB locally. Rebuilds can change the archive checksum as build dependencies and timestamps change. After testing the release, regenerate `SHA256SUMS` from the exact bundle being published. Git ignores build output by default, so stage only the intended release files explicitly.
