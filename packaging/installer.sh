#!/bin/bash
set -Eeuo pipefail
export PATH=/usr/sbin:/usr/bin:/sbin:/bin LC_ALL=C
unset LD_LIBRARY_PATH LD_PRELOAD TAR_OPTIONS GZIP
umask 022
version=@VERSION@
app=/opt/qilanterdp
action=
yes=no
die() { echo "QilanteRDP: $*" >&2; exit 1; }
for arg in "$@"; do
    case $arg in
        --unattended|--yes|-y) yes=yes ;;
        --check|--install|--upgrade|--uninstall|--version)
            [[ -z $action ]] || die "Choose one action"
            action=$arg ;;
        --help) echo "Usage: $0 [--check|--install|--upgrade|--uninstall|--version] [--unattended]"; exit ;;
        *) die "Unknown option $arg" ;;
    esac
done
action=${action:---install}
if [[ $action == --version ]]; then echo "$version"; exit; fi
[[ $(uname -sm) == 'Linux x86_64' ]] || die "Requires Linux x86_64"
for tool in getconf tr tar gzip sha256sum tail flock mktemp mkdir rm cp mv readlink date tee; do
    command -v "$tool" >/dev/null || die "Missing $tool"
done
read -r libc major minor < <(getconf GNU_LIBC_VERSION | tr . ' ')
[[ $libc == glibc && $major == 2 && $minor -ge 36 ]] || die "Requires glibc >= 2.36"
echo "Desktop sharing requires a logged-in user, host PAM policy, and X11 or Wayland with D-Bus, PipeWire and a RemoteDesktop portal."
command -v systemctl >/dev/null || echo "No systemctl found. Use qilanterdp-share directly."
tmp=$(mktemp -d /tmp/qilanterdp.XXXXXXXX)
backup=
committed=no
created=()
saved=()
finish() {
    status=$?
    trap - EXIT INT TERM HUP
    set +e
    if [[ -n $backup && $committed == no ]]; then
        echo "Rolling back $action"
        for path in "${created[@]}"; do rm -rf -- "$path"; done
        for path in "${saved[@]}"; do
            [[ -e $backup$path || -L $backup$path ]] || continue
            mv -T "$backup$path" "$path" || { echo "Restore $backup$path manually"; backup_failed=yes; }
        done
    fi
    if [[ -n $backup && ! ${backup_failed:-} ]]; then rm -rf "$backup"; fi
    rm -rf "$tmp"
    exit "$status"
}
trap finish EXIT
trap 'exit 130' INT TERM HUP
tail -n +@LINE@ "$0" > "$tmp/archive"
[[ $(sha256sum < "$tmp/archive") == '@HASH@  -' ]] || die "Corrupt bundle"
tar -xzf "$tmp/archive" -C "$tmp" --no-same-owner
if [[ $action != --uninstall ]]; then
    "$tmp$app/bin/qilanterdp" --help >/dev/null 2>&1 || die "Cannot load server. Check host libpam.so.0 and executable /tmp"
    "$tmp$app/tools/openssl" version >/dev/null
    if [[ ! -r /etc/pam.d/system-auth && ! -r /etc/pam.d/system-remote-login &&
          ( ! -r /etc/pam.d/common-auth || ! -r /etc/pam.d/common-account ) ]]; then
        echo "No supported PAM login policy found. Desktop sharing will be unavailable." >&2
    fi
fi
if [[ $action == --check ]]; then echo "QilanteRDP $version compatibility and archive checks passed"; exit; fi
(( EUID == 0 )) || die "Run installation as root"
if [[ $yes != yes ]]; then
    read -rp "QilanteRDP $version: $action at $app? [y/N] " answer || exit 1
    [[ $answer == [Yy] || $answer == [Yy]es ]] || exit 1
fi
# Serialize before checking ownership, without leaving a lock file.
exec 9</
flock -n 9 || die "Another installation is running"
if [[ $action == --install ]]; then
    [[ ! -e $app && ! -L $app ]] || die "$app exists. Use --upgrade for bundle installs"
else
    [[ ! -L $app && -f $app/.bundle ]] || die "No bundle installation. Manage DEB installs with dpkg"
fi
links=(@LINKS@)
for path in "${links[@]}"; do
    if [[ -e $path || -L $path ]]; then
        [[ $action != --install && $(readlink "$path") == "$(readlink "$tmp$path")" ]] || die "Conflict at $path"
    fi
done
mkdir -p /var/log /opt
log=$(mktemp /var/log/qilanterdp.XXXXXXXX)
echo "Log: $log"
exec > >(tee -a "$log") 2>&1
echo "$(date -u) $action QilanteRDP $version"
backup=$(mktemp -d /opt/.qilanterdp.XXXXXXXX)
for path in "${links[@]}" "$app"; do
    if [[ -e $path || -L $path ]]; then
        mkdir -p "$backup${path%/*}"
        saved+=("$path")
        mv -T "$path" "$backup$path"
    fi
done
if [[ $action != --uninstall ]]; then
    for path in "$app" "${links[@]}"; do
        mkdir -p "${path%/*}"
        created+=("$path")
        cp -aT "$tmp$path" "$path"
        echo "Installed $path"
    done
    /usr/bin/qilanterdp --help >/dev/null 2>&1 || die "Installed launcher failed"
fi
committed=yes
echo "Completed $action. Run systemctl --user daemon-reload in active sessions."
exit 0
