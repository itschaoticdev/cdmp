#pragma once
// Diagnostic for the horse-copy crash (docs/INFORME-CABALLO-CRASH.md and the
// outside review of it). Read-only mid-hooks at the entry of:
//   0x85FBA0  character-control (CC) update, every frame per character
//   0x8646D0  restores the actions from the load data after the character's
//             resources loaded; does nothing if byte [[CC+0x40]+0x30] == 0
//   0x2329D70 processes the pending actions (CC+0xA8 flag, CC+0x80 list)
// For the watched keys only (the copy 0xB010F002 and the sender's horse), it
// logs every change of the CC's action state, straight to the log file so the
// last lines survive a crash. Containment (optional): the copy's CC update
// (0x85FBA0 and the following 0x860D30) is skipped while its main layer has a
// chart but no current action. Build 1.0.0.2976.

#include <cstdint>

namespace cdmp::net {

// Call once (after the world exists). `contain` enables the skip.
bool horse_diag_install(bool contain);
// The sender's horse key, to watch it next to the copy (any thread).
void horse_diag_watch(uint32_t key);
// Writer thread, regularly: summary lines.
void horse_diag_tick();
// The last copy (horse or enemy) whose CC update entered on THIS thread and
// when (GetTickCount64), 0 if none: the crash log names it.
uint32_t horse_diag_last_copy_here(uint64_t& at_ms);

// An enemy copy's action layers as its last CC update saw them (any thread).
struct CopyActionState {
    bool no_action = false;  // a layer has a chart but no current action / playback
    bool pending = false;    // CC+0xA8: an action is queued and applies soon
    uint64_t seen_at_ms = 0; // GetTickCount64 of that update
};
// False if no CC update of that copy was seen (not created yet, or never).
bool horse_diag_copy_state(uint32_t key, CopyActionState& out);
// The copy went: its slot no longer answers for it.
void horse_diag_forget_copy(uint32_t key);
// True if the horse copy's last CC update (within max_age_ms) showed its lower
// action layer playing something (or no lower chart at all); false if that
// layer has a chart but nothing playing, or the copy was not updated lately.
bool horse_diag_horse_lower_playing(uint64_t max_age_ms);
// The same for the horse copy's main (upper) action layer, layer 0.
bool horse_diag_horse_upper_playing(uint64_t max_age_ms);
// How many actions the game has queued for the horse copy so far (its pending-action function saw one):
// an injected action the game refused never shows here (0.5.131 PairPicker).
uint64_t horse_diag_copy_queued();
// How many actions for the horse copy the game refused because the copy was still loading (0.5.137).
uint64_t horse_diag_copy_load_refused();

}  // namespace cdmp::net
