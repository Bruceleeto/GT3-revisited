#!/bin/bash
# The game's frames on the PC (2D renderer alone, fresh settings) and the Dreamcast (gt3r.elf in Flycast) with the same
# key presses, side by side: pc/shots/cmp_menu_<frame>.png is PC, Dreamcast and their difference.
#   [KEYS='<GT3R_POINTER_SCRIPT steps>'] tools/menu_compare.sh frame...       (keys: App::pointer_script)
cd "$(dirname "$0")/.." || exit 1
[ $# -gt 0 ] || { echo "frames?"; exit 1; }
shots=pc/shots
disc=${DISC:-$(ls disc/*.iso | head -n1)}
mkdir -p "$shots" build/logs
user=$(mktemp -d)
for f in "$@"; do
    n=$(printf %05d "$f")
    XDG_DATA_HOME=$user/$f XDG_CONFIG_HOME=$user/$f GT3R_SKIP_MOVIES=1 GT3R_SHOT_FRAME=$f GT3R_POINTER_SCRIPT=$KEYS \
        timeout 40 build/linux/gt3r "$disc" --no-gpu --shot "$shots/pcmenu_$n.png" > "build/logs/pcmenu_$n.log" 2>&1 &
done
KEYS=$KEYS SECS=${SECS:-15} tools/dc_shots.sh "$@" > /dev/null
wait
rm -rf "$user"
python3 -I - "$shots" "$@" <<'PY'
import sys
from PIL import Image, ImageChops, ImageStat
shots = sys.argv[1]
for f in sys.argv[2:]:
    n = f"{int(f):05d}"
    try:
        a = Image.open(f"{shots}/pcmenu_{n}.png").convert("RGB").resize((640, 480))
        b = Image.open(f"{shots}/menu_{n}.png").convert("RGB").resize((640, 480))
    except OSError as e:
        print(f"frame {f}: {e}")
        continue
    d = ImageChops.difference(a, b)
    o = Image.new("RGB", (1920, 480))
    for i, im in enumerate((a, b, d)):
        o.paste(im, (640 * i, 0))
    o.save(f"{shots}/cmp_menu_{n}.png")
    print(f"frame {f}: {shots}/cmp_menu_{n}.png, mean difference {sum(ImageStat.Stat(d).mean) / 3:.1f}/255")
PY
