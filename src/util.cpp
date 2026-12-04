#include "util.h"

#include <windows.h>
#include <bcrypt.h>
#include <dpapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <psapi.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>

std::wstring Widen(std::string_view s)
{
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

std::string Narrow(std::wstring_view s)
{
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string r(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), r.data(), n, nullptr, nullptr);
    return r;
}

static fs::path KnownDir(REFKNOWNFOLDERID id)
{
    PWSTR p = nullptr;
    fs::path base;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) base = fs::path(p);
    CoTaskMemFree(p);
    fs::path r = base / L"Opal";
    std::error_code ec;
    if (!fs::exists(r, ec))
    {
        // One-time move from the pre-rename folder (only files this C++ version wrote).
        fs::create_directories(r, ec);
        for (auto* f : { L"library.json", L"settings.json", L"spotify.bin" })
        {
            fs::path old = base / L"GlassPlayer" / f;
            if (fs::exists(old, ec) && (std::wstring(f) != L"settings.json" || ReadFileText(old).value_or("").find("\"autoplay\"") != std::string::npos))
                fs::copy_file(old, r / f, fs::copy_options::skip_existing, ec);
        }
    }
    fs::create_directories(r, ec);
    return r;
}

fs::path RoamingDir() { static fs::path p = KnownDir(FOLDERID_RoamingAppData); return p; }
fs::path LocalDir() { static fs::path p = KnownDir(FOLDERID_LocalAppData); return p; }

fs::path ExeDir()
{
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(nullptr, buf, (DWORD)std::size(buf));
    return fs::path(std::wstring(buf, n)).parent_path();
}

std::optional<std::string> ReadFileText(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return std::nullopt;
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

bool WriteFileAtomic(const fs::path& p, std::string_view data)
{
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    fs::path tmp = p;
    tmp += L".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(data.data(), (std::streamsize)data.size());
        if (!f) return false;
    }
    return MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}

void Log(std::string_view msg)
{
    static std::mutex m;
    std::lock_guard lock(m);
    SYSTEMTIME t;
    GetLocalTime(&t);
    char stamp[32];
    snprintf(stamp, sizeof stamp, "%02d:%02d:%02d ", t.wHour, t.wMinute, t.wSecond);
    std::ofstream f(LocalDir() / L"glass.log", std::ios::app | std::ios::binary);
    f << stamp << msg << "\n";
    OutputDebugStringA((std::string(stamp) + std::string(msg) + "\n").c_str());
}

std::string UrlEncode(std::string_view s)
{
    static const char* hex = "0123456789ABCDEF";
    std::string r;
    r.reserve(s.size() * 3);
    for (unsigned char c : s)
    {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') r += (char)c;
        else { r += '%'; r += hex[c >> 4]; r += hex[c & 15]; }
    }
    return r;
}

std::string UrlDecode(std::string_view s)
{
    std::string r;
    for (size_t i = 0; i < s.size(); i++)
    {
        if (s[i] == '+') r += ' ';
        else if (s[i] == '%' && i + 2 < s.size())
        {
            r += (char)strtol(std::string(s.substr(i + 1, 2)).c_str(), nullptr, 16);
            i += 2;
        }
        else r += s[i];
    }
    return r;
}

std::string Base64Url(const std::vector<uint8_t>& d)
{
    static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string r;
    size_t i = 0;
    for (; i + 2 < d.size(); i += 3)
    {
        uint32_t v = (d[i] << 16) | (d[i + 1] << 8) | d[i + 2];
        r += t[v >> 18]; r += t[(v >> 12) & 63]; r += t[(v >> 6) & 63]; r += t[v & 63];
    }
    if (i + 1 == d.size())
    {
        uint32_t v = d[i] << 16;
        r += t[v >> 18]; r += t[(v >> 12) & 63];
    }
    else if (i + 2 == d.size())
    {
        uint32_t v = (d[i] << 16) | (d[i + 1] << 8);
        r += t[v >> 18]; r += t[(v >> 12) & 63]; r += t[(v >> 6) & 63];
    }
    return r;
}

