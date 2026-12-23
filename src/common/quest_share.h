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

// What our quest server answered for one step.
enum class Outcome : uint8_t {
    Finished,     // done here now, by the game's own routine
    NotUnderWay,  // not in progress here (not started yet, or already done)
    Refused,      // the game's routine said no, or the step is of a kind we do not touch
    Unavailable,  // the quest server could not be asked now (loading...)
};

// The partner's finished steps waiting for ours: a step may start here a little later than there (the one
// before it is following too), so "not in progress" is asked again for a while and then dropped.
class Inbox {
public:
    static constexpr uint32_t kWaitMs = 60000;
    static constexpr uint32_t kRetryMs = 3000;
    static constexpr size_t kMaxPending = 32;

    // False: refused (already waiting, or too many).
    bool add(uint32_t key, uint32_t now_ms) {
        if (items_.size() >= kMaxPending) return false;
        for (const auto& i : items_) {
            if (i.key == key) return false;
        }
        items_.push_back({key, now_ms, now_ms, false});
        return true;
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
        const bool again = o == Outcome::NotUnderWay || o == Outcome::Unavailable;
        if (again && now_ms - it->since_ms < kWaitMs) {
            it->asked = false;
            it->next_ms = now_ms + kRetryMs;
            return false;
        }
        items_.erase(it);
        return true;
    }
    size_t size() const { return items_.size(); }
    void clear() { items_.clear(); }

private:
    struct Item {
        uint32_t key, since_ms, next_ms;
        bool asked;
    };
    std::deque<Item> items_;
};

// Our own finished steps on their way to the partner. A step finished during a loading screen or in the last
// kSettleMs after one is not queued (a save being loaded is not progress). The rest wait until the partner is
// known to share and the message is really accepted for sending. The same step again within kRepeatMs is one.
class Outbox {
public:
    static constexpr uint32_t kSettleMs = 10000;
    static constexpr uint32_t kRepeatMs = 30000;
    static constexpr size_t kMaxWaiting = 64;

    void note_loading(bool loading, uint32_t now_ms) {
        if (loading) {
            loaded_ms_ = now_ms;
            seen_loading_ = true;
        } else if (now_ms - loaded_ms_ >= kSettleMs) {
            seen_loading_ = false;
        }
        loading_ = loading;
    }
    bool settled() const { return !loading_ && !seen_loading_; }
    // False: not queued (loading, a repeat, or too many waiting).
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
        if (!waiting_.empty()) waiting_.pop_front();
    }
    void clear() {
        waiting_.clear();
        recent_.clear();
    }

private:
    struct Recent {
        uint32_t key, ms;
    };
    std::deque<uint32_t> waiting_;
    std::vector<Recent> recent_;
    uint32_t loaded_ms_ = 0;
    bool loading_ = false, seen_loading_ = false;
};

}  // namespace cdmp::quest_share
