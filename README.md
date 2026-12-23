# QilanteRDP

A C++20 RDP server for X11 and KDE Plasma Wayland using FreeRDP 3.33.1.
It listens on loopback by default and requires TLS, a username and a password.

## Build and test

Install CMake, pkg-config, libX11, libXtst, libXfixes, OpenSSL development headers, FreeRDP 3 server development libraries, WinPR 3, wl-clipboard,
GIO Unix, PipeWire (`libpipewire-0.3`) and GStreamer development libraries (app and video). PAM builds also require Cairo and xkbcommon development headers. Runtime plugins
include videoconvertscale, appsink, videotestsrc for the demo and pipewiresrc
for Plasma. Current desktop sharing on X11 needs ximagesrc, xdpyinfo and the
XTEST extension for control. On Wayland it needs PipeWire, xdg-desktop-portal
and a desktop backend with ScreenCast and RemoteDesktop support, such as
xdg-desktop-portal-kde. Private Plasma requires kwin_wayland_wrapper, Xwayland,
plasmashell and dbus-update-activation-environment. The certificate script requires OpenSSL.

```bash
# For a local FreeRDP installation, set this before configuring
export PKG_CONFIG_PATH="$HOME/.local/freerdp/lib/pkgconfig:$PKG_CONFIG_PATH"
cmake -S . -B build
cmake --build build -j8
ctest --test-dir build --output-on-failure
```

The loopback test uses port 43389 and temporary TLS credentials. It checks
password rejection, decodes the static screen and checks partial updates
with a moving ball. It does not open a screen-sharing prompt.


## Windows Remote Desktop

### Share the current Wayland or X11 desktop

Run this from a terminal in the desktop session you want to share. The launcher
detects Wayland or X11 and requires PAM authentication for each connection.

```bash
./scripts/current-desktop.sh --control --address 192.168.1.19 --port 3390 \
  --cert certs-lan/server.crt --key certs-lan/server.key --verbose
```

On Wayland, approve the local sharing dialog after PAM login. Select a monitor
and grant keyboard and pointer access if using `--control`. By default, each new
sharing session requires local approval. If permission is denied, the connection closes.
The server never falls back to XWayland. On X11, the current DISPLAY is shared.

Everyone using that session sees the same windows and input. Omit `--control`
for viewing only. The server fits the desktop to the client without changing the
source display resolution. In control mode, the server omits the cursor from the video stream and sends
the Linux cursor bitmaps and hotspots as native RDP pointer updates (via PipeWire cursor metadata on Wayland
and XFixes on X11). This preserves KDE and application-specific cursor shapes while letting the RDP client
render the pointer at native refresh rate with no stuck cursor when leaving the client window.
Capture stops when the last viewer disconnects. Stopping this launcher leaves
the desktop session running.

### Remember Wayland approval

While at the Wayland desktop, request a persistent grant. Enable the option to
remember access if KDE offers it. This command exits without opening an RDP
listener or reading video frames.

```bash
./scripts/current-desktop.sh --prepare-share --control
```

Start the server in that same desktop session with the matching permissions.

```bash
./scripts/current-desktop.sh --remember-share --control --address 192.168.1.19 --port 3390 \
  --cert certs-lan/server.crt --key certs-lan/server.key --verbose
```

For view-only access omit `--control` from both commands. The server stores
separate portal tokens in `$XDG_CONFIG_HOME/qilanterdp` (normally
`~/.config/qilanterdp`) with owner-only permissions. Delete `remote-desktop.token`
or `screencast.token` to forget control or view-only access respectively.
PAM is still required on every RDP connection. If the desktop portal declines
restoration, approval may be requested again. Test a reconnect before leaving.
This mode requires an existing logged-in Wayland session and a running server.

### Start a private Plasma desktop

This mode starts a separate desktop after PAM authentication without a local
approval dialog. XWayland starts automatically for X11 applications such as ares.
The launcher must be running to accept connections. Save work before stopping
it because stopping it also closes the private desktop.

On first startup, the launcher copies the local theme,
panels, widgets and wallpaper settings into `~/.config/qilanterdp/plasma-pam-v2`.
The launcher respects a custom `XDG_CONFIG_HOME`. Without PAM, the snapshot
is taken at startup in `plasma-v2`. Both profiles keep subsequent changes
independently. The older `plasma` and `plasma-pam` directories remain untouched.
Existing profiles also receive missing KDE defaults and GTK settings once.
Logging out of a private PAM desktop restarts the listener. Reconnect and
sign in again to start a fresh desktop.

