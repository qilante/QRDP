#!/usr/bin/env bash
# Host integration benchmark. Both the video and the decoder use isolated X servers.
set -euo pipefail
cd "$(dirname "$0")/.."
dir=$(mktemp -d)
children=()
cleanup() {
    for pid in "${children[@]}"; do kill "$pid" 2>/dev/null || true; wait "$pid" 2>/dev/null || true; done
    rm -rf "$dir"
}
trap cleanup EXIT
width=${1:-2560}
height=${2:-1440}
mode=${3:-nvenc}
xvfb=$(command -v Xvfb || echo "$PWD/.deps/xvfb/usr/bin/Xvfb")
export XAUTHORITY="$dir/authority"
unset DISPLAY WAYLAND_DISPLAY
touch "$XAUTHORITY"
cookie=$(mcookie)
xauth -q add :0 . "$cookie"
for screen in source client; do
    "$xvfb" -displayfd 3 -screen 0 "${width}x${height}x24" -auth "$XAUTHORITY" -nolisten tcp -noreset 3>"$dir/$screen" &
    children=("$!" "${children[@]}")
    for ((i=0;i<100;i++)); do [[ -s $dir/$screen ]] && break; sleep .05; done
    read -r number <"$dir/$screen"
    [[ $number =~ ^[0-9]+$ ]]
    xauth -q add ":$number" . "$cookie"
done
export DISPLAY=:$(cat "$dir/source") QILANTE_XVFB_DISPLAY=:$(cat "$dir/source")
unset QILANTE_KWIN_PID QILANTE_PAM_SESSION
gst-launch-1.0 -q videotestsrc is-live=true pattern=smpte horizontal-speed=7 ! "video/x-raw,width=$width,height=$height,framerate=60/1" ! videoconvert ! ximagesink sync=false &
children=("$!" "${children[@]}")
bash scripts/generate-self-signed-cert.sh "$dir" 2>/dev/null
opts=()
if [[ $mode != cpu ]]; then opts+=(--nvenc); fi
if [[ $mode == fallback ]]; then export CUDA_VISIBLE_DEVICES=-1; fi
stdbuf -oL build-host/qilanterdp --virtual-desktop --verbose --port 43392 --cert "$dir/server.crt" --key "$dir/server.key" \
    --username test --password secret --width "$width" --height "$height" "${opts[@]}" >"$dir/server.log" 2>&1 &
server=$!
children=("$server" "${children[@]}")
sleep .8
export DISPLAY=:$(cat "$dir/client")
xfreerdp3 /v:127.0.0.1:43392 /u:test /p:secret /sec:tls /cert:ignore /size:"${width}x${height}" +nsc /gfx:AVC420 /bpp:32 /f +clipboard >"$dir/client.log" 2>&1 &
client=$!
children=("$client" "${children[@]}")
sleep 3
for sample in 1 2; do
    if ! kill -0 "$client" || ! kill -0 "$server"; then tail -20 "$dir/"*.log; exit 1; fi
    import -window root -resize 480x "$dir/$sample.png"
    sleep .25
done
sleep 3
grep -E 'Stream |NVENC|Capture |ERROR|WARNING' "$dir/server.log" || true
ps -p "$server" -o pcpu,rss
if [[ $mode == nvenc ]]; then grep -q 'Stream NVENC' "$dir/server.log"; fi
if [[ $mode == fallback ]]; then grep -q 'Stream CPU' "$dir/server.log"; fi
# Both halves of a wide desktop must contain actual moving content.
for half in West East; do
    for sample in 1 2; do
        magick "$dir/$sample.png" -gravity "$half" -crop 50%x100%+0+0 +repage "$dir/half$sample.png"
        magick "$dir/half$sample.png" -format '%[fx:standard_deviation]' info: | awk '$1 > 0.04 {ok=1} END{exit !ok}'
    done
    magick "$dir/half1.png" "$dir/half2.png" -compose difference -composite -format '%[fx:mean]' info: | awk '$1 > 0.001 {ok=1} END{exit !ok}'
done
echo "$mode ${width}x$height video passed"
