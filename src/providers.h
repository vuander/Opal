#pragma once
#include <nlohmann/json_fwd.hpp>

#include <string>
#include <vector>

struct Track
{
    std::string id, title, artist, art, preview, source, openUri;
    int durationMs = 0;
    std::string Key() const { return source + ":" + id; }
    bool operator==(const Track& o) const { return source == o.source && id == o.id; }
};
void to_json(nlohmann::json& j, const Track& t);
void from_json(const nlohmann::json& j, Track& t);

// A music source. Search/Resolve are blocking: call them from Tasks::Run.
class Provider
{
public:
    virtual ~Provider() = default;
    virtual const char* Name() const = 0;
    virtual bool Enabled() const { return true; }
    virtual std::vector<Track> Search(const std::string& query) = 0;
    // Returns something libVLC can stream right away (URL or local path). Throws on failure.
    virtual std::string Resolve(const Track& t) = 0;
};

// Remembers resolved stream URLs so replaying / skipping back is instant, and lets us
// resolve the next song in the queue before it is needed.
namespace StreamCache
{
    bool Get(const Track& t, std::string& url);
    void Put(const Track& t, const std::string& url);
    void Drop(const Track& t);  // the cached URL didn't play
    // Resolve in the background if not cached yet (deduplicated).
    void Prefetch(Provider* p, const Track& t);
    std::string ResolveCached(Provider* p, const Track& t);  // blocking
}

// yt-dlp, downloaded once to %LocalAppData%\Opal\tools and kept up to date in the background.
namespace Dlp
{
    void Ensure();
    std::string Run(const std::string& args, bool allowPartial = false, int timeoutMs = 60000);
    std::string StreamUrl(const std::string& pageUrl);  // direct audio URL, no download
    void BackgroundUpdate();
}

class SoundCloud : public Provider
{
public:
    const char* Name() const override { return "SoundCloud"; }
    std::vector<Track> Search(const std::string& q) override;
    std::string Resolve(const Track& t) override;
private:
    std::string ClientId(bool refresh);
    std::vector<Track> ApiSearch(const std::string& q);
    std::vector<Track> DlpSearch(const std::string& q);
    std::string clientId;
};

class YouTubeMusic : public Provider
{
public:
    const char* Name() const override { return "YouTube Music"; }
    std::vector<Track> Search(const std::string& q) override;
    std::string Resolve(const Track& t) override;
};

class LocalFiles : public Provider
{
public:
    const char* Name() const override { return "Local"; }
    std::vector<Track> Search(const std::string&) override { return {}; }
    std::string Resolve(const Track& t) override { return t.openUri; }
    static Track FromPath(const std::wstring& path);  // reads title/artist/duration tags
    static bool IsAudioFile(const std::wstring& path);
    static std::vector<Track> FromFolder(const std::wstring& folder);  // recursive
};

// Playlist or song from a YouTube / YouTube Music / SoundCloud link.
std::vector<Track> ImportLink(const std::string& url, std::string* title = nullptr);
