"""Portal fixture for the isolated session created by tests/wayland-desktop.sh."""
import json
import os
import socket
import subprocess
from pathlib import Path
from gi.repository import Gio, GLib

root = Path(os.environ["XDG_RUNTIME_DIR"])
assert os.environ["DBUS_SESSION_BUS_ADDRESS"] == os.environ["QILANTE_TEST_BUS"]
path = "/org/freedesktop/portal/desktop"
session = path + "/session/test/session"
bus = Gio.bus_get_sync(Gio.BusType.SESSION)
variant = GLib.Variant
node = next(item['id'] for item in json.loads(subprocess.check_output(['pw-dump']))
            if item.get('info', {}).get('props', {}).get('node.name') == 'qilante-test')
sock = socket.socket(socket.AF_UNIX)
sock.bind(str(root / 'wayland-test'))


def method(connection, sender, obj, interface, name, args, call):
    values = args.unpack()
    print(name, values if name.startswith("Notify") else "", flush=True)
    if name.startswith('Notify') or name == 'Close':
        call.return_value(None)
        return
    if name == 'OpenPipeWireRemote':
        with socket.socket(socket.AF_UNIX) as pipe:
            pipe.connect(str(root / 'pipewire-0'))
            files = Gio.UnixFDList.new()
            index = files.append(pipe.fileno())
            call.return_value_with_unix_fd_list(variant('(h)', (index,)), files)
        return
    options = values[-1]
    result = {}
    view = (root / "view").exists()
    scope = "view" if view else "control"
    grant = root / (scope + "-grant")
    if name == ("SelectSources" if view else "SelectDevices"):
        if (root / "remember").exists():
            assert options["persist_mode"] == 2
            expected = grant.read_text() if grant.exists() else None
            assert options.get("restore_token") == expected
            if expected:
                print("Restore", scope, flush=True)
        else:
            assert "persist_mode" not in options and "restore_token" not in options
    if name == "SelectSources" and not view:
        assert "persist_mode" not in options and "restore_token" not in options
    if name == 'CreateSession':
        result['session_handle'] = variant('s', session)
    elif name == 'SelectDevices':
        assert options['types'] == 3
    elif name == 'SelectSources':
        assert options['cursor_mode'] == (2 if view else 4)
    elif name == 'Start':
        result['devices'] = variant('u', 1 if (root / 'deny-input').exists() else 3)
        if (root / "remember").exists():
            if (root / "no-renewal").exists():
                grant.unlink(missing_ok=True)
            else:
                token = os.urandom(16).hex()
                grant.write_text(token)
                result["restore_token"] = variant("s", token)
        result['streams'] = variant('a(ua{sv})', [(node, {'size': variant('(ii)', (1280, 720))})])
    request = path + '/request/' + sender[1:].replace('.', '_') + '/' + options['handle_token']
    call.return_value(variant('(o)', (request,)))
    bus.emit_signal(sender, request, 'org.freedesktop.portal.Request', 'Response',
                    variant('(ua{sv})', (0, result)))


for name in ['ScreenCast', 'RemoteDesktop', 'Session']:
    xml = Path('/usr/share/dbus-1/interfaces/org.freedesktop.portal.' + name + '.xml')
    info = Gio.DBusNodeInfo.new_for_xml(xml.read_text()).interfaces[0]
    bus.register_object(session if name == 'Session' else path, info, method)
Gio.bus_own_name_on_connection(bus, 'org.freedesktop.portal.Desktop', Gio.BusNameOwnerFlags.NONE,
                               lambda *_: (root / 'ready').touch(), None)
GLib.MainLoop().run()
