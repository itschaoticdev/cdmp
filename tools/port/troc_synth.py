"""troc_synth.py OLD_EXE OLD_RTTI.json OLD_CATALOG.csv NEW_EXE NEW_RTTI.json

Game 1.0.0.3999 (12-09) shipped with almost no RTTI: rtti_dump finds 2058 classes instead of
15341, none of them pa::Troc*. troc_catalog.py and troc_layout.py name the network messages by
RTTI, so this puts the pa::Troc / pa::TrocTr<Name> classes back into NEW_RTTI.json:

  - the base pa::Troc vtable: the NEW array whose slots are the NEW copies of the OLD base
    vtable's slot functions (cd_port.port_vtable_slots);
  - every static message instance in NEW: a qword equal to that vtable (as in troc_catalog);
  - each instance's own vtable: the `lea r,[rip+vt]; mov [rip+instance],r` of its initializer;
  - each instance's name: the OLD message with the same (kind, opcode). A message whose id
    changed gets no name, so troc_catalog shows it as gone/new and the port stops for a hand
    port - never a silent rename.
Writes NEW_RTTI.json in place (adds classes; nothing else changes). Prints a summary.
"""
import csv, json, os, re, struct, sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cd_port  # noqa: E402

old_exe, old_rtti, old_cat, new_exe, new_rtti = sys.argv[1:6]
d_old = json.load(open(old_rtti))
classes_old = d_old["classes"].values() if isinstance(d_old["classes"], dict) else d_old["classes"]
troc_old = next(int(v["rva"], 16) for c in classes_old if c["name"] == "pa::Troc" for v in c["vtables"])

