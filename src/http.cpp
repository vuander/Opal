#include "http.h"
#include "util.h"

#include <windows.h>
#include <winhttp.h>

#include <mutex>
#include <stdexcept>

const char* kBrowserUserAgent = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0 Safari/537.36";

static HINTERNET Session()
{
    static HINTERNET s = [] {
        HINTERNET h = WinHttpOpen(Widen(kBrowserUserAgent).c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (h)
        {
            DWORD decompress = WINHTTP_DECOMPRESSION_FLAG_ALL;
            WinHttpSetOption(h, WINHTTP_OPTION_DECOMPRESSION, &decompress, sizeof decompress);
            DWORD http2 = WINHTTP_PROTOCOL_FLAG_HTTP2;
            WinHttpSetOption(h, WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL, &http2, sizeof http2);
        }
        return h;
    }();
    return s;
}

static HttpResponse Request(const std::string& method, const std::string& url, const std::string& body,
                            const std::vector<std::string>& headers, int timeoutMs, const std::function<void(size_t, size_t)>* onProgress)
{
    HttpResponse res;
    std::wstring wurl = Widen(url);
    URL_COMPONENTS uc{ sizeof uc };
    wchar_t host[256], path[8192];
    uc.lpszHostName = host; uc.dwHostNameLength = (DWORD)std::size(host);
    uc.lpszUrlPath = path; uc.dwUrlPathLength = (DWORD)std::size(path);
    wchar_t extra[8192];
    uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = (DWORD)std::size(extra);
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) { res.error = "Bad URL"; return res; }

    HINTERNET con = WinHttpConnect(Session(), host, uc.nPort, 0);
    if (!con) { res.error = "Couldn't connect"; return res; }
    std::wstring object = std::wstring(path, uc.dwUrlPathLength) + std::wstring(extra, uc.dwExtraInfoLength);
    DWORD flags = uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET req = WinHttpOpenRequest(con, Widen(method).c_str(), object.c_str(), nullptr, WINHTTP_NO_REFERER,
                                       WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!req) { WinHttpCloseHandle(con); res.error = "Couldn't open request"; return res; }
    WinHttpSetTimeouts(req, timeoutMs, timeoutMs, timeoutMs, timeoutMs);

    std::wstring hdrs;
    for (auto& h : headers) hdrs += Widen(h) + L"\r\n";
    BOOL ok = WinHttpSendRequest(req, hdrs.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : hdrs.c_str(), (DWORD)-1L,
                                 body.empty() ? WINHTTP_NO_REQUEST_DATA : (LPVOID)body.data(), (DWORD)body.size(),
                                 (DWORD)body.size(), 0)
              && WinHttpReceiveResponse(req, nullptr);
    if (ok)
    {
        DWORD status = 0, len = sizeof status;
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                            &status, &len, WINHTTP_NO_HEADER_INDEX);
        res.status = (int)status;
        size_t total = 0;
        if (onProgress)
        {
            wchar_t lenBuf[32];
            DWORD lenSize = sizeof lenBuf;
            if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, lenBuf, &lenSize, WINHTTP_NO_HEADER_INDEX))
                total = (size_t)_wcstoui64(lenBuf, nullptr, 10);
            if (total) res.body.reserve(total);
        }
        for (;;)
        {
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(req, &avail) || avail == 0) break;
            size_t old = res.body.size();
            res.body.resize(old + avail);
            DWORD read = 0;
            if (!WinHttpReadData(req, res.body.data() + old, avail, &read)) { res.body.resize(old); break; }
            res.body.resize(old + read);
            if (onProgress) (*onProgress)(res.body.size(), total);
        }
    }
    else
    {
        DWORD e = GetLastError();
        res.error = e == ERROR_WINHTTP_TIMEOUT ? "The connection timed out" : "Network error (" + std::to_string(e) + ")";
    }
    WinHttpCloseHandle(req);
    WinHttpCloseHandle(con);
    return res;
}

HttpResponse HttpRequest(const std::string& method, const std::string& url, const std::string& body,
                         const std::vector<std::string>& headers, int timeoutMs)
{
    return Request(method, url, body, headers, timeoutMs, nullptr);
}

HttpResponse HttpDownload(const std::string& url, const std::function<void(size_t, size_t)>& onProgress, int timeoutMs)
{
    return Request("GET", url, {}, {}, timeoutMs, &onProgress);
}

std::string HttpGetOrThrow(const std::string& url, const std::vector<std::string>& headers)
{
    auto r = HttpGet(url, headers);
    if (!r.error.empty()) throw std::runtime_error(r.error);
    if (!r.ok()) throw std::runtime_error("HTTP " + std::to_string(r.status));
    return std::move(r.body);
}
