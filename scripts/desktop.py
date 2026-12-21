"""Desktop background and application panel for the private Openbox session."""
import datetime
import os
import subprocess
import sys
import gi

gi.require_version("Gtk", "3.0")
gi.require_version("GdkX11", "3.0")
from gi.repository import GdkX11, Gdk, GdkPixbuf, Gio, GLib, Gtk

width, height = map(int, sys.argv[1:])
style = Gtk.CssProvider()
style.load_from_data(b"""
#desktop {background: #18395b;}
#bar {background: #101e34; color: white; padding: 5px 12px;}
#bar button {color: white; background: transparent; border: 0; box-shadow: none;
             padding: 6px 12px; font-weight: bold; text-shadow: none;}
#bar button:hover, #bar button:checked {background: #304869;}
#bar #apps {background: #255aab;}
""")
Gtk.StyleContext.add_provider_for_screen(Gdk.Screen.get_default(), style, 800)

def window(name, hint, h):
    widget = Gtk.Window(title="Qilante " + name)
    widget.set_name(name)
    widget.set_decorated(False)
    widget.set_type_hint(hint)
    widget.set_skip_taskbar_hint(True)
    widget.stick()
    widget.move(0, 0)
    widget.set_default_size(width, h)
    return widget

desktop = window("desktop", Gdk.WindowTypeHint.DESKTOP, height)
wallpaper = "/usr/share/wallpapers/EndeavourOS/contents/images/3840x2160.png"
if os.path.isfile(wallpaper):
    image = GdkPixbuf.Pixbuf.new_from_file_at_scale(wallpaper, width, height, False)
    desktop.add(Gtk.Image.new_from_pixbuf(image))
desktop.show_all()

panel = window("bar", Gdk.WindowTypeHint.DOCK, 44)
row = Gtk.Box(spacing=6)
row.set_name("bar")
panel.add(row)
menu = Gtk.Menu()
apps = Gtk.MenuButton(label="Applications")
apps.set_name("apps")
apps.set_popup(menu)
row.pack_start(apps, False, False, 0)
for app in sorted(Gio.AppInfo.get_all(), key=lambda a: a.get_display_name().casefold()):
    if app.should_show():
        item = Gtk.MenuItem(label=app.get_display_name())
        item.connect("activate", lambda _, a=app: a.launch([], None))
        menu.append(item)
menu.show_all()

for label, icon, command in [
    ("Files", "folder", ["dolphin", os.path.expanduser("~")]),
    ("Editor", "accessories-text-editor", ["kate", "--new"]),
    ("Terminal", "utilities-terminal", ["xterm", "-fa", "monospace", "-fs", "11", "-bg", "#102238", "-fg", "white"]),
]:
    button = Gtk.Button(label=label)
    button.set_image(Gtk.Image.new_from_icon_name(icon, Gtk.IconSize.BUTTON))
    button.set_always_show_image(True)
    button.connect("clicked", lambda _, cmd=command: subprocess.Popen(cmd))
    row.pack_start(button, False, False, 0)
clock = Gtk.Label()
row.pack_end(clock, False, False, 6)

def tick():
    clock.set_text(datetime.datetime.now().strftime("%a  %d %b    %H:%M"))
    return True

tick()
GLib.timeout_add_seconds(10, tick)
panel.show_all()
subprocess.run(["xprop", "-id", str(panel.get_window().get_xid()), "-f", "_NET_WM_STRUT",
                "32c", "-set", "_NET_WM_STRUT", "0, 0, 48, 0"], check=True)
Gtk.main()