old, new = cd_port.Image(old_exe), cd_port.Image(new_exe)
img = bytes(new.img)
q = np.frombuffer(img[: len(img) // 8 * 8], dtype="<u8")
n_old = sum(1 for _ in csv.DictReader(open(old_cat)))
troc_new, how = cd_port.port_vtable_slots(old, new, troc_old)
if troc_new is None:
    # The base vtable is short (3 slots in 3850): every array of the NEW slot functions is a candidate;
    # the real one is the vtable of ~all static message instances (about as many qwords as OLD messages).
    slots = []
    for i in range(8):
        p = old.u64(troc_old + 8 * i) - old.base
        if not cd_port.in_code(old, p): break
        nf, _ = cd_port.port_function(old, new, p)
        if nf is None: sys.exit(f"pa::Troc vtable not found in NEW: slot {i} function not found ({how})")
        slots.append(nf)
    cands = np.nonzero(q == np.uint64(new.base + slots[0]))[0]
    cands = [int(c) for c in cands if all(c + i < len(q) and int(q[c + i]) == new.base + f for i, f in enumerate(slots))]
    counts = sorted(((int(np.count_nonzero(q == np.uint64(new.base + c * 8))), c * 8) for c in cands), reverse=True)
    if not counts or counts[0][0] < n_old * 0.9 or (len(counts) > 1 and counts[1][0] > n_old * 0.1):
        sys.exit(f"pa::Troc vtable not found in NEW: candidates by use {counts[:4]} (OLD has {n_old} messages)")
    troc_new = counts[0][1]
    how = f"{len(slots)} slot functions; used by {counts[0][0]} instances (OLD {n_old})"
print(f"pa::Troc vtable 0x{troc_old:X} -> 0x{troc_new:X} ({how})")

inst = {int(i) * 8 for i in np.nonzero(q == np.uint64(new.base + troc_new))[0]}

by_key = {}
for r in csv.DictReader(open(old_cat)):
    by_key[(int(r["kind"], 16), int(r["opcode"]))] = r["name"]

# instance -> its own (derived) vtable, from the initializer's lea/mov pairs (the base pa::Troc vtable is
# stored there too: left out)
pair = re.compile(rb"([\x48\x4C])\x8D([\x05\x0D\x15\x1D\x25\x2D\x35\x3D])(.{4})([\x48\x4C])\x89([\x05\x0D\x15\x1D\x25\x2D\x35\x3D])(.{4})", re.DOTALL)
own_vt = {}
for m in pair.finditer(img):
    if m.group(1) != m.group(4) or m.group(2) != m.group(5): continue
    s_ = m.start()
    dst = s_ + 14 + struct.unpack("<i", m.group(6))[0]
    vt = s_ + 7 + struct.unpack("<i", m.group(3))[0]
    if dst in inst and vt != troc_new:
        own_vt.setdefault(dst, set()).add(vt)


# 12-09 (1.0.0.3999): about half the message ids moved, so (kind, opcode) cannot name them. A message is
# its own vtable's slot functions: their code with every rel32 / RIP displacement masked (cd_port.masked)
# is the same in both builds. The OLD message with the same slot fingerprint gives the name.
def fingerprint(image, vt, n_slots=12, length=48):
    out = []
    for i in range(n_slots):
        f = image.u64(vt + 8 * i) - image.base
        if not cd_port.in_code(image, f): break
        pat, msk = cd_port.masked(image, f, length)
        out.append(bytes(p_ & m_ for p_, m_ in zip(pat, msk)) + msk)
    return tuple(out)


old_vts = {c["name"][4:]: int(c["vtables"][0]["rva"], 16) for c in classes_old if c["name"].startswith("pa::TrocTr")}
old_rows = sorted(csv.DictReader(open(old_cat)), key=lambda r: int(r["instance"], 16))
old_list = [(r["name"], int(r["kind"], 16), fingerprint(old, old_vts[r["name"]])) for r in old_rows if r["name"] in old_vts]
# 12-11 (1.0.0.4014): the message table did not move at all, but 96 messages' slot code was recompiled, so
# their fingerprints differ. A NEW instance at the SAME address with the SAME (kind, opcode) is that message.
old_at = [(int(r["instance"], 16), int(r["opcode"])) for r in old_rows if r["name"] in old_vts]
lengths = sorted({len(fp) for _, _, fp in old_list})

new_list = []
novt = 0
for r in sorted(inst):
    kind, op = struct.unpack_from("<II", img, r + 8)
    vts = own_vt.get(r, set())
    if len(vts) != 1: novt += 1; new_list.append((r, kind, None, {})); continue
    vt = next(iter(vts))
    # NEW vtables sit back to back (no RTTI locator between them): the first n slots, for each OLD length n
    new_list.append((r, kind, vt, {ln: fingerprint(new, vt, n_slots=ln) for ln in lengths}))

# Messages stay in the same order in the file (12-09: the confident matches were 0-3 places apart,
# 3 messages were added). Align the two ordered lists: a pair needs the same kind and the same slot
# fingerprint; the longest such alignment names every NEW message that has an OLD one.
def ok(i, j):
    n_, k_, fp_ = old_list[i]
    r_, kn, vt_, fps = new_list[j]
    if vt_ is None or k_ != kn: return False
    if old_at[i][0] == r_ and old_at[i][1] == struct.unpack_from("<I", img, r_ + 12)[0]: return True
    return fps.get(len(fp_)) == fp_

A, B = len(old_list), len(new_list)
# 12-17 (1.0.0.4090): the table moved (+0x4000..) AND ~900 messages' slot code was recompiled, so neither
# rule above names them - and the fingerprint alignment paired 6 neighbours wrongly (ApplyBuffAck ->
# UnapplyBuffAck). When the WHOLE table is the same - every static instance, in address order, with the
# same (kind, opcode) - a message is the one at the same place in the table.
all_old = sorted(csv.DictReader(open(old_cat)), key=lambda r: int(r["instance"], 16))
new_sorted = sorted(inst)
same_table = (len(all_old) == len(new_sorted) and
              [(int(r["kind"], 16), int(r["opcode"])) for r in all_old] ==
              [struct.unpack_from("<II", img, r + 8) for r in new_sorted])
if same_table:
    name_at = {new_sorted[k]: all_old[k]["name"] for k in range(len(all_old))}
    where = {nm: r for r, nm in name_at.items()}
    idx_new = {e[0]: j for j, e in enumerate(new_list)}
    pairs = [(i, idx_new[where[n_]]) for i, (n_, _k, _fp) in enumerate(old_list)
             if n_ in where and new_list[idx_new[where[n_]]][2] is not None]
    print(f"  same table: {len(all_old)} instances, identical (kind, opcode) in address order - named by position")
L = [[0] * (B + 1) for _ in range(A + 1)] if not same_table else []
for i in (range(A - 1, -1, -1) if not same_table else []):
    Li, Li1 = L[i], L[i + 1]
    for j in range(B - 1, -1, -1):
        Li[j] = Li1[j + 1] + 1 if ok(i, j) else max(Li1[j], Li[j + 1])
i = j = 0
if not same_table: pairs = []
while not same_table and i < A and j < B:
    if ok(i, j) and L[i][j] == L[i + 1][j + 1] + 1:
        pairs.append((i, j)); i += 1; j += 1
    elif L[i + 1][j] >= L[i][j + 1]:
        i += 1
    else:
        j += 1

added = []
for i, j in pairs:
    added.append({"name": "pa::" + old_list[i][0], "vtables": [{"rva": f"0x{new_list[j][2]:X}", "note": "troc_synth"}]})
added.append({"name": "pa::Troc", "vtables": [{"rva": f"0x{troc_new:X}", "note": "troc_synth"}]})
unnamed = B - len(pairs)
gone = [old_list[i][0] for i in sorted(set(range(A)) - {i for i, _ in pairs})]
if gone: print(f"  OLD messages with no NEW match (gone or changed): {gone[:12]}")

d_new = json.load(open(new_rtti))
have = {c["name"] for c in (d_new["classes"].values() if isinstance(d_new["classes"], dict) else d_new["classes"])}
fresh = [c for c in added if c["name"] not in have]
if isinstance(d_new["classes"], dict):
    for c in fresh: d_new["classes"][c["name"]] = c
else:
    d_new["classes"].extend(fresh)
json.dump(d_new, open(new_rtti, "w"), indent=1)
print(f"{len(inst)} instances in NEW (OLD catalog {len(old_list)}): {len(pairs)} named by " + ("position (same table)" if same_table else "ordered slot-fingerprint") + " "
      f"alignment (fingerprint or same address + id), {unnamed} unnamed (new messages), {len(gone)} OLD unmatched, {novt} without one own vtable; "
      f"{len(fresh)} classes added to {new_rtti}")
