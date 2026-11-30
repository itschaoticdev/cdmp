#pragma once
// Copy of the game's save folder before co-op touches anything
// ([coop] save_backup=1): %LOCALAPPDATA%\Pearl Abyss\CD\save is copied to
// ...\CD\save_cdmp_backups\<yyyymmdd-hhmmss>\ and only the newest kKeep
// backups stay. The copy goes to "<name>.partial" first and is renamed when
// complete, so a copy cut short (the game closed) never counts as a backup
// and is removed on the next run. Only folders named like ours are ever
// deleted. No game, no Windows API: paths are passed in, so it is unit-tested
// on a temporary folder. The mod runs it on a worker thread (save_backup_task).

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace cdmp::save_backup {

inline constexpr size_t kKeep = 5;
inline constexpr uint64_t kMaxBytes = 4ull << 30;  // a save folder bigger than this is not ours to copy
inline constexpr std::string_view kPartial = ".partial";

// "20261130-153000" or, for a second backup in the same second, "20261130-153000-2".
inline std::string stamp(int year, int month, int day, int hour, int minute, int second) {
    char b[32];
    std::snprintf(b, sizeof b, "%04d%02d%02d-%02d%02d%02d", year, month, day, hour, minute, second);
    return b;
}

inline bool is_backup_name(std::string_view n) {
    if (n.size() < 15) return false;
    for (size_t i = 0; i < 15; ++i) {
        if (i == 8 ? n[i] != '-' : (n[i] < '0' || n[i] > '9')) return false;
    }
    if (n.size() == 15) return true;
    if (n[15] != '-' || n.size() == 16 || n.size() > 19) return false;
    return std::all_of(n.begin() + 16, n.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// Which of these backup names to delete so that the newest `keep` stay.
// Names that are not ours are never in the result.
inline std::vector<std::string> to_remove(std::vector<std::string> names, size_t keep) {
    std::erase_if(names, [](const std::string& n) { return !is_backup_name(n); });
    // Newest first; "-2" after its base name, as it was made later.
    std::sort(names.begin(), names.end(), [](const std::string& a, const std::string& b) {
        const auto base_a = a.substr(0, 15), base_b = b.substr(0, 15);
        if (base_a != base_b) return base_a > base_b;
        const int na = a.size() > 16 ? std::stoi(a.substr(16)) : 1;
        const int nb = b.size() > 16 ? std::stoi(b.substr(16)) : 1;
        return na > nb;
    });
    if (names.size() <= keep) return {};
    return {names.begin() + static_cast<ptrdiff_t>(keep), names.end()};
}

struct Result {
    enum class Status { Done, NoSave, TooBig, Failed };
    Status status = Status::Failed;
    std::string name;  // the backup folder's name
    uint64_t files = 0, bytes = 0;
    std::vector<std::string> removed;  // older backups deleted
    std::string error;
};

namespace detail {
inline std::string to_utf8(const std::filesystem::path& p) {
    const auto u = p.u8string();
    return std::string(u.begin(), u.end());
}
}  // namespace detail

// Copies save_dir into root/<stamp>, then trims root to the newest `keep`.
inline Result run(const std::filesystem::path& save_dir, const std::filesystem::path& root,
                  const std::string& stamp_name, size_t keep = kKeep, uint64_t max_bytes = kMaxBytes) {
    namespace fs = std::filesystem;
    Result r;
    std::error_code ec;
    if (!fs::is_directory(save_dir, ec)) {
        r.status = Result::Status::NoSave;
        return r;
    }
    for (fs::recursive_directory_iterator it(save_dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code fe;
        if (it->is_regular_file(fe)) {
            ++r.files;
            r.bytes += it->file_size(fe);
        }
    }
    if (ec) {
        r.error = ec.message();
        return r;
    }
    if (r.bytes > max_bytes) {
        r.status = Result::Status::TooBig;
        return r;
    }
    fs::create_directories(root, ec);
    if (ec) {
        r.error = "cannot create " + detail::to_utf8(root) + ": " + ec.message();
        return r;
    }
    // Leftovers of a copy cut short.
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string n = detail::to_utf8(it->path().filename());
        if (n.size() > kPartial.size() && n.ends_with(kPartial) &&
            is_backup_name(std::string_view(n).substr(0, n.size() - kPartial.size()))) {
            std::error_code re;
            fs::remove_all(it->path(), re);
        }
    }
    r.name = stamp_name;
    for (int n = 2; fs::exists(root / r.name, ec) && n < 100; ++n) r.name = stamp_name + "-" + std::to_string(n);
    const fs::path partial = root / (r.name + std::string(kPartial));
    fs::copy(save_dir, partial, fs::copy_options::recursive, ec);
    if (!ec) fs::rename(partial, root / r.name, ec);
    if (ec) {
        r.error = ec.message();
        std::error_code re;
        fs::remove_all(partial, re);
        return r;
    }
    r.status = Result::Status::Done;
    std::vector<std::string> names;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code de;
        const std::string n = detail::to_utf8(it->path().filename());
        // The one just made always stays (even if the clock went back).
        if (it->is_directory(de) && n != r.name) names.push_back(n);
    }
    for (const auto& old : to_remove(std::move(names), keep > 0 ? keep - 1 : 0)) {
        std::error_code re;
        fs::remove_all(root / fs::path(std::u8string(old.begin(), old.end())), re);
        if (!re) r.removed.push_back(old);
    }
    return r;
}

}  // namespace cdmp::save_backup
