#pragma once
// Freeze watch (0.5.68): when the game stops presenting frames for kStallMs while it is the foreground
// window, the present thread is suspended for a moment, its registers and the top of its stack are
// copied, it is resumed, and only then the copy is read: "Freeze: ..." lines with the code it was in
// (exe+0x..., cdmp.asi+0x..., a driver DLL). Idea from CrimsonDesertTogether (samuelcardillo, GPL-3.0,
// freeze_watchdog.cpp); written here from scratch.
#include <windows.h>

namespace cdmp {

// Starts the watch thread (needs the overlay's Present hooks for the frame count). stop = the mod's stop event.
void freeze_watch_start(HANDLE stop);

}  // namespace cdmp
