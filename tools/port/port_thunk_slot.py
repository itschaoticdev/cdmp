"""port_thunk_slot.py OLD_EXE NEW_EXE THUNK SLOT

A function in the game's protected section (.trace in 1.0.0.3999, .ecode in 1.0.0.4014) is rewritten
by the protector every build, so it cannot be found by its code. It is reached through a vtable slot
whose entry is a one-jmp thunk in .text. This finds the OLD vtable holding THUNK at SLOT, finds the
NEW vtable by porting its other slot functions (votes), and follows the NEW slot's thunk.

Prints: "thunk 0xOLD -> 0xNEW target 0xOLDT -> 0xNEWT (vtable 0xA -> 0xB, N votes)" or "FAIL: why".
"""
import os, sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cd_port as cp  # noqa: E402

old, new = cp.Image(sys.argv[1]), cp.Image(sys.argv[2])
thunk, slot = int(sys.argv[3], 16), int(sys.argv[4])


def jmp_target(img, rva):
    i = img.insn_at(rva)
    if i is None or i.mnemonic != "jmp": return None
    try: return int(i.op_str, 16) - img.base
    except ValueError: return None


old_t = jmp_target(old, thunk)
if old_t is None: sys.exit(f"FAIL: 0x{thunk:X} is not a jmp thunk in OLD")
qo = np.frombuffer(bytes(old.img)[: len(old.img) // 8 * 8], dtype="<u8")
qn = np.frombuffer(bytes(new.img)[: len(new.img) // 8 * 8], dtype="<u8")
refs = [int(i) * 8 for i in np.nonzero(qo == np.uint64(old.base + thunk))[0]]
vts = [r - 8 * slot for r in refs]
if len(vts) != 1: sys.exit(f"FAIL: thunk 0x{thunk:X} is in {len(vts)} vtables")
vt = vts[0]
votes = {}
for s in range(64):
    try: f = old.u64(vt + 8 * s) - old.base
    except Exception: break
    if not cp.in_code(old, f):
        if s > slot: break
        continue
    if s == slot: continue
    nf, _ = cp.port_function(old, new, f)
    if nf is None: continue
    for i in np.nonzero(qn == np.uint64(new.base + nf))[0]:
        c = int(i) * 8 - 8 * s
        votes[c] = votes.get(c, 0) + 1
best = sorted(votes.items(), key=lambda x: -x[1])
if not best: sys.exit("FAIL: no slot of the vtable could be ported")


def exact_slots(nvt):
    """Slots whose OLD function code (masked, up to 24 B) is the same at the NEW vtable's slot: breaks a
    near-tie between sibling classes that share most slots (AICondition_*: slot 2 = mov eax, <class id>; ret)."""
    n = 0
    for s in range(64):
        try: f, g = old.u64(vt + 8 * s) - old.base, new.u64(nvt + 8 * s) - new.base
        except Exception: break
        if not cp.in_code(old, f) or not cp.in_code(new, g): break
        if s == slot: continue
        ln, k = 0, f   # up to and including the first ret / jmp (the bytes after it are another function)
        while ln < 24:
            i = old.insn_at(k)
            if i is None: break
            ln += i.size; k += i.size
            if i.mnemonic in ("ret", "jmp", "int3"): break
        pat, msk = cp.masked(old, f, ln)
        if pat and cp.regex(pat, msk).match(bytes(new.img[g:g + len(pat)])): n += 1
    return n


close = [c for c, k in best if k >= best[0][1] - 2]
if len(close) > 1:
    scored = sorted(((exact_slots(c), c) for c in close), reverse=True)
    if scored[0][0] > scored[1][0]:
        votes[scored[0][1]] = best[0][1] + 3   # the tie-break winner
        best = sorted(votes.items(), key=lambda x: -x[1])
# the vtable at the same address wins a near-tie (identical vtables share most slot functions)
nvt, n = best[0]
if vt in votes and votes[vt] >= n - 2: nvt, n = vt, votes[vt]
elif len(best) > 1 and best[1][1] >= n - 2: sys.exit(f"FAIL: vtable vote too close {[(hex(a), c) for a, c in best[:3]]}")
new_thunk = new.u64(nvt + 8 * slot) - new.base
new_t = jmp_target(new, new_thunk)
if new_t is None: sys.exit(f"FAIL: NEW slot {slot} 0x{new_thunk:X} is not a jmp thunk")
print(f"thunk 0x{thunk:X} -> 0x{new_thunk:X} target 0x{old_t:X} -> 0x{new_t:X} (vtable 0x{vt:X} -> 0x{nvt:X}, {n} votes)")
