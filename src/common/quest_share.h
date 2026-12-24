#pragma once
// Shared campaign progress ([coop] shared_quests=1, off by default): each player keeps their own world and
// save; when one finishes a quest step, the other player's game finishes the same step IF it is in progress
// there too. Nothing is ever started or skipped for anybody. Both players must have it on.
//
// The idea (tell the partner's own quest server to finish the step, only when it is under way) comes from
// Seamless Co-op+ by Asher Sheets and his Discord playtester team (GPL-3.0, NOTICE.md there; CREDITS.md here).
// This code is written for CDMP and game 4090, whose quest routine takes other arguments.
//
// This header is the pure half (no game, no Windows): the messages and what to do with a partner's steps.
// Wire (RelKind::Quest): u8 format (1) | u8 type | type StepDone: u32 step key.

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <optional>
#include <span>
#include <vector>

namespace cdmp::quest_share {

inline constexpr uint8_t kFormat = 1;
enum class Type : uint8_t {
    Hello = 1,     // the sender shares quests (sent once per connection)
    StepDone = 2,  // the sender's game finished this step
};
struct Message {
    Type type = Type::Hello;
    uint32_t key = 0;
};

inline std::vector<uint8_t> encode(const Message& m) {
    std::vector<uint8_t> b{kFormat, static_cast<uint8_t>(m.type)};
    if (m.type == Type::StepDone) {
        b.resize(6);
        std::memcpy(b.data() + 2, &m.key, 4);
    }
    return b;
}
inline std::optional<Message> decode(std::span<const uint8_t> b) {
    if (b.size() < 2 || b[0] != kFormat) return std::nullopt;
    Message m;
    if (b[1] == static_cast<uint8_t>(Type::Hello) && b.size() == 2) return m;
    if (b[1] != static_cast<uint8_t>(Type::StepDone) || b.size() != 6) return std::nullopt;
    m.type = Type::StepDone;
    std::memcpy(&m.key, b.data() + 2, 4);
    if (m.key == 0 || m.key == 0xFFFFFFFFu) return std::nullopt;
    return m;
}

// Record +0xCD, the state of a step the quest server keeps "in progress" (game 4090, exe+0x1BB6450).
enum StepState : uint8_t { kStepComplete = 0, kStepRunning = 1, kStepNotBegun = 2, kStepLocked = 3 };
// Would the game's own "complete this step" (its operation 1) complete it in this state? begin_first: the
// mission info's +0x12, a step that has to be begun before it can be completed.
inline bool can_complete(uint8_t state, bool begin_first) {
    return state <= kStepNotBegun && !(state == kStepNotBegun && begin_first);
}

// What our quest server answered for one step.
enum class Outcome : uint8_t {
    Finished,     // done here now, by the game's own routine
    NotUnderWay,  // not in progress here (not started yet, locked, or already done)
    Refused,      // the game's routine said no, or the step is of a kind we do not touch
    Unavailable,  // the quest server could not be asked now (loading...)
};

// The partner's finished steps waiting for ours: a step may start here later than there (a cutscene, the way
// there, the one before it following too), so "not in progress" is asked again: often for the first minute,
// then now and then, about ten minutes in all. Time in which our quest server could not be asked (loading, no
// character) does not count, up to kMaxAgeMs.
class Inbox {
public:
    static constexpr uint32_t kRetryMs = 3000;
    static constexpr uint32_t kSlowRetryMs = 15000;
    static constexpr uint32_t kQuickTries = 20;
    static constexpr uint32_t kMaxTries = 56;
    static constexpr uint32_t kMaxAgeMs = 1800000;
    static constexpr uint32_t kDoneMs = 60000;
    static constexpr size_t kMaxPending = 32;

