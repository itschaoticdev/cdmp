#pragma once
// 0.5.102 (clcg4 12-13, bruno 12-11): on a few Streamline (DLSS) PCs the game crashes in D3D12Core.dll
// 3 ms after the overlay's hooks go in. The 0.5.77 rule turned the overlay off only after TWO such crashes.
// A fault in the graphics stack this soon after the overlay went in is that crash: the crash handler leaves
// cdmp_overlay_fault.txt, and the next start after an unclean exit turns the overlay off after ONE crash.
#include <cstdint>
#include <cstring>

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

}  // namespace cdmp::overlay_guard
