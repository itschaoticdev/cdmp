#pragma once
// Capture on request (common/capture_format.h): with the live log on and [report] capture=1 (the
// default), the mod asks the CDMP developer's server once per start whether it wants this
// session's packets. Only players the developer named (tools/reports/capture_rules.py) get a yes;
// then the sniffer records (net::sniffer_record_request) and the NEXT start sends that capture,
// compressed, in parts, and deletes it (a capture the player recorded anyway is kept).

#include <string>

namespace cdmp::capture_upload {

struct Settings {
    std::wstring dir;     // the mod's folder (where cdmp_packets_* are)
    std::string version;  // mod version, for the User-Agent
    std::string name;     // player name
    std::string role;     // "host" | "guest"
    std::string build;    // game PE timestamp, 8 hex
    bool ask = true;      // false: only send captures already asked for ([sniffer] enabled=0)
    unsigned upload_delay_ms = 45000;  // earlier captures go after this (let the game load first)
};

// Starts the background thread (low priority). Once per game start.
void start(const Settings& s);
// At exit: tells the thread to stop between parts (at most ~1 s wait); what was not sent goes next start.
void stop();

}  // namespace cdmp::capture_upload
