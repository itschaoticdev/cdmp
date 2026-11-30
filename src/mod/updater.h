#pragma once
// Auto-update of cdmp.asi ([update] auto=1 in cdmp.ini, the default). A
// background thread, once per game start (20 s in, so it never slows the
// start-up), reads the signed manifest (common/update_manifest.h). If it has a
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

}  // namespace cdmp::updater
