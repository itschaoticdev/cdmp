#include "mod/net/menu_pause.h"

#include <windows.h>

#include <atomic>
#include <cstring>

#include <safetyhook.hpp>

#include "mod/game/hook_head.h"
#include "mod/game/offsets.h"
#include "mod/log.h"

namespace cdmp::net {
namespace {
namespace off = game::build_4014;

SafetyHookInline g_hook;
std::atomic<bool> g_active{false};
std::atomic<uint32_t> g_kept{0};

float __fastcall ui_time_scale(void* self) {
    const float v = g_hook.call<float>(self);
    if (g_active.load(std::memory_order_relaxed) && v < 1.0f) {
        if (g_kept.fetch_add(1, std::memory_order_relaxed) == 0) {
            log::info("Menu pause: a menu tried to slow the world (scale {:.2f}); kept at 1 for co-op", v);
        }
        return 1.0f;
    }
    return v;
}

}  // namespace

bool menu_pause_install() {
    if (g_hook) return true;
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    bool other_mod = false;
    const std::string why =
        base == off::kImageBase
            ? game::head_usable(base + off::kUiTimeScale, off::kUiTimeScaleHead, sizeof off::kUiTimeScaleHead, &other_mod)
            : std::string("other image base");
    if (!why.empty()) {
        log::warn("Menu pause: UI time scale function not recognised ({}); menus still pause the world", why);
        return false;
    }
    g_hook = safetyhook::create_inline(reinterpret_cast<void*>(base + off::kUiTimeScale),
                                       reinterpret_cast<void*>(ui_time_scale));
    log::info("Menu pause: hook {}{}", g_hook ? "installed" : "FAILED to install",
              other_mod ? " (on top of another mod's)" : "");
    return static_cast<bool>(g_hook);
}

void menu_pause_set_active(bool on) {
    if (g_active.exchange(on) != on && g_hook) {
        log::info("Menu pause: menus {} the world now", on ? "no longer pause" : "pause");
    }
}

bool menu_pause_installed() { return static_cast<bool>(g_hook); }

}  // namespace cdmp::net
