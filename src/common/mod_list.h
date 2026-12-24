#pragma once
// 0.5.114: the other mods each player runs, compared when the two connect (Kody 12-16: "mods work in
// co-op"). Each side sends its list once per partner as RelKind::Mods (older builds acknowledge and drop
// it, no protocol bump): every other .asi plus the proxy DLLs in the game folder (ReShade / RenoDX
// dxgi.dll, second ASI loaders...), each with its size and a hash of its file. A mod only one of the two
// runs, or another version of it, is the usual reason the two games behave differently; it is logged and
// named once on screen. Pure (tests/mod_list_tests.inc).
//
// Wire: u8 format (1) | u16 n | n x (u8 name length | name | u32 size | u32 hash).

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace cdmp::mod_list {

struct Entry {
    std::string name;   // lower case file name, "reshade.asi"
    uint32_t size = 0;  // bytes
    uint32_t hash = 0;  // fnv1a of the file (its first kHashBytes)
    bool operator==(const Entry&) const = default;
};

inline constexpr uint8_t kFormat = 1;
inline constexpr size_t kMaxEntries = 128;
inline constexpr size_t kMaxName = 64;
inline constexpr size_t kHashBytes = 16 * 1024 * 1024;

inline uint32_t fnv1a(std::span<const uint8_t> bytes, uint32_t h = 2166136261u) {
    for (uint8_t b : bytes) {
        h ^= b;
        h *= 16777619u;
    }
    return h;
}

// Printable ASCII, lower case, at most kMaxName ("" = unusable).
inline std::string clean_name(std::string_view in) {
    std::string out;
    for (char c : in) {
        if (out.size() >= kMaxName) break;
        const auto u = static_cast<unsigned char>(c);
        if (u < 0x20 || u > 0x7E) {
            out += '?';
        } else {
            out += static_cast<char>(u >= 'A' && u <= 'Z' ? u + 32 : u);
        }
    }
    return out;
}

// DLLs a mod puts next to the game exe to be loaded in its place (wrappers / loaders). Lower case.
inline bool is_proxy_dll(std::string_view lower) {
    static constexpr std::string_view kProxies[] = {
        "dxgi.dll",     "d3d11.dll",    "d3d12.dll",      "d3d9.dll",       "dinput8.dll",
        "version.dll",  "winmm.dll",    "winhttp.dll",    "dsound.dll",     "xinput1_3.dll",
        "xinput1_4.dll", "xinput9_1_0.dll", "wininet.dll", "opengl32.dll",  "dbghelp.dll",
        "reshade64.dll", "renodx.dll"};
    return std::find(std::begin(kProxies), std::end(kProxies), lower) != std::end(kProxies);
}

inline std::vector<uint8_t> encode(const std::vector<Entry>& entries) {
    std::vector<uint8_t> out;
    out.push_back(kFormat);
    const auto n = static_cast<uint16_t>(std::min(entries.size(), kMaxEntries));
    out.push_back(static_cast<uint8_t>(n & 0xFF));
    out.push_back(static_cast<uint8_t>(n >> 8));
    auto put32 = [&](uint32_t v) {
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
    };
    for (size_t i = 0; i < n; ++i) {
        const std::string name = clean_name(entries[i].name);
        out.push_back(static_cast<uint8_t>(name.size()));
        out.insert(out.end(), name.begin(), name.end());
        put32(entries[i].size);
        put32(entries[i].hash);
    }
    return out;
}

// nullopt for another format, too many entries, an empty or oversize name, or a byte too many or few.
inline std::optional<std::vector<Entry>> decode(std::span<const uint8_t> b) {
    if (b.size() < 3 || b[0] != kFormat) return std::nullopt;
    const size_t n = b[1] | (static_cast<size_t>(b[2]) << 8);
    if (n > kMaxEntries) return std::nullopt;
    size_t at = 3;
    auto get32 = [&](uint32_t& v) {
        if (at + 4 > b.size()) return false;
        v = 0;
        for (int i = 0; i < 4; ++i) v |= static_cast<uint32_t>(b[at + i]) << (8 * i);
        at += 4;
        return true;
    };
    std::vector<Entry> out;
    for (size_t i = 0; i < n; ++i) {
        if (at >= b.size()) return std::nullopt;
        const size_t len = b[at++];
        if (len == 0 || len > kMaxName || at + len > b.size()) return std::nullopt;
        Entry e;
        e.name = clean_name(std::string_view(reinterpret_cast<const char*>(b.data() + at), len));
        at += len;
        if (!get32(e.size) || !get32(e.hash)) return std::nullopt;
        out.push_back(std::move(e));
    }
    if (at != b.size()) return std::nullopt;
    return out;
}

struct Diff {
    std::vector<std::string> only_ours;    // we run it, they don't
    std::vector<std::string> only_theirs;  // they run it, we don't
    std::vector<std::string> differ;       // both, another file (version)
    bool empty() const { return only_ours.empty() && only_theirs.empty() && differ.empty(); }
};

inline Diff diff(const std::vector<Entry>& ours, const std::vector<Entry>& theirs) {
    Diff d;
    auto find = [](const std::vector<Entry>& v, const std::string& name) {
        return std::find_if(v.begin(), v.end(), [&](const Entry& e) { return e.name == name; });
    };
    for (const auto& e : ours) {
        const auto it = find(theirs, e.name);
        if (it == theirs.end()) {
            d.only_ours.push_back(e.name);
        } else if (it->size != e.size || it->hash != e.hash) {
            d.differ.push_back(e.name);
        }
    }
    for (const auto& e : theirs) {
        if (find(ours, e.name) == ours.end()) d.only_theirs.push_back(e.name);
    }
    for (auto* v : {&d.only_ours, &d.only_theirs, &d.differ}) {
        std::sort(v->begin(), v->end());
        v->erase(std::unique(v->begin(), v->end()), v->end());
    }
    return d;
}

inline std::string names(const std::vector<std::string>& v, size_t max_names) {
    std::string out;
    for (size_t i = 0; i < v.size() && i < max_names; ++i) out += (i ? ", " : "") + v[i];
    if (v.size() > max_names) out += " +" + std::to_string(v.size() - max_names) + " more";
    return out;
}

// 0.5.146: DLLs that only load .asi mods. Each player has whichever name suits (our launcher itself installs
// winmm.dll), so they are no difference between two games. Overlay DLLs (dxgi, d3d, ReShade) still count.
inline bool is_loader_dll(const std::string& lower) {
    static constexpr std::string_view kLoaders[] = {"dinput8.dll",     "version.dll",     "winmm.dll",
                                                    "winhttp.dll",     "dsound.dll",      "xinput1_3.dll",
                                                    "xinput1_4.dll",   "xinput9_1_0.dll", "wininet.dll"};
    return std::find(std::begin(kLoaders), std::end(kLoaders), lower) != std::end(kLoaders);
}

// One line for the screen ("" when the two run the same mods, mod loaders aside).
inline std::string notice(Diff d, const std::string& partner, size_t max_names = 3) {
    for (auto* v : {&d.only_ours, &d.only_theirs, &d.differ}) std::erase_if(*v, is_loader_dll);
    if (d.empty()) return {};
    const std::string who = partner.empty() ? std::string("the other player") : partner;
    std::string out = "Mods differ from " + who + ":";
    if (!d.only_ours.empty()) out += " you have " + names(d.only_ours, max_names) + " (they don't);";
    if (!d.only_theirs.empty()) out += " they have " + names(d.only_theirs, max_names) + " (you don't);";
    if (!d.differ.empty()) out += " other version: " + names(d.differ, max_names) + ";";
    out.back() = '.';
    out += " Run the same mods if something looks different.";
    return out;
}

// Every name, for the log.
inline std::string log_line(const Diff& d, size_t their_count) {
    if (d.empty()) return "the other player runs the same " + std::to_string(their_count) + " other mod(s) as we do";
    return "only ours: [" + names(d.only_ours, kMaxEntries) + "] only theirs: [" + names(d.only_theirs, kMaxEntries) +
           "] other version: [" + names(d.differ, kMaxEntries) + "]";
}

}  // namespace cdmp::mod_list
