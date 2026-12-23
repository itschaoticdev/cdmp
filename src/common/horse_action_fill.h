#pragma once
// 0.5.126: the horse copy starts from a whole horse action (both action layers).
//
// 12-17 (0.5.123), three sessions lost the horse copy ("got no action in N s ... removed"):
//  - Axl: the other horse only ever sent upper 0x27FE18E9 with no lower action. The learnt lower action
//    (0xF5150415, from Axl's own horse) went in, yet layer 0 never started either: the copy stood with
//    nothing playing on both layers until the 10 s give-up.
//  - shadowmaxxl / Friend: both horses sent upper-only actions all session, so no lower action was ever
//    learnt; layer 0 started (other upper actions), layer 1 never did.
// Every working 4090 session started the copy with a horse action that had BOTH layers (upper 0xA9D16F76
// or 0x622E5BEC with lower 0xF5150415): 19 of 24 sessions learnt one, the copy's layer 1 played in all.
//
// So: the action records [0, kRecordsLen) of a horse action with both layers set ("the pair") replace a
// delivered horse action's records while the copy's layer 0 plays nothing (or it is the load's first
// action); while only layer 1 is empty, its lower record alone goes in (the 0.4.8 fill). The pair is saved
// next to the game (one file, tagged with the game's PE timestamp) so a player whose horses send no pair
// in a session still has the one from an earlier session.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

namespace cdmp::horse_fill {

inline constexpr size_t kRecordsLen = 0x8A;  // upper record [0, 0x45) + lower record [0x45, 0x8A)
// +0x00 of the StartAction is the actor's key, not part of the action: never copied (0.5.128; 0.5.126 copied it,
// so a pair learnt from our OWN horse named our real horse in the copy's action).
inline constexpr size_t kKeyLen = 4;
inline constexpr size_t kUpperNew = 0x08;
inline constexpr size_t kLowerBegin = 0x45;
inline constexpr size_t kLowerNew = 0x4D;

inline uint32_t u32_at(const uint8_t* p, size_t at) {
    uint32_t v = 0;
    std::memcpy(&v, p + at, sizeof v);
    return v;
}

// True if these action records start an action on both layers.
inline bool is_pair(const uint8_t* records, size_t n) {
    return n >= kRecordsLen && u32_at(records, kUpperNew) != 0 && u32_at(records, kLowerNew) != 0;
}

// 0.5.131 built-in pair, for players whose horses never send one (shadowmaxxl/Friend/Manu 12-17, Chainis Fud
// 12-18: only upper 0x27FE18E9, lower 0). The horse idle start most horses send: upper 0x00000000>0xA9D16F76,
// lower 0x00000000>0xF5150415 (17 players' horses sent 0xA9D16F76, 25 sent 0xF5150415; copies took it 298
// times). Bytes from nmmta's 0.5.130 logs 12-18 ("learnt from our own horse", the same in 3 sessions).
// 0.5.128-0.5.130 had felix's horse's 0xB27AA54E>0xE851DFDF (sent by 2 players' horses only): Tenshi's copy
// of Chainis Fud's horse 12-18 never took it (50 deliveries, the game never queued one; the same action
// learnt from the copy's own horse took at once on Manu's 12-17). Key field zeroed (never used).
inline constexpr uint8_t kDefaultPair[kRecordsLen] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x76, 0x6F, 0xD1, 0xA9, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00,
    0xAB, 0xAA, 0xAA, 0x3E, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x3F, 0x60, 0x60,
    0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x15, 0x04, 0x15, 0xF5, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x3F, 0x60, 0x60, 0x00, 0x00, 0x00,
    0x00, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00};

// 0.5.131: which pair the copy starts from, and when to give one up. A pair the game does not take is one
// whose actions the copy's horse does not have (above): the game queues a taken action at once (horse_diag
// PENDING), so a pair delivered with no queued action within kTakeWaitMs counts as refused; refused
// kMaxRefused times, the next source is tried. Order: learnt from the copy's own horse this session, the
// saved one, the built-in one, learnt from our own horse this session.
enum Source : int { kFromTheirHorse = 0, kSaved = 1, kBuiltIn = 2, kFromOurHorse = 3, kSources = 4 };
inline constexpr uint64_t kTakeWaitMs = 3000;
inline constexpr int kMaxRefused = 2;

