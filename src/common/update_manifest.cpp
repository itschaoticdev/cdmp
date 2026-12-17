#include "common/update_manifest.h"

#include <windows.h>
#include <bcrypt.h>

#include <charconv>
#include <cstring>

namespace cdmp::update {
namespace {

std::vector<std::string_view> split(std::string_view s, char sep) {
    std::vector<std::string_view> out;
    size_t at = 0;
    while (at <= s.size()) {
        const size_t e = s.find(sep, at);
        const size_t end = e == std::string_view::npos ? s.size() : e;
        if (end > at) out.push_back(s.substr(at, end - at));
        if (e == std::string_view::npos) break;
        at = e + 1;
    }
    return out;
}

bool is_hex(std::string_view s) {
    for (const char c : s) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) return false;
    }
    return !s.empty();
}

template <class T>
bool parse_num(std::string_view s, T& out, int base = 10) {
    if (s.empty()) return false;
    const auto r = std::from_chars(s.data(), s.data() + s.size(), out, base);
    return r.ec == std::errc() && r.ptr == s.data() + s.size();
}

bool url_ok(std::string_view url) {
    const std::string prefix = std::string("https://") + kUpdateHost + "/";
    if (url.size() <= prefix.size() || url.substr(0, prefix.size()) != prefix) return false;
    for (const char c : url) {
        if (c <= ' ' || c > '~' || c == '"' || c == '\\') return false;
    }
    return true;
}

// The text after `prefix` (the line's fields, single spaces, as the launcher
// reads them) and one space; false if the line does not start that way, or
// the text is too long or has anything but printable ASCII.
bool text_after(std::string_view line, const std::string& prefix, std::string& out) {
    if (line.substr(0, prefix.size()) != prefix) return false;
    std::string_view t = line.substr(prefix.size());
    if (!t.empty()) {
        if (t[0] != ' ') return false;
        t.remove_prefix(1);
    }
    if (t.size() > kMaxNoticeText) return false;
    for (const char c : t) {
        if (c < ' ' || c > '~') return false;
    }
    out.assign(t);
    return true;
}

}  // namespace

std::optional<Version> parse_version(std::string_view text) {
    Version v;
    uint32_t* parts[3] = {&v.major, &v.minor, &v.patch};
    size_t at = 0;
    for (int i = 0; i < 3; ++i) {
        size_t end = at;
        while (end < text.size() && text[end] >= '0' && text[end] <= '9') ++end;
        if (end == at || end - at > 6 || !parse_num(text.substr(at, end - at), *parts[i])) return std::nullopt;
        if (i < 2) {
            if (end >= text.size() || text[end] != '.') return std::nullopt;
            at = end + 1;
        } else if (end < text.size() && text[end] != ' ' && text[end] != '-' && text[end] != '+' && text[end] != '(') {
            return std::nullopt;
        }
    }
    return v;
}

std::string to_string(const Version& v) {
    return std::to_string(v.major) + "." + std::to_string(v.minor) + "." + std::to_string(v.patch);
}

std::optional<Manifest> parse_manifest(std::string_view text) {
    const auto lines = split(text, '\n');
    if (lines.empty()) return std::nullopt;
    auto trim = [](std::string_view l) {
        while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.remove_suffix(1);
        return l;
    };
    if (trim(lines[0]) != "cdmp-update 1") return std::nullopt;
    Manifest m;
    for (size_t i = 1; i < lines.size(); ++i) {
        const std::string_view line = trim(lines[i]);
        const auto f = split(line, ' ');
        if (f.size() >= 3 && f[0] == "notice" && (f[1] == "info" || f[1] == "warn")) {
            Notice n;
            n.warn = f[1] == "warn";
            if (text_after(line, "notice " + std::string(f[1]), n.text) && !n.text.empty()) m.notice = std::move(n);
            continue;
        }
        if (f.size() >= 3 && f[0] == "status" && f[1].size() == 8 && is_hex(f[1]) && (f[2] == "ok" || f[2] == "off")) {
            BuildStatus st;
            st.off = f[2] == "off";
            const std::string prefix = "status " + std::string(f[1]) + " " + std::string(f[2]);
            if (!parse_num(f[1], st.game_pe, 16) || !text_after(line, prefix, st.text)) continue;
            std::erase_if(m.statuses, [&](const BuildStatus& o) { return o.game_pe == st.game_pe; });
            m.statuses.push_back(std::move(st));
            continue;
        }
        if (f.size() == 5 && f[0] == "loader") {
            LoaderEntry l;
            const auto v = parse_version(f[1]);
            if (!v || f[2].size() != 64 || !is_hex(f[2]) || !parse_num(f[3], l.size) || l.size == 0 ||
                l.size > kMaxModBytes || !url_ok(f[4])) {
                continue;
            }
            l.version = *v;
            l.sha256.assign(f[2]);
            for (char& c : l.sha256) c = static_cast<char>(c >= 'A' && c <= 'F' ? c - 'A' + 'a' : c);
            l.url.assign(f[4]);
            m.loader = std::move(l);
            continue;
        }
        if (f.size() != 6 || f[0] != "mod") continue;
        ModEntry e;
        const auto v = parse_version(f[1]);
        if (!v || f[2].size() != 8 || !is_hex(f[2]) || !parse_num(f[2], e.game_pe, 16)) continue;
        if (f[3].size() != 64 || !is_hex(f[3]) || !parse_num(f[4], e.size) || e.size == 0 || e.size > kMaxModBytes ||
            !url_ok(f[5])) {
            continue;
        }
        e.version = *v;
        e.sha256.assign(f[3]);
        for (char& c : e.sha256) c = static_cast<char>(c >= 'A' && c <= 'F' ? c - 'A' + 'a' : c);
        e.url.assign(f[5]);
        m.mods.push_back(std::move(e));
    }
    return m;
}

