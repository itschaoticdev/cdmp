#pragma once
// Passive logger for the game's internal client<->server messages ("Troc").
// Hooks the two byte-level funnels with mid-hooks at their entry points and
// only COPIES packets out; nothing is modified, blocked or delayed beyond a
// short memcpy. A writer thread turns the copies into:
//   cdmp_packets.log  one line per packet (direction, name, opcode, hex preview)
//                     plus per-opcode statistics every 10 s
//   cdmp_packets.bin  full packet bytes for offline analysis (format in .cpp)

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

#include "common/placed_gate.h"

namespace cdmp::net {

// `dir` is the mod's folder; `stop` is the mod-wide stop event. With
// record=false the hooks still feed co-op but nothing is written to disk.
bool sniffer_install(const std::wstring& dir, HANDLE stop, bool record = true);

// Capture on request (common/capture_format.h, mod/capture_upload.cpp): the CDMP developer's
// server asked for this session's packets. Recording starts within ~10 ms if it was off
// (before or after sniffer_install), and <stem>.ticket is written next to this session's
// cdmp_packets_<stamp>.bin so the next start sends it. Any thread; the first ticket wins.
void sniffer_record_request(const std::string& ticket);
// "C:\...\cdmp_packets_<stamp>" of this session's files, or "" when none are written (yet).
std::wstring sniffer_current_stem();

// Experimental (combat tests): queue a client->server packet (u16 opcode |
// u8 slot | u16 len | payload) for the game's own in-process server. It is
// posted from inside the next real ClientNet::PostPacket call, on that game
// thread, with the channel/flags real packets use. False if not possible.
bool sniffer_inject_c2s(std::vector<uint8_t> packet);
// The world is loading (GameLoadingStartReq until 1.5 s after
// LoadingCompleteAck): nothing of ours goes in either way. Any thread.
bool sniffer_world_loading();
// 0.5.121: our character's placement as the player reader saw it (placed_gate.h), from every read.
// While it is not placed (a respawn or teleport with no loading screen) and for 3 s after, nothing
// of ours goes into the game, as during a loading screen. Any thread.
void sniffer_note_local_read(PlacedGate::Read r);
// What was delivered to the game for one enemy copy (log fragment): its Move
// and StartAction Acks, how many while the game knew the actor, and their
// timestamps against the client's game clock at delivery (first and last).
std::string sniffer_enemy_delivery(uint32_t key);

}  // namespace cdmp::net
