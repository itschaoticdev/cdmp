#pragma once
// 0.5.154: why the game drops an action for the horse copy, and what we do about it.
//
// Axl, Tenshi (12-17/18), sawye and Isai_Gignac (12-23/24) had a horse copy that loaded and then never took one
// action: "82 found, 0 queued". Between the StartActionAck handler (exe+0xD12B00) and the queue (0x2691A90) an
// action is dropped without a word when:
//   1. 0x155BAA0: [[CC+0x60]+0x10] bit 0 ("not driven by the network") is set and the message's force byte is 0;
//   2. 0x9CFE20: its stamp (the actor's [AI+0x18]) is below the last one taken, [[CC+0x58]+8];
//   3. 0x9CFE20 / 0x9D0170: a layer names an action that is in neither of the layer's lists
//      ([[CC+0x88+8i]+0x118] and [CC+0x70+8i]); ONE missing layer refuses both.
// The old logs do not say which one it was, so each is dealt with where it is decided, for the copy only, and the
// game's answer is logged. (4: 0x2691A90, the playing action may not be interrupted - never with empty layers.)
//
// Raw reads of the game's memory: the caller guards them (SEH).

#include <cstddef>
#include <cstdint>

namespace cdmp::horse_gate {

template <class T>
T at(uintptr_t p) { return *reinterpret_cast<const T*>(p); }

inline constexpr size_t kRecord = 0x78;  // the two layer records behind r8; +0 = the action
// Horse idles, seen from many horses (horse_action_fill.h).
inline constexpr uint32_t kIdles[] = {0x27FE18E9, 0xA9D16F76, 0x622E5BEC};

inline uint32_t list_size(uintptr_t list) { return list ? at<uint32_t>(list + 0x20) : 0; }

// As the game's 0x27AB0E0 (a sorted array of {handle, handle, action}), one by one.
inline bool in_list(uintptr_t list, uint32_t action) {
    const uint32_t n = list_size(list);
    if (!n || n > 100000) return false;
    const uintptr_t v = at<uintptr_t>(list + 0x18);
    for (uint32_t i = 0; v && i < n; ++i) {
        const uintptr_t e = v + i * 24;
        const uintptr_t a = at<uintptr_t>(e + 0x10);
        if (!at<uintptr_t>(e) || !at<uintptr_t>(e + 8) || !a || !at<uint8_t>(a + 0x111)) continue;
        if (at<uint32_t>(a + 0x18) == action) return true;
    }
    return false;
}

inline uintptr_t layer_list(uintptr_t cc, int layer) {
    const uintptr_t l = at<uintptr_t>(cc + 0x88 + 8 * layer);
    return l ? at<uintptr_t>(l + 0x118) : 0;
}
inline uintptr_t base_list(uintptr_t cc, int layer) { return at<uintptr_t>(cc + 0x70 + 8 * layer); }
inline bool has_action(uintptr_t cc, int layer, uint32_t action) {
    return in_list(layer_list(cc, layer), action) || in_list(base_list(cc, layer), action);
}
inline bool layer0_playing(uintptr_t cc) {
    const uintptr_t l = at<uintptr_t>(cc + 0x88);
    return l && at<uintptr_t>(l + 0x10) && at<uintptr_t>(l + 0x18);
}

// 0.5.157 (hamoo + night_ 12-25, Tsu 12-24): some mounts have NO lower-layer actions at all (upper 6429, lower 0).
// The game runs the owner's own one with layer 1 empty every frame ("real ... L1 cur=false play=false chart=true"),
// and took 41 of 41 of the copy's actions, but our "a layer plays nothing" guards read it as a copy still without an
// action: its movement was skipped for minutes and it was given up. True only when layer 0 plays, layer 1 is wholly
// empty and no list has a lower action for it: a horse that merely waits for its lower action is still guarded.
inline bool upper_only(uintptr_t cc) {
    if (!cc || !layer0_playing(cc)) return false;
    const uintptr_t l = at<uintptr_t>(cc + 0x90);
    if (!l || at<uintptr_t>(l + 0x10) || at<uintptr_t>(l + 0x18)) return false;
    return list_size(layer_list(cc, 1)) == 0 && list_size(base_list(cc, 1)) == 0;
}

struct Result {
    uint32_t asked[2] = {}, given[2] = {};
    uint64_t stamp = 0, last = 0;
    bool old_stamp = false;
    uint32_t lists[2][2] = {};  // per layer: actions in its own list, in the base list
    bool changed() const { return old_stamp || asked[0] != given[0] || asked[1] != given[1]; }
};

// At the start of 0x9CFE20: rcx = cc, r8 = records (the caller's own copy), r9 = stamp.
inline Result open(uintptr_t cc, uintptr_t records, uint64_t& stamp) {
    Result r;
    r.stamp = stamp;
    if (const uintptr_t t = at<uintptr_t>(cc + 0x58)) r.last = at<uint64_t>(t + 8);
    if (stamp < r.last) stamp = r.last, r.old_stamp = true;
    for (int i = 0; i < 2; ++i) {
        uint32_t& want = *reinterpret_cast<uint32_t*>(records + i * kRecord);
        r.asked[i] = want;
        r.lists[i][0] = list_size(layer_list(cc, i));
        r.lists[i][1] = list_size(base_list(cc, i));
        if (want && !has_action(cc, i, want)) {
            if (i == 1) {
                want = 0;  // the upper one alone is a whole action to the game
            } else if (!layer0_playing(cc)) {
                for (uint32_t idle : kIdles) {
                    if (has_action(cc, 0, idle)) {
                        want = idle;
                        break;
                    }
                }
            }
        }
        r.given[i] = want;
    }
    return r;
}

// Before 0x155BAA0: true if the network flag was off for this actor; it is on afterwards.
inline bool open_network(uintptr_t cc) {
    const uintptr_t f = at<uintptr_t>(cc + 0x60);
    if (!f || !(at<uint8_t>(f + 0x10) & 1)) return false;
    *reinterpret_cast<uint8_t*>(f + 0x10) &= 0xFE;
    return true;
}

}  // namespace cdmp::horse_gate