const BuildStatus* status_for(const Manifest& m, uint32_t game_pe) {
    for (const BuildStatus& st : m.statuses) {
        if (st.game_pe == game_pe) return &st;
    }
    return nullptr;
}

std::optional<ModEntry> newer_mod(const Manifest& m, uint32_t game_pe, const Version& current) {
    std::optional<ModEntry> best;
    for (const ModEntry& e : m.mods) {
        if (e.game_pe != game_pe || !(current < e.version)) continue;
        if (!best || best->version < e.version) best = e;
    }
    return best;
}

std::optional<std::vector<uint8_t>> base64_decode(std::string_view text) {
    std::vector<uint8_t> out;
    uint32_t acc = 0;
    int bits = 0;
    bool padded = false;
    for (const char c : text) {
        int v;
        if (c >= 'A' && c <= 'Z') v = c - 'A';
        else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
        else if (c >= '0' && c <= '9') v = c - '0' + 52;
        else if (c == '+') v = 62;
        else if (c == '/') v = 63;
        else if (c == '=') { padded = true; continue; }
        else if (c == ' ' || c == '\r' || c == '\n' || c == '\t') continue;
        else return std::nullopt;
        if (padded) return std::nullopt;  // data after padding
        acc = acc << 6 | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<uint8_t>(acc >> bits));
        }
    }
    return out;
}

std::string sha256_hex(const void* data, size_t size) {
    uint8_t digest[32] = {};
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, static_cast<PUCHAR>(const_cast<void*>(data)),
                   static_cast<ULONG>(size), digest, sizeof digest) != 0) {
        return {};
    }
    static const char* kHex = "0123456789abcdef";
    std::string out;
    for (const uint8_t b : digest) {
        out += kHex[b >> 4];
        out += kHex[b & 15];
    }
    return out;
}

bool verify_signature(const uint8_t (&public_key)[64], std::string_view data, const std::vector<uint8_t>& sig) {
    if (sig.size() != 64) return false;
    uint8_t digest[32] = {};
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())),
                   static_cast<ULONG>(data.size()), digest, sizeof digest) != 0) {
        return false;
    }
    struct {
        BCRYPT_ECCKEY_BLOB head;
        uint8_t xy[64];
    } blob{};
    blob.head.dwMagic = BCRYPT_ECDSA_PUBLIC_P256_MAGIC;
    blob.head.cbKey = 32;
    std::memcpy(blob.xy, public_key, 64);
    BCRYPT_KEY_HANDLE key = nullptr;
    if (BCryptImportKeyPair(BCRYPT_ECDSA_P256_ALG_HANDLE, nullptr, BCRYPT_ECCPUBLIC_BLOB, &key,
                            reinterpret_cast<PUCHAR>(&blob), sizeof blob, 0) != 0) {
        return false;
    }
    const NTSTATUS st = BCryptVerifySignature(key, nullptr, digest, sizeof digest, const_cast<PUCHAR>(sig.data()),
                                              static_cast<ULONG>(sig.size()), 0);
    BCryptDestroyKey(key);
    return st == 0;
}

bool sign_with_throwaway_key(std::string_view data, uint8_t (&public_key)[64], std::vector<uint8_t>& sig) {
    BCRYPT_KEY_HANDLE key = nullptr;
    if (BCryptGenerateKeyPair(BCRYPT_ECDSA_P256_ALG_HANDLE, &key, 256, 0) != 0) return false;
    bool ok = BCryptFinalizeKeyPair(key, 0) == 0;
    struct {
        BCRYPT_ECCKEY_BLOB head;
        uint8_t xy[64];
    } blob{};
    ULONG got = 0;
    ok = ok && BCryptExportKey(key, nullptr, BCRYPT_ECCPUBLIC_BLOB, reinterpret_cast<PUCHAR>(&blob), sizeof blob, &got, 0) == 0;
    uint8_t digest[32] = {};
    ok = ok && BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())),
                          static_cast<ULONG>(data.size()), digest, sizeof digest) == 0;
    sig.assign(64, 0);
    ok = ok && BCryptSignHash(key, nullptr, digest, sizeof digest, sig.data(), 64, &got, 0) == 0 && got == 64;
    BCryptDestroyKey(key);
    if (ok) std::memcpy(public_key, blob.xy, 64);
    return ok;
}

bool has_core_trailer(std::string_view file) {
    return file.size() > kCoreTrailer &&
           std::memcmp(file.data() + file.size() - sizeof kCoreMagic, kCoreMagic, sizeof kCoreMagic) == 0;
}

bool verify_core(const uint8_t (&public_key)[64], std::string_view file) {
    if (!has_core_trailer(file)) return false;
    const size_t body = file.size() - kCoreTrailer;
    const auto* sig_at = reinterpret_cast<const uint8_t*>(file.data() + body);
    return verify_signature(public_key, file.substr(0, body), std::vector<uint8_t>(sig_at, sig_at + 64));
}

}  // namespace cdmp::update
