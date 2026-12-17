r"""Publishes a CDMP auto-update: copies the files, rewrites the signed manifest, verifies it live.

    py -3.12 -I publish_update.py --asi PATH --mod-version 0.4.6 --game-pe 6B07E5E9
    py -3.12 -I publish_update.py --launcher PATH --launcher-version 0.6.4
    py -3.12 -I publish_update.py --app PATH\CdmpLauncherApp.dll --app-version 0.7.1 [--min-shell 1]
    py -3.12 -I publish_update.py --loader PATH/cdmp-loader.asi --loader-version 1.0.0   (the signed loader)
    py -3.12 -I publish_update.py --sign-core IN.asi OUT.dll     (only make a signed core file, publish nothing)
    py -3.12 -I publish_update.py --remove-mod 6B07E5E9          (drop that game build's line)
    py -3.12 -I publish_update.py --resign                       (sign the manifest as it is)
    py -3.12 -I publish_update.py --notice warn "Game patch out: co-op is off until the mod catches up."
    py -3.12 -I publish_update.py --clear-notice
    py -3.12 -I publish_update.py --status 6B07E5E9 off "Broken since today's game patch, fix coming."
    py -3.12 -I publish_update.py --clear-status 6B07E5E9
    add --dry-run to print the new manifest without writing anything.

Manifest (https://cdmp.breakneckhosting.com/update/manifest.txt, ASCII, LF):
    cdmp-update 1
    mod <a.b.c> <game PE timestamp, 8 uppercase hex> <sha256> <size> <https url>   (one per game build)
    launcher <a.b.c> <sha256> <size> <https url>
    app <a.b.c> <min shell api> <sha256> <size> <https url>   (12-17: launcher CODE update - CdmpLauncherApp.dll
                                                              run by the signed shell exe; no new exe, no code-signing)
    loader <a.b.c> <sha256> <size> <https url>   (12-17: cdmp.asi = small Authenticode-signed loader, signed ONCE;
                                                 the mod itself is cdmp-core.dll, see below)
    notice <info|warn> <text to the end of the line>                (at most one: the launcher's banner)
    status <game PE timestamp> <ok|off> <text to the end of the line>   (one per game build; off = co-op
                                                                     known broken there, Start asks first)
Notice/status text: printable ASCII, at most 300 characters. Clients older than these lines skip them
as unknown kinds, so they never break an update.
manifest.txt.sig = base64 of the raw 64-byte r||s (IEEE P1363) ECDSA P-256 / SHA-256 signature of
the exact manifest bytes. Clients (src/mod/updater.cpp, launcher/Updater.cs) verify it with the
public key in src/common/update_key.h / launcher/UpdateKey.cs. Binaries live at versioned names
under /update/files/ and are never overwritten.

Signed mod files (12-17): every mod published here gets a 72-byte trailer that Windows ignores: the raw
64-byte r||s signature (same key) of SHA-256 over every byte before it, then b"CDMPSIG1". The loader
(src/loader, installed as cdmp.asi) loads cdmp-core.dll only if that verifies - so mod updates never need
an eSigner signature. Never Authenticode-sign a mod (the trailer would break the certificate): refused.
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
LEVELS = ("info", "warn")
STATES = ("ok", "off")
MAX_TEXT = 300  # launcher/Updater.cs MaxText, src/common/update_manifest.h kMaxNoticeText
UA = "cdmp-publish (+https://cdmp.breakneckhosting.com)"


CORE_MAGIC = b"CDMPSIG1"
CORE_TRAILER = 64 + len(CORE_MAGIC)


def authenticode_size(data):
    """Size of a PE's certificate table (0 if none, or not a PE)."""
    try:
        if data[:2] != b"MZ":
            return 0
        nt = int.from_bytes(data[0x3C:0x40], "little")
        if data[nt:nt + 4] != b"PE\0\0":
            return 0
        opt = nt + 24
        magic = int.from_bytes(data[opt:opt + 2], "little")
        dirs = opt + (112 if magic == 0x20B else 96)
        return int.from_bytes(data[dirs + 4 * 8 + 4:dirs + 4 * 8 + 8], "little")
    except (IndexError, ValueError):
        return 0


def core_verifies(data, pub_raw):
    """data ends in our trailer and it signs the rest (what src/loader checks)."""
    if len(data) <= CORE_TRAILER or data[-len(CORE_MAGIC):] != CORE_MAGIC:
        return False
    body, sig = data[:-CORE_TRAILER], data[-CORE_TRAILER:-len(CORE_MAGIC)]
    return verify(body, base64.b64encode(sig), pub_raw)


def sign_core(data, key_pem):
    """data + signature + magic. A file that already carries a valid trailer is returned as it is."""
    pub = public_raw(key_pem)
    if core_verifies(data, pub):
        return data
    if data[-len(CORE_MAGIC):] == CORE_MAGIC:
        raise ValueError("the file ends in a CDMP signature that does not verify (another key, or changed)")
    if authenticode_size(data):
        raise ValueError("the file is Authenticode-signed: publish the unsigned build (the update key signs mods now)")
    out = data + base64.b64decode(sign(data, key_pem)) + CORE_MAGIC
    if not core_verifies(out, pub):
        raise ValueError("signed core does not verify")
    return out


