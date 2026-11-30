#pragma once
// The last-exit marker file, cdmp_last_exit.txt next to cdmp.log (format:
// common/exit_marker.h). While the mod runs the file says clean=0 with the
// uptime and the last co-op state; a clean exit rewrites it with clean=1.
// Every write goes to a temporary file first and is renamed over the marker.

#include <string>

namespace cdmp::last_exit {

// At start, before anything else writes the marker: reads the previous run's
// marker and starts this run's (clean=0). Returns the note for the log when
// the previous run did not exit cleanly, "" otherwise.
std::string begin(const std::wstring& dir, const std::string& version);

// The current state ("connected to 'Bob' as guest, ..."); written when it
// changed or every 30 s (the uptime). Network thread.
void update(const std::string& state);

// Clean exit: from cdmp::stop() (test host) ...
void mark_clean();
// ... or from DllMain at process exit (the game quits): no allocation, no
// waiting on a lock (another thread may have died holding it), only kernel32
// file calls. A marker that cannot be written then stays clean=0.
void on_process_exit();

}  // namespace cdmp::last_exit
