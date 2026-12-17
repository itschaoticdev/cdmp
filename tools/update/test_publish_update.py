"""py -3.12 -I test_publish_update.py - manifest build/parse and sign/verify round trips (test key only)."""
import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import publish_update as pu  # noqa: E402

from cryptography.hazmat.primitives import serialization  # noqa: E402
from cryptography.hazmat.primitives.asymmetric import ec  # noqa: E402

fails = 0


def check(name, ok):
    global fails
    print(("ok   " if ok else "FAIL ") + name)
    fails += not ok


def test_key():
    k = ec.generate_private_key(ec.SECP256R1())
    return k.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8, serialization.NoEncryption())


key = test_key()
pub = pu.public_raw(key)
sha = "ab" * 32
m = {"mods": {"6B07E5E9": ("0.4.6", sha, 4446208, "https://x/update/files/cdmp-0.4.6-6B07E5E9.asi"),
              "00000001": ("0.1.0", sha, 1, "https://x/a")},
     "launcher": ("0.6.4", sha, 55000000, "https://x/update/files/CDMP-Launcher-0.6.4.exe"),
     "app": None, "loader": None,
     "notice": ("warn", "Game patch out: co-op is off until the mod catches up."),
     "status": {"6B07E5E9": ("off", "Broken since the patch;  fix coming"), "6AE58024": ("ok", "")}}
data = pu.build_manifest(m)
check("manifest starts with header + LF only", data.startswith(b"cdmp-update 1\n") and b"\r" not in data)
check("mod lines sorted by game build", data.index(b"00000001") < data.index(b"6B07E5E9"))
check("parse(build(m)) == m", pu.parse_manifest(data.decode()) == m)
check("empty manifest round trip", pu.parse_manifest(pu.build_manifest(pu.empty_manifest()).decode())
      == pu.empty_manifest())
check("notice/status lines written as the clients read them",
      b"\nnotice warn Game patch out: co-op is off until the mod catches up.\n" in data
      and b"\nstatus 6AE58024 ok\nstatus 6B07E5E9 off Broken since the patch;  fix coming\n" in data)
old_style = {"mods": m["mods"], "launcher": m["launcher"], "notice": None, "status": {}}
check("mod/launcher lines unchanged by notice/status (what older clients read)",
      pu.build_manifest(old_style).decode().split("\n")[:4] == data.decode().split("\n")[:4])
for bad in ("cdmp-update 1\nnotice loud x\n", "cdmp-update 1\nnotice warn\n", "cdmp-update 1\nnotice warn \n",
            "cdmp-update 1\nnotice warn " + "x" * 301 + "\n", "cdmp-update 1\nnotice warn a\tb\n",
            "cdmp-update 1\nstatus 6b07e5e9 off x\n", "cdmp-update 1\nstatus 6B07E5E9 broken x\n",
            "cdmp-update 1\nstatus 6B07E5E9\n"):
    try:
        pu.parse_manifest(bad)
        check("rejects " + bad.strip()[14:50], False)
    except ValueError:
        check("rejects " + bad.strip()[14:50], True)
check("unknown line kinds ignored", pu.parse_manifest("cdmp-update 1\nfuture x y\n")["mods"] == {})
for bad in ("cdmp-update 2\n", "mod 0.4.6 6B07E5E9 {} 1 https://x\n".format(sha),
            "cdmp-update 1\nmod 0.4 6B07E5E9 {} 1 https://x\n".format(sha),
            "cdmp-update 1\nmod 0.4.6 6b07e5e9 {} 1 https://x\n".format(sha),
            "cdmp-update 1\nmod 0.4.6 6B07E5E9 {} 1 http://x\n".format(sha),
            "cdmp-update 1\nlauncher 0.6.4 {} x https://x\n".format(sha)):
    try:
        pu.parse_manifest(bad)
        check("rejects " + bad.strip()[:40], False)
    except ValueError:
        check("rejects " + bad.strip()[:40], True)
sig = pu.sign(data, key)
check("signature is base64 of 64 bytes + LF", sig.endswith(b"\n") and len(__import__("base64").b64decode(sig)) == 64)
check("verify ok", pu.verify(data, sig, pub))
check("verify fails on changed manifest", not pu.verify(data.replace(b"0.4.6", b"0.4.7"), sig, pub))
check("verify fails with another key", not pu.verify(data, sig, pu.public_raw(test_key())))
check("verify fails on garbage signature", not pu.verify(data, b"!!!", pub))

# signed core files (12-17): what src/loader checks
body = b"MZ" + bytes(range(256)) * 20
core = pu.sign_core(body, key)
check("core = body + 64-byte signature + CDMPSIG1", core[:len(body)] == body and core.endswith(b"CDMPSIG1")
      and len(core) == len(body) + 72)
check("core verifies", pu.core_verifies(core, pub))
check("signing a signed core keeps it", pu.sign_core(core, key) == core)
check("core fails with another key", not pu.core_verifies(core, pu.public_raw(test_key())))
check("core fails when a byte changed", not pu.core_verifies(core[:50] + b"\0" + core[51:], pub))
check("plain body does not verify", not pu.core_verifies(body, pub))
try:
    pu.sign_core(pu.sign_core(body, test_key()), key)
    check("refuses a core signed by another key", False)
except ValueError:
    check("refuses a core signed by another key", True)
pe = bytearray(512)
pe[:2] = b"MZ"; pe[0x3C:0x40] = (64).to_bytes(4, "little"); pe[64:68] = b"PE\0\0"
pe[88:90] = (0x20B).to_bytes(2, "little"); pe[88 + 112 + 36:88 + 112 + 40] = (100).to_bytes(4, "little")
check("authenticode_size reads the certificate directory", pu.authenticode_size(bytes(pe)) == 100)
try:
    pu.sign_core(bytes(pe), key)
    check("refuses an Authenticode-signed mod", False)
