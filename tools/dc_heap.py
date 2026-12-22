# The live heap (dc_heap.txt from GT3R_DC_DUMP_FRAME) grouped by the first game function above the standard library:
#   python3 tools/dc_heap.py dc_heap.txt build/linux/gt3r [callers shown] [lines]
import collections, subprocess, sys
dump, exe = sys.argv[1], sys.argv[2]
depth = int(sys.argv[3]) if len(sys.argv) > 3 else 1
rows = []
addrs = set()
for line in open(dump):
    f = line.split()
    n, at = int(f[0]), [int(a, 16) for a in f[1:] if a != "0"]
    rows.append((n, at))
    addrs.update(at)
addrs = sorted(addrs)
out = subprocess.run(["addr2line", "-f", "-C", "-e", exe] + ["%x" % (a - 1) for a in addrs],
                     capture_output=True, text=True).stdout.split("\n")
name = {a: out[2 * i] for i, a in enumerate(addrs)}
skip = ("std::", "operator new", "__gnu_cxx", "void std::", "gt3r::Bytes", "??", "__", "malloc", "take(")
def owner(at):
    names = [name[a] for a in at]
    keep = [x for x in names if not x.startswith(skip) and "std::" not in x.split("(")[0][:12]]
    keep = [x.split("(")[0] for x in keep]
    return " < ".join(keep[:depth]) if keep else (names[0].split("(")[0] if names else "?")
by = collections.Counter(); cnt = collections.Counter()
for n, at in rows:
    o = owner(at); by[o] += n; cnt[o] += 1
total = sum(by.values())
print(f"{total >> 10} KB in {len(rows)} blocks")
for o, n in by.most_common(int(sys.argv[4]) if len(sys.argv) > 4 else 40):
    print(f"{n >> 10:6} KB {cnt[o]:7}  {o[:150]}")
