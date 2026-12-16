#include "mod/http_client.h"

#include <winhttp.h>

#include "mod/live_log.h"

namespace cdmp::http {

Response request(const wchar_t* method, const std::wstring& path, const wchar_t* content_type, const std::string& body,
                 const std::string& version, DWORD timeout_ms, size_t max_body) {
    Response out;
    const std::wstring ua = L"cdmp/" + std::wstring(version.begin(), version.end());
    HINTERNET s = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) return out;
    const int t = static_cast<int>(timeout_ms);
    WinHttpSetTimeouts(s, t, t, t, t);
    const std::string host = live_log::kServer;
    const std::wstring whost(host.begin(), host.end());
    HINTERNET c = WinHttpConnect(s, whost.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET r = c ? WinHttpOpenRequest(c, method, path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                         WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                    : nullptr;
    if (r) {
        std::wstring headers;
        if (content_type) headers = std::wstring(L"Content-Type: ") + content_type + L"\r\n";
        const DWORD n = static_cast<DWORD>(body.size());
        if (WinHttpSendRequest(r, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
                               headers.empty() ? 0 : static_cast<DWORD>(-1L),
                               n ? const_cast<char*>(body.data()) : WINHTTP_NO_REQUEST_DATA, n, n, 0) &&
            WinHttpReceiveResponse(r, nullptr)) {
            DWORD code = 0, len = sizeof code;
            if (WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                    WINHTTP_HEADER_NAME_BY_INDEX, &code, &len, WINHTTP_NO_HEADER_INDEX)) {
                out.status = static_cast<int>(code);
            }
            for (;;) {
                DWORD avail = 0;
                if (!WinHttpQueryDataAvailable(r, &avail) || avail == 0) break;
                const size_t room = max_body > out.body.size() ? max_body - out.body.size() : 0;
                std::string chunk(avail, '\0');
                DWORD got = 0;
                if (!WinHttpReadData(r, chunk.data(), avail, &got) || got == 0) break;
                out.body.append(chunk.data(), got < room ? got : room);
            }
        }
        WinHttpCloseHandle(r);
    }
    if (c) WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);
    return out;
}

}  // namespace cdmp::http
