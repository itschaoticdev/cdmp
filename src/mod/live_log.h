#pragma once
// Live log (on by default; [report] live_log=0 in cdmp.ini turns it off): every line of cdmp.log
// is also sent, a few seconds later, to the CDMP developer's server
// (https://cdmp.breakneckhosting.com/api/live, tools/reports/cdmp_reports.py),
// so a session can be followed while it is played. Room codes are removed
// first. If the previous session ended in a crash, its log is sent once to
// /api/report when the game starts again.

#include <string>

namespace cdmp::live_log {

inline constexpr const char* kServer = "cdmp.breakneckhosting.com";

// Right after log::open: lines are kept (up to 256 KB) until start() decides,
// so the session's first lines (version, config) are not lost.
void begin();

struct Settings {
    bool enabled = false;
    std::wstring dir;     // the folder of cdmp.log (its cdmp.1.log = the previous session)
    std::string version;  // "0.4.4 (build C341A18F)"
    std::string name;     // player name
    bool host = false;
    // "previous run did not exit cleanly (...)" or "" (last_exit.h): added on
    // top of the previous session's log when that log is sent after a crash.
    std::string previous_exit;
};
// Turns the live log on (a sender thread) or off (the kept lines go away).
void start(const Settings& s);

// Best-effort: sends what is left (at most ~3 s), then stops the thread.
void stop();

}  // namespace cdmp::live_log
