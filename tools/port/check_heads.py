"""check_heads.py EXE SRC_DIR - every kX = 0x..; + kXHead[] = {...} pair and every
Site/{0xRVA, {bytes}} in the source must match the exe's bytes at that RVA."""
import re, sys, pathlib, pefile
pe = pefile.PE(sys.argv[1], fast_load=True); data = open(sys.argv[1], "rb").read()
def at(rva, n): o = pe.get_offset_from_rva(rva); return data[o:o + n]
bad = ok = 0
for p in pathlib.Path(sys.argv[2]).rglob("*.[ch]*"):
    t = p.read_text(encoding="utf-8", errors="replace")
    vals = {m[1]: int(m[2], 16) for m in re.finditer(r"\b(k\w+)\s*=\s*(0x[0-9A-Fa-f]+)\s*;", t)}
    pairs = [(m[1], vals.get(m[1]), m[2]) for m in re.finditer(r"\b(k\w+?)Head\[\]\s*=\s*\{([^}]*)\}", t)]
    pairs += [(m[1], int(m[2], 16), m[3]) for m in re.finditer(r"\b(k\w+)\s*=\s*\{\s*(0x[0-9A-Fa-f]+)\s*,\s*\{([^}]*)\}", t, re.S)]
    for name, rva, body in pairs:
        if rva is None: print("?? no address for", name, p); bad += 1; continue
        want = bytes(int(x, 16) for x in re.findall(r"0x[0-9A-Fa-f]+", body))
        got = at(rva, len(want))
        if got == want: ok += 1
        else: bad += 1; print(f"MISMATCH {p.name} {name} @0x{rva:X}\n  want {want.hex(' ')}\n  got  {got.hex(' ')}")
print(f"heads ok {ok} bad {bad}")
