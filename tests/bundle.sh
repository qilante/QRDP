#!/bin/bash
# Run only in a clean disposable container.
set -euo pipefail
bundle=$1
app=/opt/qilanterdp
"$bundle" --version
"$bundle" --check
test ! -e "$app"
cp "$bundle" /tmp/bad
echo corrupt >>/tmp/bad
if bash /tmp/bad --install -y; then exit 1; fi
test ! -e "$app"
printf 'y\n' | "$bundle" --install
qilanterdp-share --help >/dev/null 2>&1
qilanterdp-cert /tmp/test >/dev/null 2>&1
test -s /tmp/test/server.key
while read -r path; do test -f "$path"; done < "$app/manifest"
for file in "$app"/{lib,gst,pipewire,tools,bin,ossl}/* "$app"/spa/*/*; do
    deps=$(ldd "$file")
    if [[ $deps == *"not found"* ]]; then echo "$deps"; exit 1; fi
done
mkdir -p "$HOME/.config/qilanterdp"
echo --audio > "$HOME/.config/qilanterdp/options"
echo sentinel > "$app/.bundle"
# Replace one header line without changing the archive line offset.
sed '/^committed=yes$/s/.*/exit 42/; /^exit 0$/q' "$bundle" >/tmp/fail
tail -n +$(( $(wc -l </tmp/fail) + 1 )) "$bundle" >>/tmp/fail
bash /tmp/fail --upgrade -y && exit 1 || test "$?" = 42
grep -qx sentinel "$app/.bundle"
qilanterdp --help >/dev/null 2>&1
"$bundle" --upgrade -y
grep -qx -- --audio "$HOME/.config/qilanterdp/options"
cp "$app/manifest" /tmp/paths
"$bundle" --uninstall -y
while read -r path; do [[ ! -e $path && ! -L $path ]]; done </tmp/paths
test ! -e "$app"
echo PASS
