#include "updater.h"
#include "http.h"
#include "tasks.h"
#include "util.h"

#include <windows.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <cstdio>
#include <mutex>
#include <sstream>
#include <tuple>

using json = nlohmann::json;

#ifndef OPAL_VERSION
#define OPAL_VERSION "0.0.0"
#endif

namespace
{
const char* kRepo = "vuander/Opal";

std::mutex g_mutex;
Updater::State g_state = Updater::State::Idle;
Updater::Release g_release;
std::string g_assetUrl, g_sha256, g_error;
int64_t g_assetSize = 0;
std::atomic<float> g_progress{ 0 };
double g_lastCheck = 0;
fs::path g_unpacked;  // folder holding the new Opal files once downloaded

void SetState(Updater::State s, const std::string& err = {})
{
    std::lock_guard lock(g_mutex);
    g_state = s;
    g_error = err;
}

std::tuple<int, int, int> Parse(std::string v)
{
    if (!v.empty() && (v[0] == 'v' || v[0] == 'V')) v.erase(0, 1);
    int a = 0, b = 0, c = 0;
    sscanf_s(v.c_str(), "%d.%d.%d", &a, &b, &c);
    return { a, b, c };
}

// Release text for the dialog: Markdown markers removed, kept short.
std::string PlainNotes(std::string md)
{
    md = ReplaceAll(md, "\r", "");
    std::istringstream in(md);
    std::string line, out;
    while (std::getline(in, line))
    {
        if (line.rfind("**Ã tÃ©lÃ©charger", 0) == 0 || line.rfind("**Installation", 0) == 0) continue;  // download hints don't apply here
        while (!line.empty() && line[0] == '#') line.erase(0, 1);
        line = ReplaceAll(ReplaceAll(line, "**", ""), "`", "");
        if (line.rfind("- ", 0) == 0) line = "\xE2\x80\xA2 " + line.substr(2);
        line = Trim(line);
        if (line.empty() && (out.empty() || out.back() == '\n')) continue;
        out += line + "\n";
    }
    return Trim(out);
}

std::string Hex(const std::vector<uint8_t>& bytes)
{
    static const char* d = "0123456789abcdef";
    std::string s;
    for (auto b : bytes) { s += d[b >> 4]; s += d[b & 15]; }
    return s;
}

fs::path AppDir()
{
    wchar_t buf[MAX_PATH];
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return fs::path(buf).parent_path();
}

fs::path UpdateDir() { return LocalDir() / L"update"; }
}

const char* Updater::CurrentVersion() { return OPAL_VERSION; }

Updater::State Updater::GetState() { std::lock_guard lock(g_mutex); return g_state; }
Updater::Release Updater::GetRelease() { std::lock_guard lock(g_mutex); return g_release; }
float Updater::Progress() { return g_progress; }
std::string Updater::Error() { std::lock_guard lock(g_mutex); return g_error; }
double Updater::LastCheck() { std::lock_guard lock(g_mutex); return g_lastCheck; }

