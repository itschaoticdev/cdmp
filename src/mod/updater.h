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
//
// 12-17, signed loader: cdmp.asi is now a small code-signed loader and the mod is cdmp-core.dll, which ends
// in our own signature (common/update_manifest.h verify_core); the loader runs nothing else. Updates then go
// to cdmp-core.dll (same swap) and must carry that signature. An install from before (cdmp.asi = the mod)
// switches itself once the list has a loader line and its own file is signed; a newer loader on the list
// replaces cdmp.asi the same way.

#include <string>

namespace cdmp::updater {

struct Settings {
    bool enabled = true;
    std::wstring asi_path;  // our own module file: cdmp-core.dll under the loader, else cdmp.asi
    std::string version;    // CDMP_VERSION, "0.4.6"
};
void start(const Settings& s);
// The version installed this session for the next start ("" if none), e.g.
// "0.5.99": a peer on another build then needs only a restart here (0.5.100).
std::string installed_version();
// 0.5.134: the update server said this is the newest mod for this game build (false until it answered).
bool newest();

}  // namespace cdmp::updater