def text_ok(t):
    """Notice/status text the clients accept: printable ASCII (no control characters), at most MAX_TEXT."""
    return len(t) <= MAX_TEXT and all(" " <= c <= "~" for c in t) and t == t.strip()


def empty_manifest():
    return {"mods": {}, "launcher": None, "app": None, "loader": None, "notice": None, "status": {}}


def parse_manifest(text):
    """-> {"mods": {pe: (ver, sha, size, url)}, "launcher": (ver, sha, size, url) or None,
           "notice": (level, text) or None, "status": {pe: (state, text)}}. Raises ValueError."""
    lines = text.split("\n")
    if not lines or lines[0] != HEADER:
        raise ValueError("not a cdmp-update 1 manifest")
    out = empty_manifest()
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
        elif f[0] == "app":
            if len(f) != 6 or not VERSION.match(f[1]) or not f[2].isdigit() or int(f[2]) < 1 or not SHA.match(f[3]) \
                    or not f[4].isdigit() or not f[5].startswith("https://"):
                raise ValueError("bad app line: " + line)
            out["app"] = (f[1], int(f[2]), f[3], int(f[4]), f[5])
        elif f[0] == "loader":
            if len(f) != 5 or not VERSION.match(f[1]) or not SHA.match(f[2]) or not f[3].isdigit() \
                    or not f[4].startswith("https://"):
                raise ValueError("bad loader line: " + line)
            out["loader"] = (f[1], f[2], int(f[3]), f[4])
        elif f[0] == "notice":
            p = line.split(" ", 2)
            if len(p) != 3 or p[1] not in LEVELS or not p[2] or not text_ok(p[2]):
                raise ValueError("bad notice line: " + line)
            out["notice"] = (p[1], p[2])
        elif f[0] == "status":
            p = line.split(" ", 3)
            body = p[3] if len(p) == 4 else ""
            if len(p) < 3 or not PE.match(p[1]) or p[2] not in STATES or not text_ok(body):
                raise ValueError("bad status line: " + line)
            out["status"][p[1]] = (p[2], body)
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
    if m.get("app"):
        lines.append("app {} {} {} {} {}".format(*m["app"]))
    if m.get("loader"):
        lines.append("loader {} {} {} {}".format(*m["loader"]))
    if m.get("notice"):
        lines.append("notice {} {}".format(*m["notice"]))
    for pe in sorted(m.get("status", {})):
        state, text = m["status"][pe]
        lines.append("status {} {}{}".format(pe, state, " " + text if text else ""))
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
    ap.add_argument("--app", help="CdmpLauncherApp.dll: launcher code for the signed shell exe")
    ap.add_argument("--app-version")
    ap.add_argument("--min-shell", type=int, default=1, help="AppPacks.ShellApi the app needs (default 1)")
    ap.add_argument("--remove-app", action="store_true")
    ap.add_argument("--loader", help="cdmp-loader.asi: the Authenticode-signed loader, installed as cdmp.asi")
    ap.add_argument("--loader-version")
    ap.add_argument("--remove-loader", action="store_true")
    ap.add_argument("--sign-core", nargs=2, metavar=("IN", "OUT"), help="write a signed core file, publish nothing")
    ap.add_argument("--resign", action="store_true")
    ap.add_argument("--notice", nargs=2, metavar=("LEVEL", "TEXT"), help="info|warn and the banner text")
    ap.add_argument("--clear-notice", action="store_true")
    ap.add_argument("--status", nargs=3, action="append", default=[], metavar=("GAMEPE", "STATE", "TEXT"),
                    help="ok|off for that game build, and the text the launcher shows")
    ap.add_argument("--clear-status", action="append", default=[], metavar="GAMEPE")
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--www", default=WWW)
    ap.add_argument("--key", default=KEY)
    ap.add_argument("--no-fetch", action="store_true", help="skip the check through the public site")
    a = ap.parse_args(argv)
    if a.sign_core:
        data = sign_core(open(a.sign_core[0], "rb").read(), open(a.key, "rb").read())
        with open(a.sign_core[1], "wb") as f:
            f.write(data)
        print("signed core: {} ({} bytes, sha256 {})".format(a.sign_core[1], len(data), hashlib.sha256(data).hexdigest()))
        return 0
    if not (a.loader or a.remove_loader or a.asi or a.launcher or a.app or a.remove_app or a.remove_mod or a.remove_launcher or a.resign or a.notice or a.clear_notice
            or a.status or a.clear_status):
        ap.error("nothing to do")
    if a.notice and a.clear_notice:
        ap.error("--notice and --clear-notice together")
    if a.notice:
        a.notice[1] = a.notice[1].strip()
        if a.notice[0] not in LEVELS:
            ap.error("--notice LEVEL: info or warn")
        if not a.notice[1] or not text_ok(a.notice[1]):
            ap.error("--notice TEXT: 1 to {} printable ASCII characters".format(MAX_TEXT))
    for st in a.status:
        st[0], st[2] = st[0].upper().replace("0X", ""), st[2].strip()
        if not PE.match(st[0]):
            ap.error("--status GAMEPE: 8 hex digits")
        if st[1] not in STATES:
            ap.error("--status STATE: ok or off")
        if not text_ok(st[2]):
            ap.error("--status TEXT: at most {} printable ASCII characters".format(MAX_TEXT))
    key_pem = open(a.key, "rb").read()
    mpath = os.path.join(a.www, "manifest.txt")
    m = parse_manifest(open(mpath, encoding="ascii").read()) if os.path.exists(mpath) else empty_manifest()
    if a.asi:
        if not (a.mod_version and VERSION.match(a.mod_version) and a.game_pe):
            ap.error("--asi needs --mod-version a.b.c and --game-pe")
        pe = a.game_pe.upper().replace("0X", "")
        if not PE.match(pe):
            ap.error("--game-pe: 8 hex digits")
        name = "cdmp-{}-{}.asi".format(a.mod_version, pe)
        try:
            signed = sign_core(open(a.asi, "rb").read(), key_pem)
        except ValueError as e:
            sys.exit("--asi: {}".format(e))
        dst = os.path.join(a.www, "files", name)
        if os.path.exists(dst):  # a re-run: ECDSA signatures differ each time, so keep the published copy if it is this build
            old = open(dst, "rb").read()
            if old[:-CORE_TRAILER] == signed[:-CORE_TRAILER] and core_verifies(old, public_raw(key_pem)):
                signed = old
        import tempfile
        with tempfile.TemporaryDirectory() as td:
            tmp = os.path.join(td, name)
            with open(tmp, "wb") as f:
                f.write(signed)
            sha, size, url = add_file(tmp, name, a.www, a.dry_run)
        m["mods"][pe] = (a.mod_version, sha, size, url)
    if a.loader:
        if not (a.loader_version and VERSION.match(a.loader_version)):
            ap.error("--loader needs --loader-version a.b.c")
        if not authenticode_size(open(a.loader, "rb").read()):
            ap.error("--loader: the loader must be Authenticode-signed (it is the file Windows and antivirus see)")
        sha, size, url = add_file(a.loader, "cdmp-loader-{}.asi".format(a.loader_version), a.www, a.dry_run)
        m["loader"] = (a.loader_version, sha, size, url)
    if a.remove_loader:
        m["loader"] = None
    if a.launcher:
        if not (a.launcher_version and VERSION.match(a.launcher_version)):
            ap.error("--launcher needs --launcher-version a.b.c")
        sha, size, url = add_file(a.launcher, "CDMP-Launcher-{}.exe".format(a.launcher_version), a.www, a.dry_run)
        m["launcher"] = (a.launcher_version, sha, size, url)
    if a.app:
        if not (a.app_version and VERSION.match(a.app_version)) or a.min_shell < 1:
            ap.error("--app needs --app-version a.b.c (and --min-shell >= 1)")
        import pefile
        fv = pefile.PE(a.app, fast_load=True)
        fv.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_RESOURCE"]])
        got = next((v.decode() for fi in getattr(fv, "FileInfo", []) for e in fi for st in getattr(e, "StringTable", [])
                    for k, v in st.entries.items() if k == b"FileVersion"), "")
        fv.close()
        if ".".join(got.split(".")[:3]) != a.app_version:
            ap.error("--app: the dll says it is {!r}, not {}".format(got, a.app_version))
        sha, size, url = add_file(a.app, "CdmpLauncherApp-{}.dll".format(a.app_version), a.www, a.dry_run)
        m["app"] = (a.app_version, a.min_shell, sha, size, url)
    if a.remove_app:
        m["app"] = None
    for pe in a.remove_mod:
        m["mods"].pop(pe.upper().replace("0X", ""), None)
    if a.remove_launcher:
        m["launcher"] = None
    if a.clear_notice:
        m["notice"] = None
    if a.notice:
        m["notice"] = (a.notice[0], a.notice[1])
    for pe in a.clear_status:
        m["status"].pop(pe.upper().replace("0X", ""), None)
    for pe, state, text in a.status:
        m["status"][pe] = (state, text)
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
    extra = [e for e in (m["launcher"], m.get("loader")) if e]
    for entry in list(m["mods"].values()) + extra:
        body = fetch(entry[3])
        if len(body) != entry[2] or hashlib.sha256(body).hexdigest() != entry[1]:
            sys.exit("the public site serves other bytes for " + entry[3])
    print("verified through {}: manifest, signature and {} file(s)".format(SITE, len(m["mods"]) + len(extra)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
