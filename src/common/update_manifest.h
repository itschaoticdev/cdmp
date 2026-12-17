#pragma once
// Auto-update manifest (tools/update/publish_update.py writes and signs it):
//   https://cdmp.breakneckhosting.com/update/manifest.txt  (+ manifest.txt.sig)
// ASCII, LF lines:
//   cdmp-update 1
//   mod <a.b.c> <game PE timestamp, 8 hex> <sha256 hex> <size> <https url>
//   launcher <a.b.c> <sha256 hex> <size> <https url>
//   loader <a.b.c> <sha256 hex> <size> <https url>         (12-17: the signed cdmp.asi loader, src/loader)
//   notice <info|warn> <text to the end of the line>       (a message for everyone)
//   status <game PE timestamp> <ok|off> <text to the end of the line>
//                                    (off = co-op known broken on that game build)
// Other line kinds are ignored, so older mods and launchers read a list with
// notice/status lines exactly as before. The .sig is base64 of a 64-byte ECDSA P-256
// signature (r||s) over SHA-256 of the exact manifest bytes; only a manifest
// signed by the key in common/update_key.h is believed.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cdmp::update {

struct Version {
    uint32_t major = 0, minor = 0, patch = 0;
    friend bool operator<(const Version& a, const Version& b) {
        if (a.major != b.major) return a.major < b.major;
        if (a.minor != b.minor) return a.minor < b.minor;
        return a.patch < b.patch;
    }
    friend bool operator==(const Version& a, const Version& b) {
        return a.major == b.major && a.minor == b.minor && a.patch == b.patch;
    }
};
// "0.4.5" (anything after the third number, like " (build ...)", is ignored).
std::optional<Version> parse_version(std::string_view text);
std::string to_string(const Version& v);

struct ModEntry {
    Version version;
    uint32_t game_pe = 0;
    std::string sha256;  // 64 lowercase hex digits
    uint64_t size = 0;
    std::string url;
};
struct Notice {
    bool warn = false;
    std::string text;
};
struct BuildStatus {
    uint32_t game_pe = 0;
    bool off = false;  // co-op is known not to work on this build
    std::string text;
};
struct LoaderEntry {
    Version version;
    std::string sha256;  // 64 lowercase hex digits
    uint64_t size = 0;
    std::string url;
};
struct Manifest {
    std::vector<ModEntry> mods;
    std::optional<LoaderEntry> loader;  // the last valid loader line
    std::optional<Notice> notice;      // the last valid notice line
    std::vector<BuildStatus> statuses;  // one per game build (the last line wins)
};
// Only `mod` lines that are complete and sane are kept (https url on
// kUpdateHost, size 1 B..32 MB, 64-hex sha). Notice/status text: printable
// ASCII only, at most kMaxNoticeText characters (it ends up in the log; no
// control characters to fake extra lines); a bad one is skipped. Nullopt if
// the first line is not "cdmp-update 1".
std::optional<Manifest> parse_manifest(std::string_view text);

inline constexpr const char* kUpdateHost = "cdmp.breakneckhosting.com";
inline constexpr uint64_t kMaxModBytes = 32ull * 1024 * 1024;
inline constexpr size_t kMaxNoticeText = 300;

// The status line for this game build, or null.
const BuildStatus* status_for(const Manifest& m, uint32_t game_pe);

// The mod to install for this game build if it is newer than `current`.
std::optional<ModEntry> newer_mod(const Manifest& m, uint32_t game_pe, const Version& current);

// base64 (standard alphabet, optional padding, whitespace ignored).
std::optional<std::vector<uint8_t>> base64_decode(std::string_view text);
// SHA-256 as 64 lowercase hex digits.
std::string sha256_hex(const void* data, size_t size);
// ECDSA P-256 / SHA-256 check of `sig` (64 B r||s) over `data` with the raw
// public key X||Y (64 B).
bool verify_signature(const uint8_t (&public_key)[64], std::string_view data, const std::vector<uint8_t>& sig);

// 12-17: signed mod files. cdmp-core.dll (the mod, loaded by the Authenticode-signed loader cdmp.asi,
// src/loader) ends in a 72-byte trailer that Windows ignores: a 64-byte ECDSA P-256 signature (r||s, the
// update key) over SHA-256 of every byte before the trailer, then the 8 bytes "CDMPSIG1". The loader only
// loads a core whose trailer verifies, so a mod update needs no new code-signing certificate signature.
// tools/update/publish_update.py appends it to every mod it publishes.
inline constexpr char kCoreMagic[8] = {'C', 'D', 'M', 'P', 'S', 'I', 'G', '1'};
inline constexpr size_t kCoreTrailer = 64 + sizeof kCoreMagic;
inline constexpr const wchar_t* kCoreName = L"cdmp-core.dll";
// The file carries the trailer (says nothing about whether it verifies).
bool has_core_trailer(std::string_view file);
// The trailer is there and signs the rest of the file under `public_key`.
bool verify_core(const uint8_t (&public_key)[64], std::string_view file);

// Tests only: signs `data` with a fresh throwaway P-256 key; its public half
// in `public_key`. False if BCrypt failed.
bool sign_with_throwaway_key(std::string_view data, uint8_t (&public_key)[64], std::vector<uint8_t>& sig);

}  // namespace cdmp::update
