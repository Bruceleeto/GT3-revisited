#!/bin/bash
# The same race steps on the PC and the Dreamcast, side by side: pc/shots/cmp_<step>.png is PC, Dreamcast and their
# difference. The PC races (the AI driving, chase camera, no HUD) and saves each step's frame with its camera and cars
# (pc_<step>.png.txt); the Dreamcast ELF in Flycast draws those same scenes (src/platform/dc/main_dc.cpp).
#   tools/compare_frames.sh [step...]        (default 600 1200; EVENT=AECT0001, FLYCAST=./testcast)
cd "$(dirname "$0")/.." || exit 1
[ $# -gt 0 ] || set -- 600 1200
steps=$(printf '%s\n' "$@" | sort -n)
shots=pc/shots
logs=build/logs
disc=${DISC:-$(ls disc/*.iso | head -n1)}
mkdir -p "$shots" "$logs"
trap 'rm -f "$shots/frames.txt"' EXIT # its presence puts the ELF in this mode
for s in $steps; do
    n=$(printf %04d "$s")
    rm -f "$shots/pc_$n.png" "$shots/pc_$n.png.txt" "$shots/dc_$n.ppm" "$shots/cmp_$n.png"
    GT3R_RACE=event=${EVENT:-AECT0001},auto=1,cam=1,hud=0 GT3R_SHOT_STEP=$s \
        timeout 90 build/linux/gt3r "$disc" --screen race --shot "$shots/pc_$n.png" > "$logs/cmp_pc_$n.log" 2>&1 &
done
wait
echo $steps > "$shots/frames.txt"
# framebuffer emulation: without it Flycast keeps the picture out of VRAM
"${FLYCAST:-./testcast}" -config config:rend.EmulateFramebuffer=yes gt3r.elf > "$logs/cmp_dc.log" 2>&1 &
dc=$!
last=dc_$(printf %04d "$(echo "$steps" | tail -1)").ppm
for _ in $(seq 120); do # the ELF prints the shot once its file is closed
    grep -q "shot: .*$last" "$logs/cmp_dc.log" && break
    kill -0 $dc 2>/dev/null || break
    sleep .5
done
kill $dc 2>/dev/null
wait
python3 -I tools/compare_frames.py "$shots" $steps