This separates desktop preferences only. Both sessions use the same Linux
account and share files, including wallpaper images and application data.

```bash
./scripts/virtual-desktop.sh --pam --control --address 192.168.1.19 --port 3390 \
  --cert certs-lan/server.crt --key certs-lan/server.key --verbose
```

### Connect from Windows

Open [QilanteRDP.rdp](scripts/QilanteRDP.rdp) on Windows or run
`mstsc /v:192.168.1.19:3390 /f /prompt`. Enter the Linux username and password
on every connection. If credentials are incomplete, the server shows Username
and Password. A supplied username is prefilled. Press Tab or click to switch
fields. Returning to Username selects it for replacement and clears the password.
Enter advances to Password or submits the login. Escape cancels the connection.
Only the Linux account running the server can sign in.
The sign-in screen always uses 1280×720 and times out after 90 seconds. It uses the reported keyboard layout
(US, UK, Spanish, Latin American, German, French or Italian) with US fallback.
The desktop stays inaccessible until PAM approves the login.

### Private Plasma resolution

The first authenticated client sets the Plasma desktop size. Fullscreen uses
the resolution requested by Windows. Each axis supports 64 to 8192 pixels.
For an invalid request the server uses the configured width and height.
On reconnect, the server uses Python 3 and `kscreen-doctor` to switch the
private KWin virtual output to the client resolution while keeping apps open.
If another viewer is connected or the mode is unavailable, the desktop fits
inside the requested size with black margins to preserve its proportions.
For single-monitor PAM sessions, clients that send RDP Display Control
updates can resize the desktop without reconnecting. During sign-in the
server saves the requested size and applies it after authentication.
For example, use `+dynamic-resolution` with `xfreerdp3`. The server waits
for the resize to settle, rounds dimensions down to even pixels and accepts
sizes from 200×200 through 8192×4096. This requires a build with FreeRDP
Display Control and RDPGFX server support. Multi-monitor layouts and clients
that only scale their local window still require a reconnect to change resolution.


## Clipboard

Requires `wl-clipboard` (`wl-paste` / `wl-copy`).

| Distro | Install |
|--------|---------|
| Ubuntu/Debian | `sudo apt install wl-clipboard` |
| Fedora | `sudo dnf install wl-clipboard` |
| Arch | `sudo pacman -S wl-clipboard` |

Run in a Wayland session
with client clipboard redirection enabled in your RDP client. Unicode text
only (UTF-8 ↔ UTF-16LE via CF_UNICODETEXT).

Test with:

    ctest --test-dir build -R clipboard --output-on-failure
## Desktop Sound

Without `--audio`, the server skips sound redirection.
Private desktops then set `SDL_AUDIODRIVER` and `SDL_AUDIO_DRIVER` to `dummy`,
so apps start without audio. Private Plasma sessions
discard default ALSA playback and launch Flatpak Chrome from the menu with
audio output disabled. Apps using their own audio backends may still probe
for devices.

QilanteRDP `./launch.sh --audio` creates a temporary `pactl module-null-sink` in Plasma.
Select it as the output device in your applications. The sink is removed at shutdown.
The host PipeWire is shared, so other applications may also route audio there.

`scripts/current-desktop.sh --audio` captures the shared default output.

Requires GStreamer `pulsesrc` and the rdpsnd v8 client.
Optional GStreamer libav plugins support `avenc_aac` at 96 kbps and `avenc_adpcm_ms`.
The server prefers AAC, then Microsoft ADPCM, and falls back to PCM.
After connecting with `mstsc`, check the server log for `Sound: selected codec`.
Audio plays on this computer.

## Verbose Logging

```bash
QILANTE_LOG_FILE="$HOME/qilanterdp.log" ./launch.sh
```

`launch.sh` already passes `--verbose`, which also streams session stats to your console.

**File handling**
- Use an absolute path to a regular file owned by you, mode `0600` (created if absent). Symlinks, foreign owners, or unsafe paths abort startup.
- Logs append across restarts. A soft cap of 8 MiB is reached and logging stops until you truncate the file.

**Contents**
Curated events only, with UTC timestamps, PID, and TID — sign-in, first frame, and lifecycle markers. Credentials are never recorded.

Review the log before sharing it.

Originally developed by Qilante SIA as part of its research
and development activities.

## License

Licensed under the Apache License 2.0.

## About Qilante

https://qilante.com