bool Updater::CanInstallHere()
{
    fs::path probe = AppDir() / L".opal-write-test";
    HANDLE h = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

void Updater::Check(bool manual)
{
    {
        std::lock_guard lock(g_mutex);
        if (g_state == State::Checking || g_state == State::Downloading || g_state == State::Ready) return;
        g_state = State::Checking;
    }
    Tasks::Run([manual] {
        auto r = HttpGet(std::string("https://api.github.com/repos/") + kRepo + "/releases/latest",
                         { "Accept: application/vnd.github+json", "User-Agent: Opal-updater" }, 15000);
        std::lock_guard lock(g_mutex);
        g_lastCheck = NowSeconds();
        auto j = r.ok() ? json::parse(r.body, nullptr, false) : json();
        if (!j.is_object())
        {
            g_state = manual ? State::Failed : State::Idle;
            g_error = r.error.empty() ? "Couldn't reach GitHub (" + std::to_string(r.status) + ")." : r.error;
            return;
        }
        std::string tag = j.value("tag_name", "");
        if (Parse(tag) <= Parse(OPAL_VERSION)) { g_state = manual ? State::UpToDate : State::Idle; return; }
        g_assetUrl.clear();
        g_sha256.clear();
        for (auto& a : j.value("assets", json::array()))
        {
            std::string name = a.value("name", "");
            if (name.size() > 4 && name.compare(name.size() - 4, 4, ".zip") == 0)
            {
                g_assetUrl = a.value("browser_download_url", "");
                g_assetSize = a.value("size", (int64_t)0);
                std::string digest = a.contains("digest") && a["digest"].is_string() ? a["digest"].get<std::string>() : "";
                if (digest.rfind("sha256:", 0) == 0) g_sha256 = digest.substr(7);
                break;
            }
        }
        if (g_assetUrl.empty()) { g_state = manual ? State::UpToDate : State::Idle; return; }
        g_release.version = tag.substr(tag[0] == 'v' ? 1 : 0);
        g_release.notes = PlainNotes(j.value("body", ""));
        g_release.pageUrl = j.value("html_url", "");
        g_state = State::Available;
        Log("Update available: " + g_release.version);
    });
}

void Updater::Download()
{
    std::string url, sha;
    int64_t size;
    {
        std::lock_guard lock(g_mutex);
        if (g_state != State::Available && g_state != State::Failed) return;
        if (g_assetUrl.empty()) return;
        g_state = State::Downloading;
        g_error.clear();
        url = g_assetUrl;
        sha = g_sha256;
        size = g_assetSize;
    }
    g_progress = 0;
    Tasks::Run([url, sha, size] {
        auto r = HttpDownload(url, [size](size_t got, size_t total) {
            size_t t = total ? total : (size_t)size;
            if (t) g_progress = std::min(1.f, (float)got / (float)t);
        });
        if (!r.ok()) { SetState(State::Failed, r.error.empty() ? "Download failed (" + std::to_string(r.status) + ")." : r.error); return; }
        if (size > 0 && (int64_t)r.body.size() != size) { SetState(State::Failed, "The download was incomplete. Try again."); return; }
        if (!sha.empty() && Hex(Sha256(r.body)) != sha) { SetState(State::Failed, "The download didn't match GitHub's checksum, so it wasn't installed."); return; }

        std::error_code ec;
        fs::path dir = UpdateDir(), zip = dir / L"update.zip", out = dir / L"new";
        fs::remove_all(dir, ec);
        fs::create_directories(out, ec);
        if (!WriteFileAtomic(zip, r.body)) { SetState(State::Failed, "Couldn't save the update."); return; }
        wchar_t sys[MAX_PATH];
        GetSystemDirectoryW(sys, MAX_PATH);
        auto x = RunProcess(fs::path(sys) / L"tar.exe", L"-xf \"" + zip.wstring() + L"\" -C \"" + out.wstring() + L"\"", 120000);
        fs::remove(zip, ec);
        // the zip holds an "Opal" folder
        fs::path files = fs::exists(out / L"Opal" / L"Opal.exe", ec) ? out / L"Opal" : out;
        if (x.exitCode != 0 || !fs::exists(files / L"Opal.exe", ec)) { SetState(State::Failed, "Couldn't unpack the update."); return; }
        {
            std::lock_guard lock(g_mutex);
            g_unpacked = files;
        }
        g_progress = 1;
        SetState(State::Ready);
        Log("Update downloaded and verified");
    });
}

bool Updater::Install(HWND window)
{
    fs::path files;
    {
        std::lock_guard lock(g_mutex);
        if (g_state != State::Ready) return false;
        files = g_unpacked;
    }
    if (!CanInstallHere()) return false;
    // Waits for this process to exit, copies the new files over the app folder (retrying while files are
    // still locked), starts Opal again and cleans up.
    fs::path script = UpdateDir() / L"install.ps1";
    std::string ps =
        "param([int]$OpalPid, [string]$Src, [string]$Dst)\r\n"
        "$log = Join-Path (Split-Path (Split-Path $Src -Parent) -Parent) 'install.log'\r\n"
        "function Note($m) { Add-Content -LiteralPath $log -Value ((Get-Date -Format 'HH:mm:ss') + ' ' + $m) }\r\n"
        "Note \"waiting for Opal ($OpalPid) to close\"\r\n"
        "try { Wait-Process -Id $OpalPid -Timeout 30 -ErrorAction SilentlyContinue } catch {}\r\n"
        "Start-Sleep -Milliseconds 400\r\n"
        "$done = $false\r\n"
        "for ($i = 0; $i -lt 30 -and -not $done; $i++) {\r\n"
        "  try { Copy-Item -Path (Join-Path $Src '*') -Destination $Dst -Recurse -Force -ErrorAction Stop; $done = $true }\r\n"
        "  catch { Note ('copy failed: ' + $_.Exception.Message); Start-Sleep -Milliseconds 500 }\r\n"
        "}\r\n"
        "Note \"copied: $done\"\r\n"
        "Start-Process -FilePath (Join-Path $Dst 'Opal.exe') -WorkingDirectory $Dst\r\n"
        "Note 'restarted Opal'\r\n"
        "Start-Sleep -Seconds 2\r\n"
        "Remove-Item -LiteralPath (Split-Path $Src -Parent) -Recurse -Force -ErrorAction SilentlyContinue\r\n";
    if (!WriteFileAtomic(script, ps)) return false;

    wchar_t sys[MAX_PATH];
    GetSystemDirectoryW(sys, MAX_PATH);
    std::wstring exe = fs::path(sys) / L"WindowsPowerShell" / L"v1.0" / L"powershell.exe";
    std::wstring cmd = L"\"" + exe + L"\" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File \"" + script.wstring() +
                       L"\" -OpalPid " + std::to_wstring(GetCurrentProcessId()) + L" -Src \"" + files.wstring() + L"\" -Dst \"" + AppDir().wstring() + L"\"";
    STARTUPINFOW si{ sizeof si };
    PROCESS_INFORMATION pi{};
    // Hidden console (PowerShell needs one), and outside any job Opal runs in, so closing Opal can't take
    // the script down with it. Some jobs forbid breaking away: then start it normally.
    DWORD flags = CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP;
    BOOL started = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, flags | CREATE_BREAKAWAY_FROM_JOB, nullptr, nullptr, &si, &pi);
    if (!started) started = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, flags, nullptr, nullptr, &si, &pi);
    if (!started)
    {
        Log("Couldn't start the update script");
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    Log("Installing update " + GetRelease().version);
    PostMessageW(window, WM_CLOSE, 0, 0);
    return true;
}
