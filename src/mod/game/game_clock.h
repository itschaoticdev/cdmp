#pragma once
// The client's game clock, the "now" its handlers use for the network buffers
// of remote actors and that stamps our own Reqs: exe+0x1416B80 (on the
// client's threads, a value cached once per frame) plus the client-to-server
// offset [exe+0x6D69438] that ServerTimeInfoAck sets
// (movimiento-remoto-cliente.md section 2, pausa-copia-congelada.md).
// It stops while the game is paused in a menu. Read only, every read guarded;
// no game function is called.

#include <cstdint>
#include <optional>

namespace cdmp::game {

// nullopt if the clock is not readable or not running yet. Includes the correction below.
std::optional<uint64_t> client_game_clock_ms();
// The read as is, without the correction (to measure it against our own Reqs).
std::optional<uint64_t> client_game_clock_raw_ms();
// Added to every client_game_clock_ms(): set by the capture when the read and the
// timestamps the client puts on our own Reqs stop agreeing (they agree at start; after
// a loading screen on 1.0.0.3850 the copies behaved as if they did not, 12-03).
void set_client_clock_correction_ms(int64_t ms);
int64_t client_clock_correction_ms();

}  // namespace cdmp::game
