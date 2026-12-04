#pragma once
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;

std::wstring Widen(std::string_view s);
std::string Narrow(std::wstring_view s);

fs::path RoamingDir();   // %AppData%\Opal            (settings, library, tokens)
fs::path LocalDir();     // %LocalAppData%\Opal       (tools, caches, logs)
fs::path ExeDir();

std::optional<std::string> ReadFileText(const fs::path& p);
bool WriteFileAtomic(const fs::path& p, std::string_view data);
void Log(std::string_view msg);

std::string UrlEncode(std::string_view s);
std::string UrlDecode(std::string_view s);
std::string Base64Url(const std::vector<uint8_t>& data);
std::vector<uint8_t> RandomBytes(size_t n);
std::vector<uint8_t> Sha256(std::string_view data);

// DPAPI, current user scope
std::string Protect(std::string_view plain);
std::optional<std::string> Unprotect(std::string_view blob);

struct ProcResult { int exitCode = -1; std::string out, err; bool timedOut = false; };
ProcResult RunProcess(const fs::path& exe, const std::wstring& args, int timeoutMs);

void OpenInShell(const std::string& urlOrPath);
std::string EnvVar(const char* name);

std::string FormatTime(int64_t ms);
std::string Trim(std::string s);
std::string ReplaceAll(std::string s, std::string_view from, std::string_view to);
bool IContains(std::string_view hay, std::string_view needle);
bool StartsWith(std::string_view s, std::string_view prefix);
double NowSeconds();  // monotonic
void LogMemory(const char* stage);  // private bytes, for keeping RAM use in check
