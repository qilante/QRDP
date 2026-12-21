#!/bin/bash
set -eu
t=$(mktemp -d)
trap 'rm -rf "$t"' EXIT
mkdir "$t"/{scripts,build-host,bin,pam,run}
sed -e "/flatpak-info/,+2d" -e "/EUID == 0/,+3d" -e "s#/etc/pam.d#$t/pam#g" scripts/virtual-desktop.sh > "$t/scripts/virtual-desktop.sh"
touch "$t/scripts/seed-plasma.sh" "$t/scripts/qilanterdp.pam" "$t/pam/system-remote-login" "$t/pam/system-login" "$t/pam/system-auth" "$t/pam/other"
ln -s /usr/bin/true "$t/bin/kwin_wayland_wrapper"
ln -s /usr/bin/true "$t/bin/Xwayland"
ln -s /usr/bin/true "$t/bin/plasmashell"
ln -s /usr/bin/true "$t/bin/dbus-update-activation-environment"
ln -s /usr/bin/true "$t/bin/wl-copy"
ln -s /usr/bin/true "$t/bin/wl-paste"
printf '%s\n' 'echo 99999999 >&3' > "$t/bin/dbus-daemon"
cat > "$t/build-host/qilanterdp" <<'EOF'
#!/bin/bash
[[ "$*" == "--virtual-desktop --pam" ]] || exit 3
echo "$XDG_RUNTIME_DIR" >> "$LOG"
if [[ $(wc -l < "$LOG") == 1 ]]; then kill -USR1 $$; fi
exit 42
EOF
chmod +x "$t/bin/dbus-daemon" "$t/build-host/qilanterdp"
status=0
env -i LOG="$t/log" HOME="$t" PATH="$t/bin:$PATH" XDG_RUNTIME_DIR="$t/run" timeout 5 bash "$t/scripts/virtual-desktop.sh" --pam || status=$?
[[ $status == 42 && $(sort -u "$t/log" | wc -l) == 2 && -z $(ls -A "$t/run") ]]
