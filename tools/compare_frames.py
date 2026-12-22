"""pc_<step>.png beside dc_<step>.ppm and their difference, as cmp_<step>.png (tools/compare_frames.sh)."""
import sys
from PIL import Image, ImageChops, ImageStat

W, H = 640, 480


def main():
    shots, missing = sys.argv[1], 0
    for step in sys.argv[2:]:
        n = f"{int(step):04d}"
        try:
            pc = Image.open(f"{shots}/pc_{n}.png").convert("RGB").resize((W, H))
            dc = Image.open(f"{shots}/dc_{n}.ppm").convert("RGB").resize((W, H))
        except OSError as e:
            print(f"step {step}: {e}")
            missing = 1
            continue
        diff = ImageChops.difference(pc, dc)
        out = Image.new("RGB", (W * 3, H))
        for i, im in enumerate((pc, dc, diff)):
            out.paste(im, (W * i, 0))
        out.save(f"{shots}/cmp_{n}.png")
        print(f"step {step}: {shots}/cmp_{n}.png, mean difference {sum(ImageStat.Stat(diff).mean) / 3:.1f}/255")
    return missing


sys.exit(main())