std::vector<uint8_t> RandomBytes(size_t n)
{
    std::vector<uint8_t> r(n);
    BCryptGenRandom(nullptr, r.data(), (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    return r;
}

std::vector<uint8_t> Sha256(std::string_view data)
{
    std::vector<uint8_t> out(32);
    BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, (PUCHAR)data.data(), (ULONG)data.size(), out.data(), 32);
    return out;
}

std::string Protect(std::string_view plain)
{
    DATA_BLOB in{ (DWORD)plain.size(), (BYTE*)plain.data() }, out{};
    if (!CryptProtectData(&in, L"Opal", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
    std::string r((char*)out.pbData, out.cbData);
    LocalFree(out.pbData);
    return r;
}

std::optional<std::string> Unprotect(std::string_view blob)
{
    DATA_BLOB in{ (DWORD)blob.size(), (BYTE*)blob.data() }, out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return std::nullopt;
    std::string r((char*)out.pbData, out.cbData);
    LocalFree(out.pbData);
    return r;
}

static std::string DrainPipe(HANDLE h)
{
    std::string r;
    char buf[8192];
    DWORD n;
    while (ReadFile(h, buf, sizeof buf, &n, nullptr) && n > 0) r.append(buf, n);
    return r;
}

ProcResult RunProcess(const fs::path& exe, const std::wstring& args, int timeoutMs)
{
    ProcResult res;
    SECURITY_ATTRIBUTES sa{ sizeof sa, nullptr, TRUE };
    HANDLE outR, outW, errR, errW;
    if (!CreatePipe(&outR, &outW, &sa, 0)) return res;
    if (!CreatePipe(&errR, &errW, &sa, 0)) { CloseHandle(outR); CloseHandle(outW); return res; }
    SetHandleInformation(outR, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(errR, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{ sizeof si };
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = outW;
    si.hStdError = errW;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + exe.wstring() + L"\" " + args;
    BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(outW);
    CloseHandle(errW);
    if (!ok)
    {
        CloseHandle(outR); CloseHandle(errR);
        res.err = "Couldn't start " + exe.filename().string();
        return res;
    }
    std::string err;
    std::thread errThread([&] { err = DrainPipe(errR); });
    std::string out;
    std::thread outThread([&] { out = DrainPipe(outR); });
    if (WaitForSingleObject(pi.hProcess, timeoutMs) == WAIT_TIMEOUT)
    {
        TerminateProcess(pi.hProcess, 1);
        res.timedOut = true;
        WaitForSingleObject(pi.hProcess, 2000);
    }
    outThread.join();
    errThread.join();
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    CloseHandle(outR);
    CloseHandle(errR);
    res.exitCode = (int)code;
    res.out = std::move(out);
    res.err = std::move(err);
    return res;
}

void OpenInShell(const std::string& target)
{
    ShellExecuteW(nullptr, L"open", Widen(target).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

std::string EnvVar(const char* name)
{
    wchar_t buf[1024];
    DWORD n = GetEnvironmentVariableW(Widen(name).c_str(), buf, (DWORD)std::size(buf));
    return n > 0 && n < std::size(buf) ? Narrow(std::wstring_view(buf, n)) : std::string();
}

std::string FormatTime(int64_t ms)
{
    if (ms < 0) ms = 0;
    int64_t s = ms / 1000;
    char buf[32];
    if (s >= 3600) snprintf(buf, sizeof buf, "%d:%02d:%02d", (int)(s / 3600), (int)(s / 60 % 60), (int)(s % 60));
    else snprintf(buf, sizeof buf, "%d:%02d", (int)(s / 60), (int)(s % 60));
    return buf;
}

std::string Trim(std::string s)
{
    auto ws = [](unsigned char c) { return std::isspace(c) != 0; };
    s.erase(s.begin(), std::find_if_not(s.begin(), s.end(), ws));
    s.erase(std::find_if_not(s.rbegin(), s.rend(), ws).base(), s.end());
    return s;
}

std::string ReplaceAll(std::string s, std::string_view from, std::string_view to)
{
    if (from.empty()) return s;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos)
    {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

bool IContains(std::string_view hay, std::string_view needle)
{
    auto it = std::search(hay.begin(), hay.end(), needle.begin(), needle.end(),
        [](char a, char b) { return std::tolower((unsigned char)a) == std::tolower((unsigned char)b); });
    return it != hay.end();
}

bool StartsWith(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }

double NowSeconds()
{
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

void LogMemory(const char* stage)
{
    PROCESS_MEMORY_COUNTERS_EX pmc{ sizeof pmc };
    if (GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pmc, sizeof pmc))
    {
        char buf[160];
        snprintf(buf, sizeof buf, "mem [%s] private %.1f MB, working set %.1f MB", stage, pmc.PrivateUsage / 1048576.0, pmc.WorkingSetSize / 1048576.0);
        Log(buf);
    }
}
