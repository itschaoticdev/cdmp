"""check_opcodes.py MESSAGES.csv [SRC_DIR]

Checks every message id the mod hard-codes against a build's message table
(troc_catalog.py output: name,opcode,...):
  - `kOp<Name> = <id>` constants anywhere under SRC_DIR (default: src)
  - the kRelayedAcks rows in mod/game/offsets.h, by the name in their comment
  - raw `op = <id> ...; // <Name>` lines
Exits 1 on any mismatch. 12-11: `kOpA = 1, kOpB = 2;` lines were read up to the
first constant only (kOpGameLoadingStartReq kept 3850's 2804 on 3999 and 4014). Opcodes are ported by hand; kRelayedAcks kept the 3460
ids through three ports (fixed in 0.5.36).

  py -3.12 -I tools/port/check_opcodes.py docs/research/troc_messages_3850.csv
"""
import csv, os, re, sys

table = sys.argv[1]
src = sys.argv[2] if len(sys.argv) > 2 else os.path.join(os.path.dirname(__file__), "..", "..", "src")
by_name, by_id = {}, {}
for r in csv.DictReader(open(table, encoding="utf-8")):
    name = r["name"].removeprefix("TrocTr")
    by_name[name] = int(r["opcode"])
    by_id.setdefault(int(r["opcode"]), []).append(name)

bad = checked = 0
def check(where, name, op):
    global bad, checked
    # 12-10: kOpAttackTargetAck / kOpAttackerAck are PostProcessAttackResult_* in the table (never checked before)
    real = by_name.get(name, by_name.get("PostProcessAttackResult_" + name))
    if real is None:
        return  # not a message name (or not in this table): nothing to compare
    checked += 1
    if real != op:
        bad += 1
        print(f"MISMATCH {where}: {name} = {op}, the table says {real} ({op} is {by_id.get(op)})")

for root, _, files in os.walk(src):
    for f in files:
        if not f.endswith((".h", ".cpp")):
            continue
        p = os.path.join(root, f)
        text = open(p, encoding="utf-8", errors="replace").read()
        for m in re.finditer(r"kOp(\w+)\s*=\s*(\d+)\s*[;,]", text):
            line = text.count("\n", 0, m.start()) + 1
            check(f"{os.path.relpath(p, src)}:{line}", m.group(1), int(m.group(2)))
        # 12-11: a raw id with its name in the comment ("const uint16_t op = 2927, ...;  // AttackByCollisionReq"):
        # player_hits.cpp kept 3850's AttackByCollisionReq id on 3999/4014.
        for m in re.finditer(r"\bop\s*=\s*(\d{4})\b[^\n]*?//\s*(\w+(?:Req|Ack|Nak))\b", text):
            line = text.count("\n", 0, m.start()) + 1
            check(f"{os.path.relpath(p, src)}:{line} raw", m.group(2), int(m.group(1)))
        if f == "offsets.h":
            for m in re.finditer(r"\{(\d+),\s*(?:true|false),[^\n]*?//\s*(\w+)", text):
                line = text.count("\n", 0, m.start()) + 1
                check(f"{os.path.relpath(p, src)}:{line} kRelayedAcks", m.group(2), int(m.group(1)))

print(f"{checked} message ids checked, {bad} wrong")
sys.exit(1 if bad else 0)