    // False: refused (already waiting, just finished here, or too many).
    bool add(uint32_t key, uint32_t now_ms) {
        std::erase_if(done_, [&](const Done& d) { return now_ms - d.ms >= kDoneMs; });
        if (items_.size() >= kMaxPending) return false;
        for (const auto& d : done_) {
            if (d.key == key) return false;
        }
        for (const auto& i : items_) {
            if (i.key == key) return false;
        }
        items_.push_back({key, now_ms, now_ms, 0, false});
        return true;
    }
    // Our own game finished this step: the partner's is no longer wanted (it could finish a repeatable step
    // the next time it starts), and what waits for a later step is asked about soon.
    void finished_here(uint32_t key, uint32_t now_ms) {
        std::erase_if(items_, [&](const Item& i) { return i.key == key; });
        note_done(key, now_ms);
    }
    // The next step to ask our quest server about; it stays "asked" until answer().
    std::optional<uint32_t> next(uint32_t now_ms) {
        for (auto& i : items_) {
            if (i.asked) return std::nullopt;  // one at a time, in order
        }
        for (auto& i : items_) {
            if (static_cast<int32_t>(now_ms - i.next_ms) < 0) continue;
            i.asked = true;
            return i.key;
        }
        return std::nullopt;
    }
    // True when the step is settled (finished, refused or waited long enough) and forgotten.
    bool answer(uint32_t key, Outcome o, uint32_t now_ms) {
        const auto it = std::find_if(items_.begin(), items_.end(), [&](const Item& i) { return i.key == key; });
        if (it == items_.end()) return false;
        if (o == Outcome::NotUnderWay) ++it->tries;
        const bool again = (o == Outcome::NotUnderWay || o == Outcome::Unavailable) && it->tries < kMaxTries &&
                           now_ms - it->since_ms < kMaxAgeMs;
        if (again) {
            it->asked = false;
            it->next_ms = now_ms + (it->tries < kQuickTries ? kRetryMs : kSlowRetryMs);
            return false;
        }
        items_.erase(it);
        if (o == Outcome::Finished) note_done(key, now_ms);
        return true;
    }
    size_t size() const { return items_.size(); }
    void clear() {
        items_.clear();
        done_.clear();
    }

private:
    struct Item {
        uint32_t key, since_ms, next_ms, tries;
        bool asked;
    };
    struct Done {
        uint32_t key, ms;
    };
    void note_done(uint32_t key, uint32_t now_ms) {
        std::erase_if(done_, [&](const Done& d) { return d.key == key || now_ms - d.ms >= kDoneMs; });
        done_.push_back({key, now_ms});
        for (auto& i : items_) {
            if (!i.asked && static_cast<int32_t>(i.next_ms - now_ms) > 1000) i.next_ms = now_ms + 1000;
        }
    }
    std::deque<Item> items_;
    std::vector<Done> done_;
};

// Our own finished steps on their way to the partner. While a save loads, and kSettleMs after it, the game
// finishes steps that are not progress: not queued. A loading screen of the story or of a fast travel is
// another thing: the steps it ends are real (player logs 12-23/24: 8 of 8 began with our character in the world,
// 9 of 9 false ones with it gone for 25 s). The rest wait until the partner is known to share and the message is
// really accepted for sending; a lost connection puts back what was not confirmed. The same step again within
// kRepeatMs is one.
class Outbox {
public:
    static constexpr uint32_t kSettleMs = 10000;
    static constexpr uint32_t kInWorldMs = 1000;  // our character was there this shortly before the loading screen
    static constexpr uint32_t kRepeatMs = 30000;
    static constexpr size_t kMaxWaiting = 64;

    void note_loading(bool loading, bool in_world, uint32_t now_ms) {
        if (loading && !loading_ && !(seen_world_ && now_ms - world_ms_ < kInWorldMs)) save_loading_ = true;
        if (in_world && !loading) {
            seen_world_ = true;
            world_ms_ = now_ms;
        }
        if (loading) {
            loaded_ms_ = now_ms;
        } else if (now_ms - loaded_ms_ >= kSettleMs) {
            save_loading_ = false;
        }
        loading_ = loading;
    }
    // No save is loading, nor did one just now.
    bool settled() const { return !save_loading_; }
    bool loading() const { return loading_; }
    // False: not queued (a save loads, a repeat, or too many waiting).
    bool add(uint32_t key, uint32_t now_ms) {
        std::erase_if(recent_, [&](const Recent& r) { return now_ms - r.ms >= kRepeatMs; });
        if (key == 0 || !settled() || waiting_.size() >= kMaxWaiting) return false;
        for (const auto& r : recent_) {
            if (r.key == key) return false;
        }
        recent_.push_back({key, now_ms});
        waiting_.push_back(key);
        return true;
    }
    std::optional<uint32_t> front() const {
        return waiting_.empty() ? std::nullopt : std::optional<uint32_t>(waiting_.front());
    }
    void sent() {
        if (waiting_.empty()) return;
        if (unconfirmed_.size() >= kMaxWaiting) unconfirmed_.pop_front();
        unconfirmed_.push_back(waiting_.front());
        waiting_.pop_front();
    }
    // Everything sent so far arrived.
    void confirmed() { unconfirmed_.clear(); }
    // The connection broke: what may not have arrived goes first on the next one.
    void link_lost() {
        waiting_.insert(waiting_.begin(), unconfirmed_.begin(), unconfirmed_.end());
        unconfirmed_.clear();
    }
    void clear() {
        waiting_.clear();
        unconfirmed_.clear();
        recent_.clear();
    }

private:
    struct Recent {
        uint32_t key, ms;
    };
    std::deque<uint32_t> waiting_, unconfirmed_;
    std::vector<Recent> recent_;
    uint32_t loaded_ms_ = 0, world_ms_ = 0;
    bool loading_ = false, save_loading_ = false, seen_world_ = false;
};

}  // namespace cdmp::quest_share
