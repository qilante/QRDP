#!/usr/bin/env bash
set -euo pipefail
umask 077
dest=${XDG_CONFIG_HOME:?}

host=$(dirname "$(dirname "$dest")")
exec 9<"$dest"
flock 9

# Seed one file atomically. Never replace anything already at the
# destination: regular file, symlink, or symlinked/real directory.
copy_config() {
  local src=$1 dst=$2 dir tmp
  [[ -f "$src" ]] || return 0
  if [[ -e "$dst" || -L "$dst" ]]; then
    return 0
  fi
  dir=$(dirname "$dst")
  [[ ! -L "$dir" ]] || return 0
  mkdir -p -- "$dir"
  tmp=$(mktemp "$dir/.$(basename "$dst").XXXXXX")
  trap 'rm -f "$tmp"' EXIT
  cat "$src" > "$tmp"
  mv -nT "$tmp" "$dst"
  trap - EXIT
}

# Flatpak resolves xdg-download and other shared folders from this profile.
# Also seed profiles initialized before user directories were included.
copy_config "$host/user-dirs.dirs" "$dest/user-dirs.dirs"

if [[ ! -e "$dest/.initialized" ]]; then
  for name in kdeglobals plasmarc plasmashellrc plasma-org.kde.plasma.desktop-appletsrc breezerc kcminputrc; do
    copy_config "$host/$name" "$dest/$name"
  done
  : > "$dest/.initialized"
fi

# One-time appearance seed. Preserve existing profile settings.
if [[ ! -e "$dest/.appearance-v1" ]]; then
  for name in kdedefaults/{kdeglobals,plasmarc,kwinrc,kcminputrc,package} gtk-{3,4}.0/settings.ini; do
    copy_config "$host/$name" "$dest/$name"
  done
  : > "$dest/.appearance-v1"
fi