class PairPicker {
public:
    void set(int src, bool have) { have_[src] = have; }
    // The source to use now, or -1 when none is left.
    int pick() const {
        for (int s = 0; s < kSources; ++s) {
            if (have_[s] && refused_[s] < kMaxRefused) return s;
        }
        return -1;
    }
    // A pair from `src` was delivered at now_ms; `queued` = the game's count of queued copy actions then,
    // `loading` = its count of copy actions refused because the copy was still loading.
    void tried(int src, uint64_t now_ms, uint64_t queued, uint64_t loading = 0) {
        if (open_) return;  // the earlier try is still being judged
        open_ = true;
        src_ = src;
        at_ = now_ms;
        queued_ = queued;
        loading_ = loading;
    }
    // Judges the open try. -> the source just given up (refused kMaxRefused times), or -1.
    // 0.5.137 (nmmta 12-22): an action refused because the copy is still loading says nothing about the pair (a
    // far copy loads for 10 s and more, and both tries of a good pair were spent in that time): not counted.
    int settle(uint64_t now_ms, uint64_t queued, uint64_t loading = 0) {
        if (!open_) return -1;
        if (queued != queued_) {  // the game queued it: this source works
            open_ = false;
            refused_[src_] = 0;
            taken_[src_] = true;
            return -1;
        }
        if (now_ms - at_ < kTakeWaitMs) return -1;
        open_ = false;
        if (loading != loading_) return -1;
        if (taken_[src_]) return -1;  // took before: a late or lost delivery, not a refusal
        return ++refused_[src_] == kMaxRefused ? src_ : -1;
    }
    bool given_up(int src) const { return refused_[src] >= kMaxRefused; }

private:
    bool have_[kSources] = {};
    int refused_[kSources] = {};
    bool taken_[kSources] = {};
    bool open_ = false;
    int src_ = 0;
    uint64_t at_ = 0, queued_ = 0, loading_ = 0;
};

// Puts the pair's two action records into a StartAction, keeping its own key.
inline void apply_pair(uint8_t* req, const uint8_t* pair) {
    std::memcpy(req + kKeyLen, pair + kKeyLen, kRecordsLen - kKeyLen);
}

enum class Fill { None, Lower, Pair };

// What goes into a horse action delivered to the copy.
// action_is_pair / action_has_lower: what its own records name. first: it loads the copy (no layer state
// yet). upper_playing / lower_playing: the copy's layers at its last update (false when not updated lately).
inline Fill choose(bool action_is_pair, bool action_has_lower, bool first, bool upper_playing, bool lower_playing,
                   bool have_pair, bool have_lower) {
    if (action_is_pair) return Fill::None;
    if ((first || !upper_playing) && have_pair) return Fill::Pair;
    if (!action_has_lower && !lower_playing && have_lower) return Fill::Lower;
    return Fill::None;
}

// Save file: "CDHP" | u32 version 1 | u32 game PE timestamp | kRecordsLen bytes.
inline constexpr uint32_t kMagic = 0x50484443;  // "CDHP"
inline constexpr size_t kFileLen = 12 + kRecordsLen;

inline std::vector<uint8_t> to_file(uint32_t pe_stamp, const uint8_t* records) {
    std::vector<uint8_t> out(kFileLen);
    const uint32_t head[3] = {kMagic, 1, pe_stamp};
    std::memcpy(out.data(), head, sizeof head);
    std::memcpy(out.data() + 12, records, kRecordsLen);
    return out;
}

// The pair in a save file, if it is one, for this game build.
inline std::optional<std::vector<uint8_t>> from_file(const std::vector<uint8_t>& f, uint32_t pe_stamp) {
    if (f.size() != kFileLen) return std::nullopt;
    if (u32_at(f.data(), 0) != kMagic || u32_at(f.data(), 4) != 1 || u32_at(f.data(), 8) != pe_stamp) {
        return std::nullopt;
    }
    std::vector<uint8_t> rec(f.begin() + 12, f.end());
    if (!is_pair(rec.data(), rec.size())) return std::nullopt;
    return rec;
}

}  // namespace cdmp::horse_fill
