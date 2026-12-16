"""py -3.12 -I capture_unpack.py <capture folder name or path> [--dir C:\\cdmp_reports]

Turns a capture sent by the mod (captures\\<when>-<name>-<ticket8>\\capture.cdz: frames of
"CDZ1" u32 index u32 count u32 raw_len u32 comp_len + LZMS data, src/common/capture_format.h) back into
the sniffer's cdmp_packets.bin next to it. Windows only (the Compression API in cabinet.dll, like the mod).
"""
import argparse
import ctypes
import os
import sys
from ctypes import wintypes

LZMS = 5  # COMPRESS_ALGORITHM_LZMS


def _cabinet():
    cab = ctypes.WinDLL("cabinet.dll", use_last_error=True)
    cab.CreateDecompressor.argtypes = [wintypes.DWORD, ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p)]
    cab.CreateDecompressor.restype = wintypes.BOOL
    cab.Decompress.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t,
                               ctypes.POINTER(ctypes.c_size_t)]
    cab.Decompress.restype = wintypes.BOOL
    cab.CloseDecompressor.argtypes = [ctypes.c_void_p]
    cab.CreateCompressor.argtypes = [wintypes.DWORD, ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p)]
    cab.CreateCompressor.restype = wintypes.BOOL
    cab.Compress.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t,
                             ctypes.POINTER(ctypes.c_size_t)]
    cab.Compress.restype = wintypes.BOOL
    cab.CloseCompressor.argtypes = [ctypes.c_void_p]
    return cab


def lzms_compress(raw):
    """Same as the mod's compress_block (for tests)."""
    cab = _cabinet()
    h = ctypes.c_void_p()
    if not cab.CreateCompressor(LZMS, None, ctypes.byref(h)):
        raise OSError(ctypes.get_last_error(), "CreateCompressor")
    try:
        need = ctypes.c_size_t(0)
        cab.Compress(h, raw, len(raw), None, 0, ctypes.byref(need))
        out = ctypes.create_string_buffer(need.value)
        got = ctypes.c_size_t(0)
        if not cab.Compress(h, raw, len(raw), out, need.value, ctypes.byref(got)):
            raise OSError(ctypes.get_last_error(), "Compress")
        return out.raw[:got.value]
    finally:
        cab.CloseCompressor(h)


def frames(data):
    """-> [(index, count, raw_len, payload)] in file order; ValueError on a damaged file."""
    out, at = [], 0
    while at < len(data):
        if data[at:at + 4] != b"CDZ1" or at + 20 > len(data):
            raise ValueError("damaged capture at byte {}".format(at))
        index, count, raw_len, comp_len = (int.from_bytes(data[at + i:at + i + 4], "little") for i in (4, 8, 12, 16))
        payload = data[at + 20:at + 20 + comp_len]
        if len(payload) != comp_len:
            raise ValueError("capture cut off in part {}".format(index))
        out.append((index, count, raw_len, payload))
        at += 20 + comp_len
    if not out or [f[0] for f in out] != list(range(out[0][1])):
        raise ValueError("parts missing or out of order")
    return out


def unpack(data):
    cab = _cabinet()
    h = ctypes.c_void_p()
    if not cab.CreateDecompressor(LZMS, None, ctypes.byref(h)):
        raise OSError(ctypes.get_last_error(), "CreateDecompressor")
    try:
        parts = []
        for index, _, raw_len, payload in frames(data):
            buf = ctypes.create_string_buffer(raw_len)
            got = ctypes.c_size_t(0)
            if not cab.Decompress(h, payload, len(payload), buf, raw_len, ctypes.byref(got)) or got.value != raw_len:
                raise ValueError("part {} does not decompress ({})".format(index, ctypes.get_last_error()))
            parts.append(buf.raw[:raw_len])
        return b"".join(parts)
    finally:
        cab.CloseDecompressor(h)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("capture")
    ap.add_argument("--dir", default=r"C:\cdmp_reports")
    a = ap.parse_args()
    d = a.capture if os.path.isdir(a.capture) else os.path.join(a.dir, "captures", a.capture)
    src = os.path.join(d, "capture.cdz")
    with open(src, "rb") as f:
        raw = unpack(f.read())
    if raw[:4] != b"CDPK":
        print("warning: not a cdmp_packets .bin (no CDPK header)")
    out = os.path.join(d, "cdmp_packets.bin")
    with open(out, "wb") as f:
        f.write(raw)
    print("{} -> {} ({} MB, game PE {:08X})".format(src, out, len(raw) >> 20, int.from_bytes(raw[8:12], "little")))
    return 0


if __name__ == "__main__":
    sys.exit(main())