except ValueError:
    check("refuses an Authenticode-signed mod", True)
vec = os.path.join(os.path.dirname(os.path.abspath(__file__)), "test_core_vector.bin")
VEC_PUB = bytes.fromhex("0e5aba1e8d09266e21eca37196ed3b04e3ddcb412ddb6ffbdff46ad89d3fab3571b42780f0d3bbdfc17608905b69183da6376669bf028c6829f6472bad7553cf")
check("test_core_vector.bin (used by the C++ tests) verifies", pu.core_verifies(open(vec, "rb").read(), VEC_PUB))

# publish into a temp www with a test key, no network
with tempfile.TemporaryDirectory() as d:
    kp = os.path.join(d, "k.pem")
    open(kp, "wb").write(key)
    asi = os.path.join(d, "x.asi")
    open(asi, "wb").write(b"fake asi")
    www = os.path.join(d, "www")
    rc = pu.main(["--asi", asi, "--mod-version", "0.0.1", "--game-pe", "0x00000000", "--www", www, "--key", kp,
                  "--no-fetch"])
    got = pu.parse_manifest(open(os.path.join(www, "manifest.txt"), encoding="ascii").read())
    check("publish writes the mod line", rc == 0 and got["mods"]["00000000"][0] == "0.0.1")
    pub_file = os.path.join(www, "files", "cdmp-0.0.1-00000000.asi")
    check("publish copies the file at its versioned name", os.path.exists(pub_file))
    check("the published mod is a signed core", pu.core_verifies(open(pub_file, "rb").read(), pub))
    rc = pu.main(["--asi", asi, "--mod-version", "0.0.1", "--game-pe", "00000000", "--www", www, "--key", kp,
                  "--no-fetch"])
    check("re-publishing the same build keeps the published copy", rc == 0)
    check("published manifest verifies", pu.verify(open(os.path.join(www, "manifest.txt"), "rb").read(),
                                                   open(os.path.join(www, "manifest.txt.sig"), "rb").read(), pub))
    open(asi, "wb").write(b"other bytes")
    try:
        pu.main(["--asi", asi, "--mod-version", "0.0.1", "--game-pe", "00000000", "--www", www, "--key", kp, "--no-fetch"])
        check("never overwrites a published file", False)
    except SystemExit:
        check("never overwrites a published file", True)
    pu.main(["--remove-mod", "00000000", "--www", www, "--key", kp, "--no-fetch"])
    check("remove leaves an empty signed manifest",
          open(os.path.join(www, "manifest.txt"), "rb").read() == b"cdmp-update 1\n")

    def run(*args):
        return pu.main(list(args) + ["--www", www, "--key", kp, "--no-fetch"])

    def manifest():
        return open(os.path.join(www, "manifest.txt"), "rb").read()

    run("--notice", "warn", " Patch day: co-op off. ", "--status", "0x6b07e5e9", "off", "Broken by the patch.")
    check("--notice and --status written", manifest() == b"cdmp-update 1\nnotice warn Patch day: co-op off.\n"
                                                         b"status 6B07E5E9 off Broken by the patch.\n")
    check("... and signed", pu.verify(manifest(), open(os.path.join(www, "manifest.txt.sig"), "rb").read(), pub))
    run("--status", "6B07E5E9", "ok", "Works again.", "--status", "6AE58024", "off", "x")
    check("--status replaces that build's line, notice kept",
          manifest() == b"cdmp-update 1\nnotice warn Patch day: co-op off.\nstatus 6AE58024 off x\n"
                        b"status 6B07E5E9 ok Works again.\n")
    run("--clear-notice", "--clear-status", "6AE58024")
    check("--clear-notice / --clear-status", manifest() == b"cdmp-update 1\nstatus 6B07E5E9 ok Works again.\n")
    before = manifest()
    for args in (["--notice", "loud", "x"], ["--notice", "warn", ""], ["--notice", "warn", "x" * 301],
                 ["--notice", "warn", "caf\u00e9"], ["--notice", "warn", "two\nlines"], ["--notice", "info", "a", "--clear-notice"],
                 ["--status", "6B07E5", "off", "x"], ["--status", "6B07E5E9", "broken", "x"]):
        try:
            run(*args)
            check("refuses " + " ".join(args)[:40], False)
        except SystemExit:
            check("refuses " + " ".join(args)[:40], manifest() == before)
    run("--notice", "info", "Hi", "--dry-run")
    check("--dry-run writes nothing", manifest() == before)
    lp = os.path.join(d, "loader.asi")
    open(lp, "wb").write(b"unsigned loader")
    try:
        run("--loader", lp, "--loader-version", "1.0.0")
        check("refuses an unsigned loader", False)
    except SystemExit:
        check("refuses an unsigned loader", manifest() == before)
    open(lp, "wb").write(bytes(pe))
    run("--loader", lp, "--loader-version", "1.0.0")
    got = pu.parse_manifest(manifest().decode())
    check("--loader writes the loader line", got["loader"] and got["loader"][0] == "1.0.0"
          and got["loader"][3].endswith("/cdmp-loader-1.0.0.asi"))
    run("--remove-loader")
    check("--remove-loader", pu.parse_manifest(manifest().decode())["loader"] is None)
    out = os.path.join(d, "core.dll")
    pu.main(["--sign-core", asi, out, "--key", kp])
    check("--sign-core writes a signed core", pu.core_verifies(open(out, "rb").read(), pub))

print("ALL PASS" if not fails else "{} FAILED".format(fails))
sys.exit(1 if fails else 0)
