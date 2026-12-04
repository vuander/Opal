#pragma once
#include <functional>
#include <string>
#include <vector>

struct HttpResponse
{
    int status = 0;
    std::string body;
    std::string error;  // transport error (DNS, TLS, timeout...)
    bool ok() const { return status >= 200 && status < 300; }
};

// Blocking. Call from Tasks::Run / Tasks::RunImage, never from the UI thread.
// headers: "Name: value" strings.
HttpResponse HttpRequest(const std::string& method, const std::string& url, const std::string& body = {},
                         const std::vector<std::string>& headers = {}, int timeoutMs = 15000);

inline HttpResponse HttpGet(const std::string& url, const std::vector<std::string>& headers = {}, int timeoutMs = 15000)
{
    return HttpRequest("GET", url, {}, headers, timeoutMs);
}

// GET for big files, reporting progress (bytes received, total from Content-Length or 0). Follows redirects.
HttpResponse HttpDownload(const std::string& url, const std::function<void(size_t, size_t)>& onProgress, int timeoutMs = 60000);

// GET that throws std::runtime_error when the request fails or the status isn't 2xx.
std::string HttpGetOrThrow(const std::string& url, const std::vector<std::string>& headers = {});

extern const char* kBrowserUserAgent;
