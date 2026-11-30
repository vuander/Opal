#include "providers.h"
#include "http.h"
#include "tasks.h"
#include "util.h"

#include <nlohmann/json.hpp>

#include <windows.h>
#include <propkey.h>
#include <propvarutil.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <chrono>
#include <ctime>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>

using json = nlohmann::json;

// ------------------------------------------------------------------ Track json
void to_json(json& j, const Track& t)
{
    j = json{ {"id", t.id}, {"title", t.title}, {"artist", t.artist}, {"art", t.art}, {"preview", t.preview},
              {"source", t.source}, {"openUri", t.openUri}, {"durationMs", t.durationMs} };
}

void from_json(const json& j, Track& t)
{
    t.id = j.value("id", "");
    t.title = j.value("title", "");
    t.artist = j.value("artist", "");
    t.art = j.value("art", "");
    t.preview = j.value("preview", "");
    t.source = j.value("source", "");
    t.openUri = j.value("openUri", "");
    t.durationMs = j.value("durationMs", 0);
}

static std::string Str(const json& j, const char* k)
{
    auto it = j.find(k);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

static int DurationMsFromSeconds(const json& j, const char* k)
{
    auto it = j.find(k);
    return it != j.end() && it->is_number() ? (int)(it->get<double>() * 1000) : 0;
}

// ------------------------------------------------------------------ stream cache
namespace
{
struct CachedUrl { std::string url; double expires; };
std::mutex g_cacheMutex;
std::map<std::string, CachedUrl> g_cache;
std::set<std::string> g_inflight;

double TtlFor(const Track& t)
{
    if (t.source == "Local") return 1e12;
    if (t.source == "SoundCloud") return 4 * 60;  // signed CDN links expire quickly
    return 4 * 3600;                              // YouTube links last ~6h
}
}

bool StreamCache::Get(const Track& t, std::string& url)
{
    std::lock_guard lock(g_cacheMutex);
    auto it = g_cache.find(t.Key());
    if (it == g_cache.end() || it->second.expires < NowSeconds()) return false;
    url = it->second.url;
    return true;
}

void StreamCache::Put(const Track& t, const std::string& url)
{
    std::lock_guard lock(g_cacheMutex);
    g_cache[t.Key()] = { url, NowSeconds() + TtlFor(t) };
}

void StreamCache::Drop(const Track& t)
{
    std::lock_guard lock(g_cacheMutex);
    g_cache.erase(t.Key());
}

std::string StreamCache::ResolveCached(Provider* p, const Track& t)
{
    std::string url;
    if (Get(t, url)) return url;
    url = p->Resolve(t);
    Put(t, url);
    return url;
}

void StreamCache::Prefetch(Provider* p, const Track& t)
{
    if (!p || t.source == "Spotify" || t.source == "Local") return;
    std::string dummy;
    if (Get(t, dummy)) return;
    {
        std::lock_guard lock(g_cacheMutex);
        if (!g_inflight.insert(t.Key()).second) return;
    }
    Tasks::RunPrefetch([p, t] {
        try { ResolveCached(p, t); }
        catch (const std::exception& e) { Log("Prefetch failed for " + t.title + ": " + e.what()); }
        std::lock_guard lock(g_cacheMutex);
        g_inflight.erase(t.Key());
    });
}

// ------------------------------------------------------------------ yt-dlp
namespace
{
std::mutex g_dlpMutex;
bool g_dlpReady = false;
// yt-dlp's "folder" build starts in ~1 s; the single .exe unpacks itself on every run (~2 s more).
fs::path DlpDir() { return LocalDir() / L"tools" / L"yt-dlp"; }
fs::path DlpLegacyExe() { return LocalDir() / L"tools" / L"yt-dlp.exe"; }
fs::path DlpExe()
{
    std::error_code ec;
    fs::path dir = DlpDir() / L"yt-dlp.exe";
    return fs::exists(dir, ec) ? dir : DlpLegacyExe();
}

// Download yt-dlp_win.zip and unpack it as tools\yt-dlp (replacing an older copy). False on failure.
bool InstallDlpFolder()
{
    fs::path tools = LocalDir() / L"tools";
    std::error_code ec;
    fs::create_directories(tools, ec);
    auto r = HttpGet("https://github.com/yt-dlp/yt-dlp/releases/latest/download/yt-dlp_win.zip", {}, 180000);
    if (!r.ok() || r.body.size() < 1000000) { Log("yt-dlp folder build: download failed"); return false; }
    fs::path zip = tools / L"yt-dlp_win.zip", fresh = tools / L"yt-dlp-new", old = tools / L"yt-dlp-old";
    if (!WriteFileAtomic(zip, r.body)) return false;
    fs::remove_all(fresh, ec);
    fs::create_directories(fresh, ec);
    wchar_t sys[MAX_PATH];
    GetSystemDirectoryW(sys, MAX_PATH);
    auto x = RunProcess(fs::path(sys) / L"tar.exe", L"-xf \"" + zip.wstring() + L"\" -C \"" + fresh.wstring() + L"\"", 120000);
    fs::remove(zip, ec);
    if (x.exitCode != 0 || !fs::exists(fresh / L"yt-dlp.exe", ec)) { Log("yt-dlp folder build: unpack failed"); fs::remove_all(fresh, ec); return false; }
    fs::remove_all(old, ec);
    if (fs::exists(DlpDir(), ec)) fs::rename(DlpDir(), old, ec);  // fails while yt-dlp runs: try again next time
    if (ec) { fs::remove_all(fresh, ec); return false; }
    fs::rename(fresh, DlpDir(), ec);
    if (ec) return false;
    // The unpacked files keep the release date: stamp the install time, which the 5-day refresh goes by.
    fs::last_write_time(DlpDir() / L"yt-dlp.exe", fs::file_time_type::clock::now(), ec);
    fs::remove_all(old, ec);
    Log("yt-dlp folder build installed");
    return true;
}

std::wstring Quote(const std::string& s)
{
    return L"\"" + Widen(ReplaceAll(s, "\"", "")) + L"\"";
}
}

void Dlp::Ensure()
{
    std::lock_guard lock(g_dlpMutex);
    if (g_dlpReady) return;
    fs::path exe = DlpExe();
    std::error_code ec;
    if (!fs::exists(exe, ec) && InstallDlpFolder()) exe = DlpExe();
    if (!fs::exists(exe, ec))
    {
        fs::create_directories(exe.parent_path(), ec);
        auto r = HttpGet("https://github.com/yt-dlp/yt-dlp/releases/latest/download/yt-dlp.exe", {}, 120000);
        if (!r.ok() || r.body.size() < 1000000) throw std::runtime_error("Couldn't download yt-dlp (needed for YouTube).");
        if (!WriteFileAtomic(exe, r.body)) throw std::runtime_error("Couldn't save yt-dlp.");
    }
    g_dlpReady = true;
}

void Dlp::BackgroundUpdate()
{
    Tasks::Run([] {
        try
        {
            std::error_code ec;
            fs::path exe = DlpExe();
            if (!fs::exists(exe, ec)) { Ensure(); return; }  // first launch: fetch it now so the first song is fast
            // Older installs have the slow single .exe: switch to the folder build (the .exe keeps working meanwhile).
            if (!fs::exists(DlpDir() / L"yt-dlp.exe", ec)) { InstallDlpFolder(); return; }
            fs::path stamp = DlpDir() / L"yt-dlp.exe";
            auto age = fs::file_time_type::clock::now() - fs::last_write_time(stamp, ec);
            if (ec || age < std::chrono::hours(24 * 5)) return;
            // The folder build can't update itself: fetch the latest one (YouTube changes often).
            if (!InstallDlpFolder()) fs::last_write_time(stamp, fs::file_time_type::clock::now(), ec);
        }
        catch (...) {}
    });
}

std::string Dlp::Run(const std::string& args, bool allowPartial, int timeoutMs)
{
    Ensure();
    auto r = RunProcess(DlpExe(), Widen(args), timeoutMs);
    if (r.timedOut) throw std::runtime_error("yt-dlp took too long.");
    if (r.exitCode != 0 && !(allowPartial && !r.out.empty()))
    {
        std::string line;
        size_t pos = r.err.rfind("ERROR");
        if (pos != std::string::npos) line = Trim(r.err.substr(pos, r.err.find('\n', pos) - pos));
        if (line.size() > 160) line.resize(160);
        throw std::runtime_error(line.empty() ? "Couldn't load this track. Try another one." : line);
    }
    return r.out;
}

std::string Dlp::StreamUrl(const std::string& pageUrl)
{
    auto out = Run("-f \"bestaudio[ext=m4a]/bestaudio/best\" -g --no-playlist --no-warnings --no-progress " + Narrow(Quote(pageUrl)), false, 45000);
    auto line = Trim(out.substr(0, out.find('\n')));
    if (!StartsWith(line, "http")) throw std::runtime_error("Couldn't find an audio stream for this track.");
    return line;
}

static std::vector<json> JsonLines(const std::string& out)
{
    std::vector<json> r;
    size_t start = 0;
    while (start < out.size())
    {
        size_t end = out.find('\n', start);
        if (end == std::string::npos) end = out.size();
        auto line = out.substr(start, end - start);
        start = end + 1;
        if (line.size() < 2) continue;
        auto j = json::parse(line, nullptr, false);
        if (!j.is_discarded()) r.push_back(std::move(j));
    }
    return r;
}

// ------------------------------------------------------------------ SoundCloud
static const std::vector<std::string> kScHeaders = { std::string("User-Agent: ") + kBrowserUserAgent };

static std::string FindClientId(const std::string& js)
{
    size_t pos = 0;
    while ((pos = js.find("client_id", pos)) != std::string::npos)
    {
        size_t i = pos + 9;
        pos = i;
        while (i < js.size() && js[i] == ' ') i++;
        if (i >= js.size() || (js[i] != ':' && js[i] != '=')) continue;
        i++;
        while (i < js.size() && js[i] == ' ') i++;
        if (i >= js.size() || js[i] != '"') continue;
        i++;
        size_t j = i;
        while (j < js.size() && isalnum((unsigned char)js[j])) j++;
        if (j - i == 32 && j < js.size() && js[j] == '"') return js.substr(i, 32);
    }
    return {};
}

std::string SoundCloud::ClientId(bool refresh)
{
    static std::mutex m;
    std::lock_guard lock(m);
    if (!clientId.empty() && !refresh) return clientId;
    auto html = HttpGetOrThrow("https://soundcloud.com", kScHeaders);
    std::vector<std::string> scripts;
    size_t pos = 0;
    while ((pos = html.find("src=\"https://", pos)) != std::string::npos)
    {
        size_t s = pos + 5, e = html.find('"', s);
        pos = s;
        if (e == std::string::npos) break;
        auto url = html.substr(s, e - s);
        if (url.size() > 3 && url.compare(url.size() - 3, 3, ".js") == 0) scripts.push_back(url);
    }
    std::reverse(scripts.begin(), scripts.end());  // the client id lives in one of the last bundles
    for (auto& url : scripts)
    {
        auto r = HttpGet(url, kScHeaders);
        if (!r.ok()) continue;
        auto id = FindClientId(r.body);
        if (!id.empty()) return clientId = id;
    }
    throw std::runtime_error("Couldn't reach SoundCloud.");
}

std::vector<Track> SoundCloud::Search(const std::string& q)
{
    std::vector<Track> list;
    try { list = ApiSearch(q); }
    catch (const std::exception& e) { Log(std::string("SoundCloud API search failed: ") + e.what()); }
    if (list.empty()) list = DlpSearch(q);  // in case SoundCloud changes its web API
    return list;
}

std::vector<Track> SoundCloud::ApiSearch(const std::string& q)
{
    for (int attempt = 0;; attempt++)
    {
        auto cid = ClientId(attempt > 0);
        auto r = HttpGet("https://api-v2.soundcloud.com/search/tracks?q=" + UrlEncode(q) + "&client_id=" + cid + "&limit=40", kScHeaders);
        if (!r.ok())
        {
            if (attempt == 0) continue;
            throw std::runtime_error("SoundCloud search failed (" + std::to_string(r.status) + ")");
        }
        auto doc = json::parse(r.body);
        std::vector<Track> list;
        for (auto& t : doc["collection"])
        {
            try
            {
                auto policy = Str(t, "policy");
                if (policy == "SNIP" || policy == "BLOCK") continue;  // 30 s previews / blocked
                std::string progressive, hlsMp3, hlsAny;
                if (t.contains("media") && t["media"].contains("transcodings"))
                    for (auto& x : t["media"]["transcodings"])
                    {
                        auto proto = Str(x["format"], "protocol");
                        auto mime = Str(x["format"], "mime_type");
                        if (proto == "progressive" && progressive.empty()) progressive = Str(x, "url");
                        else if (proto == "hls" && mime.find("mpeg") != std::string::npos && hlsMp3.empty()) hlsMp3 = Str(x, "url");
                        else if (proto == "hls" && hlsAny.empty()) hlsAny = Str(x, "url");
                    }
                std::string stream = !progressive.empty() ? progressive : !hlsMp3.empty() ? hlsMp3 : hlsAny;
                Track tr;
                tr.id = t["id"].dump();
                tr.title = Str(t, "title");
                tr.artist = t.contains("user") ? Str(t["user"], "username") : "";
                tr.art = Str(t, "artwork_url");
                if (tr.art.empty() && t.contains("user")) tr.art = Str(t["user"], "avatar_url");
                tr.art = ReplaceAll(tr.art, "-large", "-t500x500");
                tr.preview = stream.empty() ? "" : stream + "|" + Str(t, "track_authorization");
                tr.source = Name();
                tr.openUri = Str(t, "permalink_url");
                tr.durationMs = t.value("duration", 0);
                list.push_back(std::move(tr));
            }
            catch (...) {}
        }
        return list;
    }
}

std::vector<Track> SoundCloud::DlpSearch(const std::string& q)
{
    std::vector<Track> list;
    for (auto& e : JsonLines(Dlp::Run("-j --no-warnings " + Narrow(Quote("scsearch15:" + q)))))
    {
        Track t;
        t.id = e["id"].is_string() ? e["id"].get<std::string>() : e["id"].dump();
        t.title = Str(e, "title");
        t.artist = Str(e, "uploader");
        t.art = Str(e, "thumbnail");
        t.source = Name();
        t.openUri = Str(e, "webpage_url");
        t.durationMs = DurationMsFromSeconds(e, "duration");
        list.push_back(std::move(t));
    }
    return list;
}

std::string SoundCloud::Resolve(const Track& t)
{
    auto bar = t.preview.find('|');
    if (bar != std::string::npos)
    {
        for (int attempt = 0; attempt < 2; attempt++)
        {
            try
            {
                auto cid = ClientId(attempt > 0);
                auto r = HttpGet(t.preview.substr(0, bar) + "?client_id=" + cid + "&track_authorization=" + t.preview.substr(bar + 1), kScHeaders);
                if (r.ok())
                {
                    auto url = Str(json::parse(r.body), "url");
                    if (!url.empty()) return url;  // streamed directly by VLC (progressive mp3 or HLS)
                }
            }
            catch (const std::exception& e) { Log(std::string("SoundCloud resolve: ") + e.what()); }
        }
    }
    if (!t.openUri.empty()) return Dlp::StreamUrl(t.openUri);
    throw std::runtime_error("This track can't be streamed.");
}

// ------------------------------------------------------------------ YouTube Music
static bool IsDuration(const std::string& s)
{
    auto t = Trim(s);
    if (t.empty() || !isdigit((unsigned char)t[0])) return false;
    int colons = 0;
    for (char c : t)
    {
        if (c == ':') colons++;
        else if (!isdigit((unsigned char)c)) return false;
    }
    return colons >= 1 && colons <= 2;
}

static int ParseDuration(const std::string& s)
{
    int total = 0, cur = 0;
    for (char c : Trim(s))
    {
        if (c == ':') { total = total * 60 + cur; cur = 0; }
        else cur = cur * 10 + (c - '0');
    }
    return (total * 60 + cur) * 1000;
}

static bool ParseMusicItem(const json& r, Track& out)
{
    try
    {
        if (!r.contains("playlistItemData")) return false;
        out.id = Str(r["playlistItemData"], "videoId");
        if (out.id.empty()) return false;
        auto& cols = r["flexColumns"];
        out.title = Str(cols[0]["musicResponsiveListItemFlexColumnRenderer"]["text"]["runs"][0], "text");
        std::vector<std::string> texts;
        for (auto& run : cols[1]["musicResponsiveListItemFlexColumnRenderer"]["text"]["runs"])
        {
            auto s = Str(run, "text");
            if (Trim(s) == "\xE2\x80\xA2" || s == "Song" || s == "Video") continue;  // "•"
            texts.push_back(s);
        }
        if (r.contains("thumbnail"))
        {
            auto& arr = r["thumbnail"]["musicThumbnailRenderer"]["thumbnail"]["thumbnails"];
            if (!arr.empty())
            {
                out.art = Str(arr.back(), "url");
                auto w = out.art.find("=w");
                if (w != std::string::npos) out.art = out.art.substr(0, w) + "=w512-h512-l90-rj";
            }
        }
        for (auto it = texts.rbegin(); it != texts.rend(); ++it)
            if (IsDuration(*it)) { out.durationMs = ParseDuration(*it); break; }
        for (auto& s : texts)
            if (!IsDuration(s)) { out.artist = s; break; }
        out.source = "YouTube Music";
        return true;
    }
    catch (...) { return false; }
}

static void WalkMusic(const json& e, std::vector<Track>& list)
{
    if (e.is_object())
    {
        auto it = e.find("musicResponsiveListItemRenderer");
        if (it != e.end())
        {
            Track t;
            if (ParseMusicItem(*it, t)) list.push_back(std::move(t));
            return;
        }
        for (auto& [k, v] : e.items()) WalkMusic(v, list);
    }
    else if (e.is_array())
        for (auto& x : e) WalkMusic(x, list);
}

std::vector<Track> YouTubeMusic::Search(const std::string& q)
{
    std::vector<Track> list;
    try
    {
        std::time_t now = std::time(nullptr) - 86400;
        std::tm tm{};
        gmtime_s(&tm, &now);
        char ver[32];
        strftime(ver, sizeof ver, "1.%Y%m%d.01.00", &tm);
        json body = {
            {"context", {{"client", {{"clientName", "WEB_REMIX"}, {"clientVersion", ver}, {"hl", "en"}, {"gl", "US"}}}}},
            {"query", q},
            {"params", "EgWKAQIIAWoMEA4QChADEAQQCRAF"},  // songs only
        };
        auto r = HttpRequest("POST", "https://music.youtube.com/youtubei/v1/search?prettyPrint=false", body.dump(),
                             { "Content-Type: application/json",
                               "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64; rv:128.0) Gecko/20100101 Firefox/128.0",
                               "Origin: https://music.youtube.com", "Referer: https://music.youtube.com/" });
        if (r.ok()) WalkMusic(json::parse(r.body), list);
    }
    catch (const std::exception& e) { Log(std::string("YouTube Music search failed: ") + e.what()); }
    if (!list.empty()) return list;

    for (auto& e : JsonLines(Dlp::Run("--flat-playlist -j --no-warnings " + Narrow(Quote("ytsearch15:" + q)))))
    {
        Track t;
        t.id = Str(e, "id");
        t.title = Str(e, "title");
        t.artist = ReplaceAll(!Str(e, "channel").empty() ? Str(e, "channel") : Str(e, "uploader"), " - Topic", "");
        if (e.contains("thumbnails") && e["thumbnails"].is_array() && !e["thumbnails"].empty()) t.art = Str(e["thumbnails"].back(), "url");
        t.source = "YouTube Music";
        t.durationMs = DurationMsFromSeconds(e, "duration");
        if (!t.id.empty()) list.push_back(std::move(t));
    }
    return list;
}

std::string YouTubeMusic::Resolve(const Track& t)
{
    return Dlp::StreamUrl("https://music.youtube.com/watch?v=" + t.id);
}

// ------------------------------------------------------------------ local files
bool LocalFiles::IsAudioFile(const std::wstring& path)
{
    static const wchar_t* exts[] = { L".mp3", L".m4a", L".aac", L".wav", L".flac", L".ogg", L".opus", L".wma", L".aiff", L".alac", L".webm" };
    auto ext = fs::path(path).extension().wstring();
    for (auto& c : ext) c = towlower(c);
    for (auto* e : exts) if (ext == e) return true;
    return false;
}

static std::string PropString(IPropertyStore* store, REFPROPERTYKEY key)
{
    PROPVARIANT v;
    PropVariantInit(&v);
    std::string r;
    if (SUCCEEDED(store->GetValue(key, &v)) && v.vt != VT_EMPTY)
    {
        PWSTR s = nullptr;
        if (SUCCEEDED(PropVariantToStringAlloc(v, &s)) && s) { r = Narrow(s); CoTaskMemFree(s); }
    }
    PropVariantClear(&v);
    return r;
}

Track LocalFiles::FromPath(const std::wstring& path)
{
    Track t;
    t.id = Narrow(path);
    t.source = "Local";
    t.openUri = Narrow(path);
    t.art = "file:" + Narrow(path);  // the texture loader asks Windows for the embedded cover

    IPropertyStore* store = nullptr;
    if (SUCCEEDED(SHGetPropertyStoreFromParsingName(path.c_str(), nullptr, GPS_DEFAULT, IID_PPV_ARGS(&store))))
    {
        t.title = PropString(store, PKEY_Title);
        t.artist = PropString(store, PKEY_Music_Artist);
        if (t.artist.empty()) t.artist = PropString(store, PKEY_Music_AlbumArtist);
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(store->GetValue(PKEY_Media_Duration, &v)) && v.vt == VT_UI8) t.durationMs = (int)(v.uhVal.QuadPart / 10000);
        PropVariantClear(&v);
        store->Release();
    }
    if (t.title.empty())
    {
        auto name = Narrow(fs::path(path).stem().wstring());
        auto dash = name.find(" - ");
        if (dash != std::string::npos && t.artist.empty()) { t.artist = Trim(name.substr(0, dash)); t.title = Trim(name.substr(dash + 3)); }
        else t.title = name;
    }
    if (t.artist.empty()) t.artist = "This PC";
    return t;
}

