#!/usr/bin/env bash
# Start a private desktop and RDP listener as the current user.
set -euo pipefail
umask 077
root=$(cd "$(dirname "$0")/.." && pwd)
if [[ -f /.flatpak-info ]]; then
    exec flatpak-spawn --host "$root/scripts/virtual-desktop.sh" "$@"
fi
server="$root/build-host/qilanterdp"
[[ -x $server ]] || server="$root/build/qilanterdp"
desktop=${QILANTE_DESKTOP:-plasma}
case "$desktop" in
    plasma) tools=(flock kwin_wayland_wrapper Xwayland plasmashell dbus-update-activation-environment) ;;
    openbox)
        tools=(openbox xterm python3 xprop xauth mcookie xdpyinfo)
        xvfb=$(command -v Xvfb || echo "$root/.deps/xvfb/usr/bin/Xvfb")
        [[ -x $xvfb ]] || { echo "Install Xvfb" >&2; exit 1; }
        ;;
    *) echo "Choose plasma or openbox" >&2; exit 1 ;;
esac
for tool in dbus-daemon "${tools[@]}"; do
    command -v "$tool" >/dev/null || { echo "Missing $tool" >&2; exit 1; }
done
width=1280
height=720
pam=0
audio=0
args=("$@")
while (($#)); do
    case "$1" in
        -w|--width) width=${2:?Missing width}; shift ;;
        -h|--height) height=${2:?Missing height}; shift ;;
        --pam) pam=1 ;;
        --audio) audio=1 ;;
        --help) exec "$server" --help ;;
    esac
    shift
done
for size in "$width" "$height"; do
    [[ $size =~ ^[1-9][0-9]{1,3}$ ]] && ((size >= 64 && size <= 8192)) ||
        { echo "Invalid desktop size" >&2; exit 1; }
done

if ((pam)) && [[ $desktop != plasma || $EUID == 0 ]]; then
    echo "--pam requires an unprivileged Plasma user" >&2
    exit 1
fi

if ((!audio)); then
    export SDL_AUDIODRIVER=dummy SDL_AUDIO_DRIVER=dummy
fi

original=$(declare -p XDG_RUNTIME_DIR XDG_DATA_DIRS XDG_CONFIG_DIRS XDG_CONFIG_HOME XDG_CACHE_HOME PULSE_SERVER 2>/dev/null || true)
pam_restart_status=$((128 + $(kill -l USR1)))

