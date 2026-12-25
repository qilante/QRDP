"""Assemble both packages in a disposable Debian 12 builder."""
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

source = Path('/source')
assets = source / 'packaging'
stage = Path('/tmp/stage')
app = stage / 'opt/qilanterdp'
lib = app / 'lib'
system = Path('/usr/lib/x86_64-linux-gnu')
version = re.search(r'^CMAKE_PROJECT_VERSION:STATIC=(.+)$',
                    Path('app/CMakeCache.txt').read_text(), re.M)[1]
licenses = app / 'licenses'
owners = {}
for listing in Path('/var/lib/dpkg/info').glob('*.list'):
    for path in listing.read_text().splitlines():
        owners[path] = listing.stem.split(':')[0]

def copy(src, dest):
    dest.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy(src, dest)

# Keep the loader, glibc and the PAM module boundary native to the host.
native = set('ld-linux-x86-64.so.2 libc.so.6 libm.so.6 libpthread.so.0 libdl.so.2 '
             'librt.so.1 libresolv.so.2 libutil.so.1 libpam.so.0'.split())
packages = {'xkb-data', 'pipewire-bin', 'plasma-wayland-protocols'}
search = [Path('/usr/lib/qilanterdp'), system, system / 'pulseaudio', system / 'pipewire-0.3']

def elf(src, dest):
    if src != dest:
        if dest.exists():
            return
        copy(src, dest)
        if src.parent != search[0]:
            path = str(src.resolve())
            packages.add(owners.get(path) or owners[path.removeprefix('/usr')])
    rpath = '$ORIGIN' if dest.parent == lib else '$ORIGIN/' + os.path.relpath(lib, dest.parent)
    subprocess.run(['patchelf', '--set-rpath', rpath, dest], check=True)
    needed = subprocess.check_output(['patchelf', '--print-needed', dest], text=True)
    for name in set(needed.split()) - native:
        dep = next((d / name for d in search if (d / name).exists()), None)
        if not dep:
            raise RuntimeError(f'{src}: unresolved {name}')
        elf(dep, lib / name)

server = app / 'bin/qilanterdp'
elf(server, server)
for required in ['libicuuc.so.72', 'libicudata.so.72', 'libicui18n.so.72']:
    elf(system / required, lib / required)
for name in 'openssl wl-copy wl-paste xdpyinfo'.split():
    elf(Path('/usr/bin') / name, app / 'tools' / name)
for name in 'coreelements app videoconvertscale videotestsrc ximagesrc pulseaudio audioconvert'.split():
    plugin = f'libgst{name}.so'
    elf(system / 'gstreamer-1.0' / plugin, app / 'gst' / plugin)
for name in 'protocol-native client-node client-device adapter metadata session-manager'.split():
    plugin = f'libpipewire-module-{name}.so'
    elf(system / 'pipewire-0.3' / plugin, app / 'pipewire' / plugin)
for name in ['support/libspa-support.so', 'audioconvert/libspa-audioconvert.so']:
    elf(system / 'spa-0.2' / name, app / 'spa' / name)
elf(system / 'ossl-modules/legacy.so', app / 'ossl/legacy.so')
copy('/etc/ssl/openssl.cnf', app / 'openssl.cnf')
copy('/usr/share/pipewire/client.conf', app / 'config/client.conf')
shutil.copytree('/usr/share/X11/xkb', app / 'xkb')
for package in sorted(packages):
    copy(Path('/usr/share/doc') / package / 'copyright', licenses / package)
shutil.copytree('/usr/share/common-licenses', licenses / 'common')
copy('/freerdp/LICENSE', licenses / 'FreeRDP')
copy(source / 'LICENSE', licenses / 'QilanteRDP')
for xml in (assets / 'protos').glob('*.xml'):
    copy(xml, licenses / xml.name)

(app / 'scripts').mkdir()
(app / 'bin/generate-self-signed-cert.sh').rename(app / 'scripts/generate-self-signed-cert.sh')
for name in ['current-desktop.sh', 'qilanterdp.pam']:
    copy(source / 'scripts' / name, app / 'scripts' / name)
links = {}
for name in ['qilanterdp', 'qilanterdp-share', 'qilanterdp-cert']:
    links['/usr/bin/' + name] = 'run'
for directory, suffix in [('lib/systemd/user', 'service'), ('share/applications', 'desktop'),
                          ('share/icons/hicolor/scalable/apps', 'svg')]:
    name = 'qilanterdp.' + suffix
    links[f'/usr/{directory}/{name}'] = name
for path, name in links.items():
    copy(assets / name, app / name)
    dest = stage / path[1:]
    dest.parent.mkdir(parents=True, exist_ok=True)
    dest.symlink_to('/opt/qilanterdp/' + name)

manifest = app / 'manifest'
manifest.touch()
def write_manifest():
    manifest.write_text(''.join('/' + str(p.relative_to(stage)) + '\n'
                                for p in sorted(stage.rglob('*')) if p.is_symlink() or p.is_file()))

if '--deb' in sys.argv:
    write_manifest()
    control = stage / 'DEBIAN/control'
    control.parent.mkdir()
    control.write_text(f"""Package: qilanterdp
Version: {version}-1
Architecture: amd64
Maintainer: QilanteRDP local build <local@localhost>
Section: net
Priority: optional
Depends: libc6 (>= 2.36), libpam0g, libpam-runtime, libpam-modules, bash, coreutils
Description: QilanteRDP desktop sharing server with private runtime
""")
    subprocess.run(['dpkg-deb', '-Zgzip', '--build', stage, '/out/'], check=True)
    shutil.rmtree(control.parent)

(app / '.bundle').write_text(version + '\n')
write_manifest()
archive = Path('/tmp/payload.tar.gz')
subprocess.run(['tar', '-czf', archive, '-C', stage, 'opt', 'usr'], check=True)
header = (assets / 'installer.sh').read_text()
header = header.replace('@VERSION@', version).replace('@LINKS@', ' '.join(links))
header = header.replace('@HASH@', hashlib.sha256(archive.read_bytes()).hexdigest())
header = header.replace('@LINE@', str(header.count('\n') + 1))
bundle = Path(f'/out/QilanteRDP-{version}-linux-x86_64.bundle')
with bundle.open('wb') as out, archive.open('rb') as payload:
    out.write(header.encode())
    shutil.copyfileobj(payload, out)
bundle.chmod(0o755)
print(bundle)
