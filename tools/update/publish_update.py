"""Publishes a CDMP auto-update: copies the files, rewrites the signed manifest, verifies it live.

    py -3.12 -I publish_update.py --asi PATH --mod-version 0.4.6 --game-pe 6B07E5E9
    py -3.12 -I publish_update.py --launcher PATH --launcher-version 0.6.4
    py -3.12 -I publish_update.py --remove-mod 6B07E5E9          (drop that game build's line)
    py -3.12 -I publish_update.py --resign                       (sign the manifest as it is)
    add --dry-run to print the new manifest without writing anything.

Manifest (https://cdmp.breakneckhosting.com/update/manifest.txt, ASCII, LF):
    cdmp-update 1
    mod <a.b.c> <game PE timestamp, 8 uppercase hex> <sha256> <size> <https url>   (one per game build)
    launcher <a.b.c> <sha256> <size> <https url>
manifest.txt.sig = base64 of the raw 64-byte r||s (IEEE P1363) ECDSA P-256 / SHA-256 signature of
the exact manifest bytes. Clients (src/mod/updater.cpp, launcher/Updater.cs) verify it with the
public key in src/common/update_key.h / launcher/UpdateKey.cs. Binaries live at versioned names
under /update/files/ and are never overwritten.
"""
import argparse
import base64
import hashlib
import os
import re
import shutil
import sys
import time
import urllib.request

SITE = "https://cdmp.breakneckhosting.com"
WWW = r"C:\wwwroot\cdmp\update"
KEY = r"C:\cdmp_update_key\update_key.pem"
HEADER = "cdmp-update 1"
VERSION = re.compile(r"^\d{1,4}\.\d{1,4}\.\d{1,4}$")
PE = re.compile(r"^[0-9A-F]{8}$")
SHA = re.compile(r"^[0-9a-f]{64}$")
UA = "cdmp-publish (+https://cdmp.breakneckhosting.com)"


def parse_manifest(text):
    """-> {"mods": {pe: (ver, sha, size, url)}, "launcher": (ver, sha, size, url) or None}. Raises ValueError."""
    lines = text.split("\n")
    if not lines or lines[0] != HEADER:
        raise ValueError("not a cdmp-update 1 manifest")
    out = {"mods": {}, "launcher": None}
    for line in lines[1:]:
        if not line:
            continue
        f = line.split(" ")
        if f[0] == "mod":
            if len(f) != 6 or not VERSION.match(f[1]) or not PE.match(f[2]) or not SHA.match(f[3]) or not f[4].isdigit() \
                    or not f[5].startswith("https://"):
                raise ValueError("bad mod line: " + line)
            out["mods"][f[2]] = (f[1], f[3], int(f[4]), f[5])
        elif f[0] == "launcher":
            if len(f) != 5 or not VERSION.match(f[1]) or not SHA.match(f[2]) or not f[3].isdigit() \
                    or not f[4].startswith("https://"):
                raise ValueError("bad launcher line: " + line)
            out["launcher"] = (f[1], f[2], int(f[3]), f[4])
        # other kinds: ignored, as by the clients
    return out


def build_manifest(m):
    lines = [HEADER]
    for pe in sorted(m["mods"]):
        ver, sha, size, url = m["mods"][pe]
        lines.append("mod {} {} {} {} {}".format(ver, pe, sha, size, url))
    if m["launcher"]:
        ver, sha, size, url = m["launcher"]
        lines.append("launcher {} {} {} {}".format(ver, sha, size, url))
    return ("\n".join(lines) + "\n").encode("ascii")


def sign(data, key_pem):
    from cryptography.hazmat.primitives import hashes, serialization
    from cryptography.hazmat.primitives.asymmetric import ec, utils
    key = serialization.load_pem_private_key(key_pem, password=None)
    der = key.sign(data, ec.ECDSA(hashes.SHA256()))
    r, s = utils.decode_dss_signature(der)
    return base64.b64encode(r.to_bytes(32, "big") + s.to_bytes(32, "big")) + b"\n"


def verify(data, sig_b64, pub_raw):
    """True if sig_b64 (base64 r||s) signs data under the raw X||Y public key."""
    from cryptography.exceptions import InvalidSignature
    from cryptography.hazmat.primitives import hashes
    from cryptography.hazmat.primitives.asymmetric import ec, utils
    try:
        raw = base64.b64decode(sig_b64.strip(), validate=True)
    except ValueError:
        return False
    if len(raw) != 64 or len(pub_raw) != 64:
        return False
    pub = ec.EllipticCurvePublicNumbers(int.from_bytes(pub_raw[:32], "big"), int.from_bytes(pub_raw[32:], "big"),
                                        ec.SECP256R1()).public_key()
    der = utils.encode_dss_signature(int.from_bytes(raw[:32], "big"), int.from_bytes(raw[32:], "big"))
    try:
        pub.verify(der, data, ec.ECDSA(hashes.SHA256()))
        return True
    except InvalidSignature:
        return False


