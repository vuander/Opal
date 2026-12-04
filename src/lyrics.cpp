#include "lyrics.h"
#include "http.h"
#include "util.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <mutex>

using json = nlohmann::json;

namespace
{
std::mutex g_mutex;
std::map<std::string, Lyrics::Result> g_cache;

const std::vector<std::string> kHeaders = { "User-Agent: Opal (https://github.com/vuander/Opal)" };

std::string Lower(std::string s)
{
    for (auto& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

// Remove "( ... )" / "[ ... ]" groups; with onlyNoise, only those that are video/upload noise.
std::string StripGroups(const std::string& s, bool onlyNoise)
{
    static const char* noise[] = { "official", "video", "audio", "lyric", "visualizer", "visualiser", "clip", "hd", "4k",
                                   "mv", "m/v", "live", "remaster", "explicit", "clean", "color coded", "prod", "feat", "ft." };
    std::string out;
    for (size_t i = 0; i < s.size();)
    {
        char open = s[i];
        if (open == '(' || open == '[')
        {
            char close = open == '(' ? ')' : ']';
            size_t end = s.find(close, i);
            if (end != std::string::npos)
            {
                std::string inner = Lower(s.substr(i + 1, end - i - 1));
                bool drop = !onlyNoise || open == '[';
                for (auto n : noise) if (inner.find(n) != std::string::npos) drop = true;
                if (drop) { i = end + 1; continue; }
            }
        }
        out += s[i++];
    }
    return Trim(ReplaceAll(out, "  ", " "));
}

std::string CleanArtist(std::string a)
{
    for (const char* suffix : { " - Topic", "VEVO", "Vevo" })
    {
        size_t n = strlen(suffix);
        if (a.size() > n && a.compare(a.size() - n, n, suffix) == 0) a.resize(a.size() - n);
    }
    // first artist only ("A, B" / "A & B" / "A feat. B")
    for (const char* sep : { ", ", " & ", " feat. ", " ft. ", " x " })
    {
        size_t p = a.find(sep);
        if (p != std::string::npos && p > 0) a.resize(p);
    }
    return Trim(a);
}

std::string CleanTitle(std::string title, const std::string& artist)
{
    title = StripGroups(title, true);
    // YouTube uploads: "Artist - Song"
    size_t dash = title.find(" - ");
    if (dash != std::string::npos)
    {
        std::string left = Lower(title.substr(0, dash));
        if (!artist.empty() && (left.find(Lower(artist)) != std::string::npos || Lower(artist).find(left) != std::string::npos))
            title = title.substr(dash + 3);
    }
    for (const char* sep : { " feat. ", " ft. ", " Feat. ", " Ft. " })
    {
        size_t p = title.find(sep);
        if (p != std::string::npos) title.resize(p);
    }
    return Trim(title);
}

int64_t ParseStamp(const std::string& s)  // "mm:ss.xx"
{
    int m = 0;
    double sec = 0;
    if (sscanf_s(s.c_str(), "%d:%lf", &m, &sec) != 2) return -1;
    return (int64_t)std::llround((m * 60 + sec) * 1000.0);
}

Lyrics::Result FromRecord(const json& r)
{
    Lyrics::Result out;
    if (!r.is_object()) return out;
    if (r.contains("duration") && r["duration"].is_number()) out.durationMs = (int)(r["duration"].get<double>() * 1000);
    if (r.value("instrumental", false)) { out.found = true; out.instrumental = true; return out; }
    auto synced = r.contains("syncedLyrics") && r["syncedLyrics"].is_string() ? r["syncedLyrics"].get<std::string>() : "";
    auto plain = r.contains("plainLyrics") && r["plainLyrics"].is_string() ? r["plainLyrics"].get<std::string>() : "";
    if (!synced.empty())
    {
        size_t pos = 0;
        while (pos < synced.size())
        {
            size_t nl = synced.find('\n', pos);
            std::string line = synced.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
            pos = nl == std::string::npos ? synced.size() : nl + 1;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            // a line can carry several stamps: [00:12.00][01:30.00] text
            std::vector<int64_t> stamps;
            while (line.size() > 2 && line[0] == '[')
            {
                size_t close = line.find(']');
                if (close == std::string::npos) break;
                int64_t ms = ParseStamp(line.substr(1, close - 1));
                if (ms < 0) break;
                stamps.push_back(ms);
                line = line.substr(close + 1);
            }
            for (auto ms : stamps) out.lines.push_back({ ms, Trim(line) });
        }
        std::sort(out.lines.begin(), out.lines.end(), [](const auto& a, const auto& b) { return a.ms < b.ms; });
        out.synced = !out.lines.empty();
    }
    if (!out.synced && !plain.empty())
    {
        size_t pos = 0;
        while (pos <= plain.size())
        {
            size_t nl = plain.find('\n', pos);
            std::string line = plain.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            out.lines.push_back({ -1, line });
            if (nl == std::string::npos) break;
            pos = nl + 1;
        }
    }
    out.found = !out.lines.empty();
    return out;
}

std::string Query(const std::vector<std::pair<std::string, std::string>>& params)
{
    std::string q;
    for (auto& [k, v] : params)
    {
        if (v.empty()) continue;
        q += (q.empty() ? "?" : "&") + k + "=" + UrlEncode(v);
    }
    return q;
}
}

Lyrics::Result Lyrics::Fetch(const Track& t)
{
    {
        std::lock_guard lock(g_mutex);
        auto it = g_cache.find(t.Key());
        if (it != g_cache.end()) return it->second;
    }
    std::string artist = CleanArtist(t.artist);
    std::string title = CleanTitle(t.title, artist);
    int seconds = t.durationMs / 1000;
    Result best;

    // 1) exact match (artist + title + length within ~2 s)
    if (!artist.empty() && !title.empty() && seconds > 0)
    {
        auto r = HttpGet("https://lrclib.net/api/get" + Query({ { "artist_name", artist }, { "track_name", title }, { "duration", std::to_string(seconds) } }), kHeaders, 10000);
        if (r.ok()) best = FromRecord(json::parse(r.body, nullptr, false));
    }
    // 2) search: prefer synced lyrics whose length is closest
    if (!best.found || !best.synced)
    {
        for (const auto& q : { Query({ { "track_name", title }, { "artist_name", artist } }), Query({ { "q", artist + " " + StripGroups(title, false) } }) })
        {
            auto r = HttpGet("https://lrclib.net/api/search" + q, kHeaders, 10000);
            if (!r.ok()) continue;
            auto list = json::parse(r.body, nullptr, false);
            if (!list.is_array()) continue;
            const json* pick = nullptr;
            double pickScore = 1e9;
            for (auto& rec : list)
            {
                double d = seconds > 0 && rec.contains("duration") && rec["duration"].is_number() ? std::fabs(rec["duration"].get<double>() - seconds) : 0;
                if (seconds > 0 && d > 8) continue;  // a different version of the song
                bool hasSynced = rec.contains("syncedLyrics") && rec["syncedLyrics"].is_string();
                double score = d + (hasSynced ? 0 : 20);
                if (score < pickScore) { pickScore = score; pick = &rec; }
            }
            if (pick)
            {
                Result cand = FromRecord(*pick);
                if (cand.found && (!best.found || (cand.synced && !best.synced))) best = cand;
            }
            if (best.found && best.synced) break;
        }
    }
    Log(std::string("Lyrics for \"") + title + "\" by " + artist + ": " + (best.found ? (best.synced ? "synced" : best.instrumental ? "instrumental" : "plain") : "not found"));
    std::lock_guard lock(g_mutex);
    g_cache[t.Key()] = best;
    return best;
}
