#pragma once
// Pure parts of the live log (mod/live_log.cpp): what a line becomes before it
// leaves the PC, the JSON bodies sent to cdmp.breakneckhosting.com, and the
// in-memory queue. No Windows, no network: unit-tested in tests/tests.cpp.

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <vector>

namespace cdmp::live {

// Limits shared with tools/reports/cdmp_reports.py (/api/live, /api/report).
inline constexpr size_t kMaxLineBytes = 2000;         // server: max line 2000 chars
inline constexpr size_t kMaxBatchLines = 2000;        // server: max lines per request
inline constexpr size_t kMaxBatchBytes = 768 * 1024;  // server: body <= 1 MB
inline constexpr size_t kQueueBytes = 2 * 1024 * 1024;     // oldest lines dropped past this
inline constexpr size_t kSessionBytes = 5 * 1024 * 1024;   // sent per game session, at most
inline constexpr size_t kCrashLogBytes = 850 * 1024;       // server: MAX_FILE 900 KB

// The room code works like a password for the session: replaced by
// "<room code>" wherever it appears. Same rule as cdmp_reports.py ROOM_CODE:
// XXXX-XXXX-XXXX-XXXX of 0-9 A-Z without I L O U, or the 16 characters
// undashed when one of them is a letter past F (so hex numbers stay).
void scrub_room_codes(std::string& s);

// Valid UTF-8 without control characters (tab kept), at most max_bytes,
// never cut inside a character. Invalid bytes become '?'.
std::string clean_line(std::string_view s, size_t max_bytes = kMaxLineBytes);

void json_escape_append(std::string& out, std::string_view s);

struct Header {
    std::string session;  // 32 hex
    std::string version;  // "0.4.4 (build C341A18F)"
    std::string role;     // "host" | "guest"
    std::string name;     // player name from cdmp.ini
};
// {"session":..,"version":..,"role":..,"name":..,"dropped":N,"lines":[..]}
std::string live_body(const Header& h, const std::vector<std::string>& lines, uint64_t dropped);

// The /api/report body of an automatic crash upload: the log's tail (where
// the Fault is) cut at a line start to fit max_bytes.
std::string crash_report_body(std::string_view version, std::string_view name, std::string_view game,
                              std::string_view log_text, size_t max_bytes = kCrashLogBytes);

// A previous session's log worth sending: the mod logged a fault, or the
// game's crash handler ran ("[Crash]" through game_errors).
bool log_shows_crash(std::string_view log_text);
// 0.5.135 (DARKL, LA Luka 12-20: InstantSurgery.asi faults ~3 s after the game starts quitting, in nearly every
// session since 0.5.46): the module of another mod that faulted after "marked as a clean exit" - the game was
// already quitting, so not a CDMP crash and not uploaded. "" if the log does not show that.
std::string quit_crash_mod(std::string_view log_text);
// 0.5.145: the log stops within 5 s of a fault in another mod, with no clean exit: that mod's name, else "".
std::string stop_crash_mod(std::string_view log_text);
// "1.0.0.3840" from the "Host version: ..." line, or "".
std::string game_version_in_log(std::string_view log_text);

// FNV-1a 64, to remember which crash logs went already.
uint64_t fnv1a(std::string_view s);

// 3 s -> 6 -> 12 ... 60 s.
uint32_t next_backoff_ms(uint32_t current_ms);

// Lines waiting to be sent: oldest dropped past cap_bytes.
class LineQueue {
public:
    explicit LineQueue(size_t cap_bytes = kQueueBytes) : cap_(cap_bytes) {}
    void push(std::string line);
    // Up to max_lines / max_bytes from the front (at least one line if any).
    std::vector<std::string> take(size_t max_lines = kMaxBatchLines, size_t max_bytes = kMaxBatchBytes);
    // Lines put back at the front after a failed send (oldest first).
    void put_back(std::vector<std::string> lines);
    void clear();
    size_t lines() const { return q_.size(); }
    size_t bytes() const { return bytes_; }
    uint64_t dropped() const { return dropped_; }
    void set_cap(size_t cap_bytes);

private:
    void trim();
    std::deque<std::string> q_;
    size_t bytes_ = 0;
    size_t cap_;
    uint64_t dropped_ = 0;
};

}  // namespace cdmp::live
