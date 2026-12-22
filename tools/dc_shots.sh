#!/bin/bash
# The Dreamcast game's frames: gt3r.elf in Flycast, unpaced, saving the frames listed (src/platform/dc/sdl_dc.cpp)
# as pc/shots/menu_<frame>.png. Stops after the last one or SECS seconds (default 12).
#   [KEYS='<GT3R_POINTER_SCRIPT steps>'] [PAD=<frame>:<button>,...] tools/dc_shots.sh frame...   (KEYS: App::pointer_script; FLYCAST=./testcast)
cd "$(dirname "$0")/.." || exit 1
shots=pc/shots
mkdir -p "$shots" build/logs
rm -rf "$shots/user" && mkdir -p "$shots/user" # (a check run's saves: fresh each time)
echo "$@" > "$shots/menu_frames.txt"
if [ -n "$KEYS" ]; then echo "$KEYS" > "$shots/keys.txt"; else rm -f "$shots/keys.txt"; fi
if [ -n "$PAD" ]; then echo "$PAD" > "$shots/pad.txt"; else rm -f "$shots/pad.txt"; fi
for f in "$@"; do rm -f "$shots/menu_$(printf %05d "$f").ppm"; done
last=menu_$(printf %05d "$(printf '%s\n' "$@" | sort -n | tail -1)").ppm
"${FLYCAST:-./testcast}" -config config:rend.EmulateFramebuffer=yes -config config:rend.vsync=no \
    -config config:rend.FramePacing=no gt3r.elf > build/logs/dc_shots.log 2>&1 &
fc=$!
for _ in $(seq $((${SECS:-12} * 4))); do
    grep -aq "shot: .*$last" build/logs/dc_shots.log && break
    kill -0 $fc 2>/dev/null || break
    sleep .25
done
kill $fc 2>/dev/null
wait 2>/dev/null
rm -f "$shots/menu_frames.txt" "$shots/keys.txt" "$shots/pad.txt"
for f in "$@"; do
    p=$shots/menu_$(printf %05d "$f")
    [ -f "$p.ppm" ] && python3 -I -c "import sys; from PIL import Image; Image.open(sys.argv[1]).save(sys.argv[2])" "$p.ppm" "$p.png" && echo "$p.png"
done