def public_raw(key_pem):
    from cryptography.hazmat.primitives import serialization
    n = serialization.load_pem_private_key(key_pem, password=None).public_key().public_numbers()
    return n.x.to_bytes(32, "big") + n.y.to_bytes(32, "big")


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def fetch(url):
    sep = "&" if "?" in url else "?"
    req = urllib.request.Request("{}{}t={}".format(url, sep, int(time.time() * 1000)), headers={"User-Agent": UA})
    with urllib.request.urlopen(req, timeout=60) as r:
        return r.read()


def add_file(src, name, www, dry):
    dst = os.path.join(www, "files", name)
    url = "{}/update/files/{}".format(SITE, name)
    sha, size = sha256_file(src), os.path.getsize(src)
    if os.path.exists(dst):
        if sha256_file(dst) != sha:
            sys.exit("refusing: {} exists with other bytes (published names are never overwritten)".format(dst))
    elif not dry:
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copyfile(src, dst)
    return sha, size, url


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--asi")
    ap.add_argument("--mod-version")
    ap.add_argument("--game-pe")
    ap.add_argument("--launcher")
    ap.add_argument("--launcher-version")
    ap.add_argument("--remove-mod", action="append", default=[])
    ap.add_argument("--remove-launcher", action="store_true")
    ap.add_argument("--resign", action="store_true")
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--www", default=WWW)
    ap.add_argument("--key", default=KEY)
    ap.add_argument("--no-fetch", action="store_true", help="skip the check through the public site")
    a = ap.parse_args(argv)
    if not (a.asi or a.launcher or a.remove_mod or a.remove_launcher or a.resign):
        ap.error("nothing to do")
    key_pem = open(a.key, "rb").read()
    mpath = os.path.join(a.www, "manifest.txt")
    m = parse_manifest(open(mpath, encoding="ascii").read()) if os.path.exists(mpath) else {"mods": {}, "launcher": None}
    if a.asi:
        if not (a.mod_version and VERSION.match(a.mod_version) and a.game_pe):
            ap.error("--asi needs --mod-version a.b.c and --game-pe")
        pe = a.game_pe.upper().replace("0X", "")
        if not PE.match(pe):
            ap.error("--game-pe: 8 hex digits")
        sha, size, url = add_file(a.asi, "cdmp-{}-{}.asi".format(a.mod_version, pe), a.www, a.dry_run)
        m["mods"][pe] = (a.mod_version, sha, size, url)
    if a.launcher:
        if not (a.launcher_version and VERSION.match(a.launcher_version)):
            ap.error("--launcher needs --launcher-version a.b.c")
        sha, size, url = add_file(a.launcher, "CDMP-Launcher-{}.exe".format(a.launcher_version), a.www, a.dry_run)
        m["launcher"] = (a.launcher_version, sha, size, url)
    for pe in a.remove_mod:
        m["mods"].pop(pe.upper().replace("0X", ""), None)
    if a.remove_launcher:
        m["launcher"] = None
    data = build_manifest(m)
    parse_manifest(data.decode("ascii"))  # what clients will read
    sig = sign(data, key_pem)
    pub = public_raw(key_pem)
    if not verify(data, sig, pub):
        sys.exit("signature does not verify")
    if a.dry_run:
        sys.stdout.write(data.decode("ascii"))
        print("(dry run: nothing written)")
        return 0
    os.makedirs(a.www, exist_ok=True)
    # sig first would let a client see new sig + old manifest; write both via temp + replace, manifest last
    for name, blob in (("manifest.txt.sig", sig), ("manifest.txt", data)):
        tmp = os.path.join(a.www, name + ".tmp")
        with open(tmp, "wb") as f:
            f.write(blob)
        os.replace(tmp, os.path.join(a.www, name))
    # verify what is on disk
    disk = open(mpath, "rb").read()
    if disk != data or not verify(disk, open(mpath + ".sig", "rb").read(), pub):
        sys.exit("written manifest does not verify")
    for pe, (ver, sha, size, url) in m["mods"].items():
        p = os.path.join(a.www, "files", url.rsplit("/", 1)[1])
        if os.path.getsize(p) != size or sha256_file(p) != sha:
            sys.exit("file of mod {} does not match".format(pe))
    print(data.decode("ascii"), end="")
    if a.no_fetch:
        return 0
    live, live_sig = fetch(SITE + "/update/manifest.txt"), fetch(SITE + "/update/manifest.txt.sig")
    if live != data or not verify(live, live_sig, pub):
        sys.exit("the public site serves another manifest (cache?)")
    for entry in list(m["mods"].values()) + ([m["launcher"]] if m["launcher"] else []):
        body = fetch(entry[3])
        if len(body) != entry[2] or hashlib.sha256(body).hexdigest() != entry[1]:
            sys.exit("the public site serves other bytes for " + entry[3])
    print("verified through {}: manifest, signature and {} file(s)".format(SITE, len(m["mods"]) + bool(m["launcher"])))
    return 0


if __name__ == "__main__":
    sys.exit(main())
