#pragma once
// Auto-update of cdmp.asi ([update] auto=1 in cdmp.ini, the default). A
// background thread, 20 s after the game starts (so it never slows the start-up) and then
// every 30 minutes until an update is in place
// - reads the signed manifest (common/update_manifest.h). If it has a
// newer mod for THIS game build, the file is downloaded, checked (size,
// SHA-256 from the signed manifest) and swapped in: the running cdmp.asi is
// renamed to cdmp.asi.old (Windows allows renaming a loaded DLL) and the new
// one takes its name. The game keeps the old one loaded; the new version runs
// from the next start. cdmp.asi.old goes at the next start.

#include <string>

namespace cdmp::updater {

struct Settings {
    bool enabled = true;
    std::wstring asi_path;  // our own module file
    std::string version;    // CDMP_VERSION, "0.4.6"
};
void start(const Settings& s);
// The version installed this session for the next start ("" if none), e.g.
// "0.5.99": a peer on another build then needs only a restart here (0.5.100).
std::string installed_version();

}  // namespace cdmp::updater
