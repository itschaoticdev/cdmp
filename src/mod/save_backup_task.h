#pragma once
// [coop] save_backup=1: copies %LOCALAPPDATA%\Pearl Abyss\CD\save into
// ...\CD\save_cdmp_backups\<yyyymmdd-hhmmss>\ (newest 5 kept;
// common/save_backup.h) on a worker thread of its own, so neither the game
// nor the network thread waits for the copy. The result goes to cdmp.log.

namespace cdmp {

// Once per game session; later calls do nothing. Returns at once.
void save_backup_start_once();
// True once this session's copy is complete.
bool save_backup_done();

}  // namespace cdmp
