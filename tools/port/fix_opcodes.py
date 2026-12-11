"""fix_opcodes.py MESSAGES.csv [SRC_DIR]

Rewrites every message id the mod hard-codes to the id a build's message table
(troc_catalog.py / troc_synth.py output) gives that name - the same places
check_opcodes.py checks:
  - `kOp<Name> = <id>;` anywhere under SRC_DIR (default: src)
  - the kRelayedAcks rows `{<id>, true|false, ... // <Name>` in offsets.h
A name the table does not have is left alone and reported (exit 1): a message
that is gone or changed needs a person. 12-10: game 1.0.0.3999 renumbered about
half the messages (94 of the mod's 98 ids moved).
"""
import csv, os, re, sys

table = sys.argv[1]
src = sys.argv[2] if len(sys.argv) > 2 else os.path.join(os.path.dirname(__file__), "..", "..", "src")
by_name = {}
for r in csv.DictReader(open(table, encoding="utf-8")):
    if r["name"] != "?":
        by_name[r["name"].removeprefix("TrocTr")] = int(r["opcode"])

changed = missing = 0


def sub(text, pattern, name_group, id_group, where):
    global changed, missing
    out, last = [], 0
    for m in re.finditer(pattern, text):
        name, old = m.group(name_group), int(m.group(id_group))
        new = by_name.get(name, by_name.get("PostProcessAttackResult_" + name))  # kOpAttackTargetAck, kOpAttackerAck
        if new is None:
            missing += 1
            print(f"NOT IN TABLE {where}: {name} = {old} (left as is)")
            continue
        if new != old:
            s, e = m.span(id_group)
            out.append(text[last:s]); out.append(str(new)); last = e
            changed += 1
    out.append(text[last:])
    return "".join(out)


for root, _, files in os.walk(src):
    for f in files:
        if not f.endswith((".h", ".cpp")):
            continue
        p = os.path.join(root, f)
        raw = open(p, "rb").read()
        text = raw.decode("utf-8", errors="surrogateescape")
        new = sub(text, r"kOp(\w+)\s*=\s*(\d+)\s*[;,]", 1, 2, os.path.relpath(p, src))
        if f == "offsets.h":
            new = sub(new, r"\{(\d+),\s*(?:true|false),[^\n]*?//\s*(\w+)", 2, 1, os.path.relpath(p, src) + " kRelayedAcks")
        if new != text:
            open(p, "wb").write(new.encode("utf-8", errors="surrogateescape"))

print(f"{changed} message ids rewritten, {missing} names not in the table")
sys.exit(1 if missing else 0)
