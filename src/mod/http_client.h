#pragma once
// HTTPS requests to the CDMP developer's server (live_log::kServer): the live log, crash logs and
// captures on request. WinHTTP, blocking: call it from a background thread.

#include <windows.h>

#include <string>

namespace cdmp::http {

struct Response {
    int status = 0;    // 0 = it never got there
    std::string body;  // at most max_body bytes of the answer
};

// method "GET" | "POST"; path with its query ("/api/capture?ticket=..").
Response request(const wchar_t* method, const std::wstring& path, const wchar_t* content_type, const std::string& body,
                 const std::string& version, DWORD timeout_ms = 5000, size_t max_body = 16 * 1024);

}  // namespace cdmp::http
