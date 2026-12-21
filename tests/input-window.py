"""Receive synthetic input inside a dedicated test window on the private display."""
import gi
import os
from pathlib import Path
gi.require_version("Gtk", "3.0")
gi.require_version("Gdk", "3.0")
from gi.repository import Gdk, GLib, Gtk

expected = {"left", "released", "right", "middle", "drag", "vertical", "horizontal",
            "lowercase", "uppercase", "shortcut", "arrow", "unicode", "accent", "reset", "back", "forward"}

def record(name):
    if name in expected:
        expected.remove(name)
        print("received", name, flush=True)
    if not expected:
        Gtk.main_quit()

def event(widget, e):
    if e.type == Gdk.EventType.BUTTON_PRESS:
        record({1: "left", 2: "middle", 3: "right", 8: "back", 9: "forward"}.get(e.get_button()[1]))
    if e.type == Gdk.EventType.BUTTON_RELEASE and e.get_button()[1] == 1:
        record("released")
    if e.type == Gdk.EventType.MOTION_NOTIFY and e.state & Gdk.ModifierType.BUTTON1_MASK and e.x > 650:
        record("drag")
    if e.type == Gdk.EventType.SCROLL:
        if e.direction == Gdk.ScrollDirection.SMOOTH:
            _, dx, dy = e.get_scroll_deltas()
            if dx: record("horizontal")
            if dy: record("vertical")
        elif e.direction in (Gdk.ScrollDirection.UP, Gdk.ScrollDirection.DOWN):
            record("vertical")
        else:
            record("horizontal")
    if e.type == Gdk.EventType.KEY_PRESS:
        if e.keyval == Gdk.KEY_a: record("lowercase")
        if e.keyval == Gdk.KEY_A: record("uppercase")
        if e.keyval == Gdk.KEY_c and e.state & Gdk.ModifierType.CONTROL_MASK: record("shortcut")
        if e.keyval == Gdk.KEY_Left: record("arrow")
        if e.keyval == Gdk.KEY_z: record("unicode")
        if e.keyval == Gdk.KEY_eacute: record("accent")
        if e.keyval == Gdk.KEY_b and not e.state & Gdk.ModifierType.SHIFT_MASK: record("reset")
    return False

window = Gtk.Window(title="Qilante input test")
window.add_events(Gdk.EventMask.ALL_EVENTS_MASK)
window.connect("event", event)
window.fullscreen()
window.show_all()
def ready():
    if not window.is_active():
        return True
    Path(os.environ["XDG_RUNTIME_DIR"], "input-ready").touch()
    return False

GLib.timeout_add(100, ready)
GLib.timeout_add_seconds(14, Gtk.main_quit)
Gtk.main()
if expected:
    raise SystemExit("Missing events: " + ", ".join(sorted(expected)))
