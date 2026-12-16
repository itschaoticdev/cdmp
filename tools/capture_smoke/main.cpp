// Capture on request, mod side, against the real server (cdmp.breakneckhosting.com):
//   1. asks /api/capture/want as player "cdmp-smoke" (add the rule first:
//      py -3.12 -I C:\cdmp_reports\srv\capture_rules.py add cdmp-smoke --count 1 --days 0.1),
//   2. takes the ticket the uploader hands to the sniffer (stubbed here),
//   3. writes a fake earlier session's cdmp_packets_*.bin + .ticket with it,
//   4. runs the uploader's send pass (compress, parts, status), then checks the files are gone.
// Exit 0 = all of that worked; the server then has captures\<..>-cdmp-smoke-<ticket8>\capture.cdz,
// and the fake .bin is kept as <dir>\expected.bin to compare with capture_unpack.py.

#include <windows.h>

#include <cstdio>
#include <mutex>
#include <string>

#include "common/capture_format.h"
#include "mod/capture_upload.h"
#include "mod/log.h"

namespace cdmp::net {
std::mutex g_m;
std::string g_ticket;
void sniffer_record_request(const std::string& ticket) {
    std::lock_guard l(g_m);
    g_ticket = ticket;
}
std::wstring sniffer_current_stem() { return L""; }
}  // namespace cdmp::net

static bool write_file(const std::wstring& p, const std::string& data) {
    FILE* f = _wfopen(p.c_str(), L"wb");
    if (!f) return false;
    const bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
    std::fclose(f);
    return ok;
}

static bool exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) {
        std::printf("usage: cdmp_capture_smoke <empty dir>\n");
        return 2;
    }
    std::wstring dir = argv[1];
    if (dir.back() != L'\\') dir += L'\\';
    CreateDirectoryW(dir.c_str(), nullptr);
    cdmp::log::open(dir + L"cdmp.log");

    // 1-2: ask, with no earlier captures around.
    cdmp::capture_upload::Settings s;
    s.dir = dir;
    s.version = "capture-smoke";
    s.name = "cdmp-smoke";
    s.role = "guest";
    s.build = "6B1B65C1";
    s.upload_delay_ms = 0;
    cdmp::capture_upload::start(s);
    std::string ticket;
    for (int i = 0; i < 100 && ticket.empty(); ++i) {
        Sleep(100);
        std::lock_guard l(cdmp::net::g_m);
        ticket = cdmp::net::g_ticket;
    }
    cdmp::capture_upload::stop();
    if (!cdmp::capture::valid_ticket(ticket)) {
        std::printf("FAIL no ticket from /api/capture/want (is the cdmp-smoke rule there?)\n");
        return 1;
    }
    std::printf("ok   ticket %s\n", ticket.substr(0, 8).c_str());

    // 3: a fake 17 MB capture from "last session" (3 parts), compressible like real packets.
    std::string bin = "CDPK";
    bin += std::string("\x02\x00\x00\x00\xC1\x65\x1B\x6B", 8);
    uint32_t x = 12345;
    while (bin.size() < 17u * 1024 * 1024) {
        x = x * 1103515245u + 12345u;
        const char rec[] = {static_cast<char>(x >> 24), 0, 0, 0, 'S', '>', 'C', static_cast<char>(x >> 16), 1, 2, 3, 4};
        bin.append(rec, sizeof rec);
    }
    const std::wstring stem = dir + L"cdmp_packets_20261201-000000";
    if (!write_file(stem + L".bin", bin) || !write_file(stem + L".log", "text\n") ||
        !write_file(stem + L".ticket", cdmp::capture::ticket_file_text(ticket, true)) ||
        !write_file(dir + L"expected.bin", bin)) {
        std::printf("FAIL cannot write the fake capture\n");
        return 1;
    }

    // 4: a new start: nothing to ask (ask=false), the waiting capture goes.
    s.ask = false;
    cdmp::capture_upload::start(s);
    // stop() waits 1 s; this smoke wants the whole pass: poll for the ticket file to go.
    for (int i = 0; i < 1200 && exists(stem + L".ticket"); ++i) Sleep(100);
    const bool gone = !exists(stem + L".ticket") && !exists(stem + L".bin") && !exists(stem + L".log");
    std::printf("%s asked capture sent and its files deleted\n", gone ? "ok  " : "FAIL");
    cdmp::log::close();
    return gone ? 0 : 1;
}
