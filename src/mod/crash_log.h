#pragma once
#include <string>
// Crash lines for cdmp.log. The game's own crash handler only says
// "[Crash] 덤프 보내는 중..." (sending dump) and the dump stays on the
// player's PC, so a crash report told us nothing about where it happened
// (karna 11-28: crash 300 ms after an enemy copy went in). A first vectored
// exception handler logs each new fault in the game (exe+RVA, the address it
// touched, the registers, return addresses on the stack, and the copy this
// thread last updated), then lets the game handle it as before.

namespace cdmp {

// Call once, early. Safe to call more than once.
bool crash_log_install();

// How many Fault lines were written this run (for the last-exit marker).
int crash_log_faults();

// 0.5.99: where the last Fault line was ("exe+0x...", "X.asi+0x... (another mod)"), "" if none. Copied, not
// allocated, in the handler; read by the last-exit marker.
std::string crash_log_last_site();
// 0.5.107: when that last Fault line was (GetTickCount64), 0 if none.
unsigned long long crash_log_last_ms();

// 0.5.102: called in the handler after each Fault line with its site ("D3D12Core.dll+0x49C1"). It runs inside
// the crash handler: no allocation, no locks - only fixed buffers and plain Win32 file calls.
using FaultHook = void (*)(const char* site);
void crash_log_on_fault(FaultHook hook);

}  // namespace cdmp
