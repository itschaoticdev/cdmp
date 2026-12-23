#pragma once
// The game half of shared campaign progress (common/quest_share.h): sees our quest server finish a step and
// makes it finish one of the partner's, if that step is in progress here. docs/research/campaign-4090.md.

#include <cstdint>
#include <vector>

#include "common/quest_share.h"

namespace cdmp::net {

enum class QuestMode { Off = 0, Shared = 1, WatchOnly = 2 };  // WatchOnly: logs finished steps, changes nothing

// Once, after the world exists. Off installs nothing. False (with a log line) if this game's code is not
// exactly the one this was made for.
bool quest_link_install(QuestMode mode);
bool quest_link_shared();  // installed, mode Shared

// Any thread: steps our quest server finished by itself since the last call (never the ones asked for below).
std::vector<uint32_t> quest_link_take_finished();
// Ask our quest server to finish this step if it is in progress; one at a time. The answer comes from
// quest_link_take_answer() (Unavailable if the server did not run it within 5 s).
// Only while quest_link_idle().
void quest_link_ask(uint32_t key);
bool quest_link_idle();  // nothing asked, no answer waiting
struct QuestAnswer {
    uint32_t key = 0;
    quest_share::Outcome outcome = quest_share::Outcome::Unavailable;
    uint32_t code = 0;  // the game's own result when it refused
    bool faulted = false;  // the feature has switched itself off
};
bool quest_link_take_answer(QuestAnswer& out);

}  // namespace cdmp::net