dir=$(mktemp -d "${XDG_RUNTIME_DIR:-/tmp}/qilante.XXXXXXXX")
children=()
cleanup() {
    trap - EXIT INT TERM
    for pid in "${children[@]}"; do kill "$pid" 2>/dev/null || true; done
    wait || true
    if [[ -n ${audio_module:-} ]]; then pactl unload-module "$audio_module" || true; fi
    rm -rf "$dir"
}
trap cleanup EXIT
trap 'exit 130' INT TERM
unset WAYLAND_DISPLAY SESSION_MANAGER DBUS_SESSION_BUS_ADDRESS XDG_ACTIVATION_TOKEN
unset QILANTE_PAM_SESSION QILANTE_KWIN_PID QILANTE_XVFB_DISPLAY WAYLAND_SOCKET DISPLAY XAUTHORITY PAM_KWALLET5_LOGIN
if [[ $desktop == plasma ]]; then
    profile=plasma-v2
    if ((pam)); then profile=plasma-pam-v2; fi
    plasma_profile_path() {
        local base=$1
        local profile=$2
        case "$base" in
            */qilanterdp/plasma|*/qilanterdp/plasma-pam|*/qilanterdp/plasma-v2|*/qilanterdp/plasma-pam-v2)
                base=${base%/qilanterdp/*}
                ;;
        esac
        printf '%s/qilanterdp/%s' "$base" "$profile"
    }

    export XDG_CONFIG_HOME="$(plasma_profile_path "${XDG_CONFIG_HOME:-$HOME/.config}" "$profile")"
    export XDG_CACHE_HOME="$(plasma_profile_path "${XDG_CACHE_HOME:-$HOME/.cache}" "$profile")"
    export PIPEWIRE_RUNTIME_DIR="${PIPEWIRE_RUNTIME_DIR:-${XDG_RUNTIME_DIR:?Run in a logged-in user session}}"
    if ((audio)) && [[ -z ${PULSE_SERVER:-} && -S $PIPEWIRE_RUNTIME_DIR/pulse/native ]]; then export PULSE_SERVER="unix:$PIPEWIRE_RUNTIME_DIR/pulse/native"; fi
    if ((audio)); then
      audio_module=$(pactl load-module module-null-sink \
        sink_name="qilante_$$" \
        sink_properties="device.description=QilanteRDP" \
        rate=48000 channels=2) || {
        echo "FATAL: pactl load-module module-null-sink failed" >&2
        exit 1
      }
      export PULSE_SINK="qilante_$$"
      export QILANTE_AUDIO_SOURCE="qilante_$$"'.monitor'
    else
      unset PULSE_SERVER PULSE_SINK PULSE_SOURCE QILANTE_AUDIO_SOURCE
      # Keep native ALSA playback off the host PulseAudio bridge.
      echo 'pcm.!default { type null }' > "$dir/alsa.conf"
      export ALSA_CONFIG_PATH="$dir/alsa.conf"

      # Flatpak Chrome uses its own ALSA configuration. Override its menu
      # actions only inside this session, leaving the installed entry intact.
      IFS=: read -ra data_dirs <<< "${XDG_DATA_DIRS:-/usr/local/share:/usr/share}"
      for data_dir in "${data_dirs[@]}"; do
        entry="$data_dir/applications/com.google.Chrome.desktop"
        [[ -r $entry ]] || continue
        mkdir -p "$dir/share/applications"
        sed -E '/^Exec=.*flatpak run /s/ com[.]google[.]Chrome( |$)/ com.google.Chrome --disable-audio-output\1/' \
          "$entry" > "$dir/share/applications/com.google.Chrome.desktop"
        export XDG_DATA_DIRS="$dir/share:${XDG_DATA_DIRS:-/usr/local/share:/usr/share}"
        break
      done
    fi
    
    export XDG_RUNTIME_DIR="$dir" XDG_SESSION_TYPE=wayland XDG_CURRENT_DESKTOP=KDE
    unset KWIN_WAYLAND_NO_XAUTHORITY
    # Directly launching plasmashell skips startplasma's menu selection.
    export XDG_MENU_PREFIX=plasma-
    export WAYLAND_DISPLAY=wayland-qilante
    if ! command -v wl-copy >/dev/null || ! command -v wl-paste >/dev/null; then
        echo "ERROR: Install wl-clipboard (wl-copy and wl-paste) to run Plasma sessions." >&2
        exit 1
    fi
    # The wrapper allocates its own Wayland socket and Xauthority cookie.
    # Publish a stable alias only after KWin has initialized both displays.
    cat > "$dir/start-plasma" <<'SESSION'
#!/bin/bash
set -eu
cd "$XDG_RUNTIME_DIR"
[[ $WAYLAND_DISPLAY =~ ^wayland-[0-9]+$ && -S $WAYLAND_DISPLAY ]]
[[ -n ${DISPLAY:-} && -f ${XAUTHORITY:-} ]]
ln -sfn "$WAYLAND_DISPLAY" wayland-qilante
dbus-update-activation-environment DISPLAY XAUTHORITY WAYLAND_DISPLAY XDG_MENU_PREFIX XDG_DATA_DIRS
# A previous session may have cached an empty application tree.
if command -v kbuildsycoca6 >/dev/null; then
    kbuildsycoca6 --noincremental || echo "Could not refresh the Plasma application menu" >&2
fi
cd "$HOME"
if [[ -x $XDG_RUNTIME_DIR/session ]]; then exec "$XDG_RUNTIME_DIR/session"; fi
exec /usr/bin/plasmashell
SESSION
    chmod 700 "$dir/start-plasma"
    export KDE_FULL_SESSION=true KDE_SESSION_VERSION=6
    unset QT_QPA_PLATFORM GDK_BACKEND XDG_SESSION_ID XDG_SEAT XDG_VTNR
    mkdir -p "$XDG_CONFIG_HOME" "$XDG_CACHE_HOME"
    bash "$root/scripts/seed-plasma.sh"
    export XDG_CONFIG_DIRS="$XDG_CONFIG_HOME/kdedefaults:${XDG_CONFIG_DIRS:-/etc/xdg}"
    export QT_QPA_PLATFORMTHEME="${QT_QPA_PLATFORMTHEME:-kde}"
else
    export XDG_SESSION_TYPE=x11 XDG_CURRENT_DESKTOP=Openbox QT_QPA_PLATFORM=xcb GDK_BACKEND=x11
    export XAUTHORITY="$dir/authority"
    touch "$XAUTHORITY"
    cookie=$(mcookie)
    # Xvfb reads the cookie at startup. Add the chosen display number for clients below.
    printf 'add :0 . %s\n' "$cookie" | xauth -q
    "$xvfb" -displayfd 3 -screen 0 "${width}x${height}x24" -nolisten tcp -noreset \
        -auth "$XAUTHORITY" 3>"$dir/display" &
    children+=("$!")
    for ((i=0;i<100;i++)); do
        [[ -s $dir/display ]] && break
        kill -0 "${children[0]}" || exit 1
        sleep .05
    done
    read -r number <"$dir/display"
    [[ $number =~ ^[0-9]+$ ]] || exit 1
    export DISPLAY=":$number" QILANTE_XVFB_DISPLAY=":$number"
    printf 'add %s . %s\n' "$DISPLAY" "$cookie" | xauth -q
    unset cookie
    xdpyinfo >/dev/null
fi
dbus-daemon --session --fork --print-address=1 --print-pid=3 3>"$dir/bus.pid" >"$dir/bus.addr"
children+=("$(cat "$dir/bus.pid")")
export DBUS_SESSION_BUS_ADDRESS="$(cat "$dir/bus.addr")"
if [[ $desktop == plasma ]]; then
    if ((pam)); then
        mkdir "$dir/pam.d"
        cp "$root/scripts/qilanterdp.pam" "$dir/pam.d/qilanterdp"
        for policy in system-remote-login system-login system-auth other; do
            [[ -r /etc/pam.d/$policy ]] || { echo "Missing PAM policy $policy" >&2; exit 1; }
            ln -s "/etc/pam.d/$policy" "$dir/pam.d/$policy"
        done
        export QILANTE_PAM_SESSION=1
        export QILANTE_RESIZE_HELPER="$root/scripts/resize-plasma.py"
        "$server" --virtual-desktop "${args[@]}" &
        rdp=$!
        children+=("$rdp")
        status=0
        wait "$rdp" || status=$?
        unset "children[${#children[@]}-1]"
        if ((status == pam_restart_status)); then
            cleanup
            unset XDG_RUNTIME_DIR XDG_DATA_DIRS XDG_CONFIG_DIRS XDG_CONFIG_HOME XDG_CACHE_HOME PULSE_SERVER
            eval "$original"
            exec bash "$root/scripts/virtual-desktop.sh" "${args[@]}"
        fi
        exit "$status"
    fi
    KWIN_DISABLE_VULKAN=1 kwin_wayland_wrapper --virtual --xwayland \
        --width "$width" --height "$height" --exit-with-session "$dir/start-plasma" &
    wm=$!
    export QILANTE_KWIN_PID="$wm"
    children+=("$wm")
    for ((i=0;i<200;i++)); do
        [[ -S $dir/wayland-qilante ]] && break
        kill -0 "$wm" || exit 1
        sleep .05
    done
    [[ -S $dir/wayland-qilante ]] || { echo "KWin startup timed out" >&2; exit 1; }
    echo "Private Plasma Wayland desktop on $WAYLAND_DISPLAY (${width}x${height})"
else
    openbox --sm-disable &
    wm=$!
    children+=("$wm")
    export XMODIFIERS=@im=none
    for ((i=0;i<100;i++)); do
        if xprop -root _NET_SUPPORTING_WM_CHECK | grep -q "window id #"; then break; fi
        kill -0 "$wm" || exit 1
        sleep .05
    done
    python3 "$root/scripts/desktop.py" "$width" "$height" &
    panel=$!
    children+=("$panel")
    echo "Private Openbox desktop on $DISPLAY (${width}x${height})"
fi
"$server" --virtual-desktop "${args[@]}" &
rdp=$!
children+=("$rdp")
if [[ $desktop == plasma ]]; then
    wait -n "$rdp" "$wm"
else
    wait -n "$rdp" "$wm" "${children[0]}" "$panel"
fi