std::vector<Track> LocalFiles::FromFolder(const std::wstring& folder)
{
    std::vector<std::wstring> files;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(folder, fs::directory_options::skip_permission_denied, ec);
         it != fs::recursive_directory_iterator(); it.increment(ec))
    {
        if (ec) break;
        if (it->is_regular_file(ec) && IsAudioFile(it->path().wstring())) files.push_back(it->path().wstring());
        if (files.size() >= 5000) break;
    }
    std::sort(files.begin(), files.end());
    std::vector<Track> r;
    r.reserve(files.size());
    for (auto& f : files) r.push_back(FromPath(f));
    return r;
}

// ------------------------------------------------------------------ links
std::vector<Track> ImportLink(const std::string& url, std::string* title)
{
    bool sc = IContains(url, "soundcloud.com");
    auto out = Dlp::Run(std::string("-j ") + (sc ? "" : "--flat-playlist ") + "--no-warnings --playlist-end 200 " + Narrow(Quote(url)), true, 180000);
    std::vector<Track> list;
    for (auto& e : JsonLines(out))
    {
        Track t;
        t.id = e["id"].is_string() ? e["id"].get<std::string>() : e["id"].dump();
        t.title = Str(e, "title");
        t.artist = ReplaceAll(!Str(e, "uploader").empty() ? Str(e, "uploader") : Str(e, "channel"), " - Topic", "");
        t.art = Str(e, "thumbnail");
        if (t.art.empty() && e.contains("thumbnails") && e["thumbnails"].is_array() && !e["thumbnails"].empty())
            t.art = Str(e["thumbnails"].back(), "url");
        t.durationMs = DurationMsFromSeconds(e, "duration");
        t.source = sc ? "SoundCloud" : "YouTube Music";
        if (sc) t.openUri = Str(e, "webpage_url");
        if (title && title->empty())
        {
            *title = Str(e, "playlist_title");
            if (title->empty()) *title = Str(e, "playlist");
        }
        list.push_back(std::move(t));
    }
    return list;
}
