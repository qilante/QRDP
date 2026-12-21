#!/usr/bin/env bash
set -eu
cleanup() { rm -rf "$host"; }
trap cleanup EXIT
host=$(mktemp -d)
export XDG_CONFIG_HOME="$host/qilanterdp/plasma-v2"
remote="$XDG_CONFIG_HOME"
mkdir -p "$remote"
echo blue > "$host/colors"
ln -s "$host/colors" "$host/kdeglobals"
echo panel > "$host/plasmashellrc"
touch "$host/other"
echo old > "$remote/plasmarc"
echo new > "$host/plasmarc"
bash scripts/seed-plasma.sh
cmp "$host/kdeglobals" "$remote/kdeglobals"
cmp "$host/plasmashellrc" "$remote/plasmashellrc"
[[ ! -L "$remote/kdeglobals" ]]
[[ ! -e "$remote/other" ]]
grep old "$remote/plasmarc"
echo red > "$remote/kdeglobals"
grep blue "$host/colors"
echo green > "$host/colors"
rm "$remote/plasmashellrc"
bash scripts/seed-plasma.sh
grep red "$remote/kdeglobals"
[[ ! -e "$remote/plasmashellrc" ]]

# Appearance migration is one-time and never clobbers existing entries.
app="$host/qilanterdp/plasma-appearance"
mkdir -p "$app" "$host/kdedefaults" "$host/gtk-3.0" "$host/gtk-4.0"
touch "$app/.initialized"
echo 'XDG_DOWNLOAD_DIR="$HOME/Downloads"' > "$host/user-dirs.dirs"

echo win > "$host/kdedefaults/kwinrc"
echo pkg > "$host/kdedefaults/package"
printf '[Icons]\nTheme=breeze\n' > "$host/kdedefaults/kdeglobals"
echo g3 > "$host/gtk-3.0/settings.ini"
echo g4 > "$host/gtk-4.0/settings.ini"

# gtk-4.0 is a symlink to its own separate, empty directory: seeding must
# keep the link itself and must never touch the host copy.
mkdir -p "$app/gtk-4.0-target"
ln -s "$app/gtk-4.0-target" "$app/gtk-4.0"

XDG_CONFIG_HOME="$app" bash scripts/seed-plasma.sh
cmp "$host/user-dirs.dirs" "$app/user-dirs.dirs"
echo 'XDG_DOWNLOAD_DIR="$HOME/Custom"' > "$app/user-dirs.dirs"
XDG_CONFIG_HOME="$app" bash scripts/seed-plasma.sh
grep -Fxq 'XDG_DOWNLOAD_DIR="$HOME/Custom"' "$app/user-dirs.dirs"

cmp "$host/kdedefaults/kwinrc"     "$app/kdedefaults/kwinrc"
cmp "$host/kdedefaults/package"    "$app/kdedefaults/package"
cmp "$host/kdedefaults/kdeglobals" "$app/kdedefaults/kdeglobals"
grep -q 'Theme=breeze' "$app/kdedefaults/kdeglobals"
cmp "$host/gtk-3.0/settings.ini" "$app/gtk-3.0/settings.ini"
[[ -z $(ls -A "$app/gtk-4.0-target") ]]
[[ -e "$app/.appearance-v1" ]]
[[ -L "$app/gtk-4.0" ]]

echo mine > "$app/gtk-3.0/settings.ini"
rm "$app/.appearance-v1"
XDG_CONFIG_HOME="$app" bash scripts/seed-plasma.sh
grep mine "$app/gtk-3.0/settings.ini"
[[ -z $(ls -A "$app/gtk-4.0-target") ]]
[[ -e "$app/.appearance-v1" ]]
[[ ! -e "$app/missing" ]]
