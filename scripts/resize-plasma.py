"""Change only the private KWin virtual output created by virtual-desktop.sh."""
import json
import os
import subprocess
import sys

if os.getenv("QILANTE_PAM_SESSION") != "1" or os.getenv("WAYLAND_DISPLAY") != "wayland-qilante":
    sys.exit("Expected a private Plasma session")
os.environ["QT_QPA_PLATFORM"] = "wayland"
width, height = map(int, sys.argv[1:])
target = {"width": width, "height": height}


def doctor(arg):
    return subprocess.check_output(["/usr/bin/kscreen-doctor", arg], timeout=3, text=True)


def output():
    screen, = json.loads(doctor("-j"))["outputs"]
    if screen["name"] != "Virtual-0" or not screen["enabled"]:
        sys.exit("Expected the private Virtual-0 output")
    return screen


def find_mode(screen):
    return next((m["id"] for m in screen["modes"] if m["size"] == target), None)


screen = output()
mode = find_mode(screen)
if mode is None:
    doctor(f"output.Virtual-0.addCustomMode.{width}.{height}.60000.reduced")
    mode = find_mode(output())
if mode is None:
    sys.exit("KWin declined the requested size")
if mode != screen["currentModeId"]:
    doctor(f"output.Virtual-0.mode.{mode}")
screen = output()
if screen["currentModeId"] != find_mode(screen):
    sys.exit("KWin did not activate the requested mode")
