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
     "launcher": ("0.6.4", sha, 55000000, "https://x/update/files/CDMP-Launcher-0.6.4.exe")}
data = pu.build_manifest(m)
check("manifest starts with header + LF only", data.startswith(b"cdmp-update 1\n") and b"\r" not in data)
check("mod lines sorted by game build", data.index(b"00000001") < data.index(b"6B07E5E9"))
check("parse(build(m)) == m", pu.parse_manifest(data.decode()) == m)
check("empty manifest round trip", pu.parse_manifest(pu.build_manifest({"mods": {}, "launcher": None}).decode())
      == {"mods": {}, "launcher": None})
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
    check("publish copies the file at its versioned name", os.path.exists(os.path.join(www, "files", "cdmp-0.0.1-00000000.asi")))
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

print("ALL PASS" if not fails else "{} FAILED".format(fails))
sys.exit(1 if fails else 0)
