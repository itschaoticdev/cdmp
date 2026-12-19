#pragma once
// 0.5.102 (clcg4 12-13, bruno 12-11): on a few Streamline (DLSS) PCs the game crashes in D3D12Core.dll
// 3 ms after the overlay's hooks go in. The 0.5.77 rule turned the overlay off only after TWO such crashes.
// A fault in the graphics stack this soon after the overlay went in is that crash: the crash handler leaves
// cdmp_overlay_fault.txt, and the next start after an unclean exit turns the overlay off after ONE crash.
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

namespace cdmp::overlay_guard {

inline constexpr uint64_t kSuspectMs = 15000;  // the crashes seen came 2-3 ms after; probe + first frames

// site as crash_log writes it: "D3D12Core.dll+0x49C1". Pure; no allocation (called in the crash handler).
inline bool fault_suspect(const char* site, uint64_t ms_since_overlay) {
    if (!site || ms_since_overlay > kSuspectMs) return false;
    static const char* const kGraphics[] = {"d3d12core.dll+", "d3d12.dll+", "dxgi.dll+", "sl.interposer.dll+",
                                            "sl.common.dll+", "sl.dlss_g.dll+"};
    char low[40] = {};
    for (size_t i = 0; i + 1 < sizeof low && site[i]; ++i) {
        const char ch = site[i];
        low[i] = ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : ch;
    }
    for (const char* g : kGraphics) {
        if (std::strncmp(low, g, std::strlen(g)) == 0) return true;
    }
    return false;
}

// 0.5.133 (machiats 12-19): 0.5.108 died while its overlay was being set up, the next start turned the overlay off,
// then updated to 0.5.132 - which kept it off for a crash in an older version's overlay code. The off file now
// carries a "mod <version>" line; an off file from another version (or one with no such line: 0.5.132 and older)
// gets one fresh try on this version, at most kMaxVersionRetries times on a PC, so a PC where the overlay really
// crashes is not crashed again at every update.
inline constexpr int kMaxVersionRetries = 3;

inline std::string off_file_version(std::string_view text) {
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string_view::npos) end = text.size();
        std::string_view line = text.substr(at, end - at);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.remove_suffix(1);
        if (line.size() > 4 && line.substr(0, 4) == "mod ") return std::string(line.substr(4));
        at = end + 1;
    }
    return {};
}

// retries = fresh tries already given on this PC for an older version's off file.
inline bool retry_off_for_new_version(std::string_view off_text, std::string_view running, int retries) {
    if (retries >= kMaxVersionRetries) return false;
    return off_file_version(off_text) != running;
}

}  // namespace cdmp::overlay_guard
