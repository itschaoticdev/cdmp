"""field_diff.py OLD.exe NEW.exe OLD_VT NEW_VT [slots]

Which `this` fields of a class moved between two builds: every method of the class
(its vtable slots, followed through jmp stubs into protected code) is disassembled in
both builds, the instruction streams are aligned with every displacement replaced by
a placeholder, and each aligned pair of memory operands gives OLD disp -> NEW disp.
Prints, per OLD displacement, how often it stayed and where it moved. 12-10: game
1.0.0.3999 moved fields in several structs (actor +0x420 -> +0x448, ...); the mod's
struct offsets (offsets.h kControl_*, kLayer_*, ...) are checked against this.
"""
import collections, difflib, os, re, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cd_port as c  # noqa: E402
from capstone import x86 as cx  # noqa: E402


def follow(img, f):
    for _ in range(3):
        i = img.insn_at(f)
        if i is None or i.mnemonic != "jmp" or not i.operands or i.operands[0].type != cx.X86_OP_IMM: break
        f = i.operands[0].imm - img.base
    return f


def stream(img, f, n=600):
    out = []
    for i in img.cs.disasm(bytes(img.img[f:f + n * 9]), img.base + f):
        mem = [(op.mem.base, op.mem.disp) for op in i.operands if op.type == cx.X86_OP_MEM
               and op.mem.base not in (0, cx.X86_REG_RIP, cx.X86_REG_RSP, cx.X86_REG_RBP) and op.mem.disp >= 0]
        norm = re.sub(r"(?<=[+-] )0x[0-9a-f]+(?=\])", "D", i.op_str)
        norm = re.sub(r"0x[0-9a-f]{5,}", "A", norm)
        out.append((i.mnemonic + " " + norm, mem))
        if len(out) >= n or i.mnemonic in ("int3",): break
        if i.mnemonic == "ret" and len(out) > 8: break
    return out


def field_moves(old, new, ovt, nvt, slots):
    moves = collections.defaultdict(collections.Counter)
    for s in range(slots):
        fo = old.u64(ovt + 8 * s) - old.base; fn = new.u64(nvt + 8 * s) - new.base
        if not (c.in_code(old, fo) and c.in_code(new, fn)): break
        a, b = stream(old, follow(old, fo)), stream(new, follow(new, fn))
        sm = difflib.SequenceMatcher(a=[x[0] for x in a], b=[x[0] for x in b], autojunk=False)
        for tag, i1, i2, j1, j2 in sm.get_opcodes():
            if tag != "equal": continue
            for k in range(i2 - i1):
                ma, mb = a[i1 + k][1], b[j1 + k][1]
                for (ra, da), (rb, db) in zip(ma, mb):
                    if ra == rb: moves[da][db] += 1
    return moves


if __name__ == "__main__":
    old, new = c.Image(sys.argv[1]), c.Image(sys.argv[2])
    ovt, nvt = int(sys.argv[3], 16), int(sys.argv[4], 16)
    slots = int(sys.argv[5]) if len(sys.argv) > 5 else 200
    moves = field_moves(old, new, ovt, nvt, slots)
    for d in sorted(moves):
        cnt = moves[d]
        kept = cnt.get(d, 0); moved = {k: v for k, v in cnt.items() if k != d}
        if moved:
            print(f"0x{d:X}: kept {kept}, MOVED " + ", ".join(f"-> 0x{k:X} x{v}" for k, v in sorted(moved.items(), key=lambda x: -x[1])))
        else:
            print(f"0x{d:X}: kept {kept}")
