#include "library.h"
#include "util.h"

#include <nlohmann/json.hpp>

#include <algorithm>

using json = nlohmann::json;

static fs::path SettingsPath() { return RoamingDir() / L"settings.json"; }
static fs::path LibraryPath() { return RoamingDir() / L"library.json"; }

Settings Settings::Load()
{
    Settings s;
    auto text = ReadFileText(SettingsPath());
    if (!text) return s;
    auto j = json::parse(*text, nullptr, false);
    if (!j.is_object()) return s;
    s.autoplay = j.value("autoplay", s.autoplay);
    s.launchSpotify = j.value("launchSpotify", s.launchSpotify);
    s.ambientGlow = j.value("ambientGlow", s.ambientGlow);
    s.rememberVolume = j.value("rememberVolume", s.rememberVolume);
    s.transparency = j.value("transparency", s.transparency);
    s.motionBlur = j.value("motionBlur", s.motionBlur);
    s.volume = j.value("volume", s.volume);
    s.spotifyClientId = j.value("spotifyClientId", s.spotifyClientId);
    s.provider = j.value("provider", s.provider);
    s.windowW = j.value("windowW", s.windowW);
    s.windowH = j.value("windowH", s.windowH);
    s.maximized = j.value("maximized", s.maximized);
    return s;
}

void Settings::Save() const
{
    json j = {
        {"autoplay", autoplay}, {"launchSpotify", launchSpotify}, {"ambientGlow", ambientGlow},
        {"rememberVolume", rememberVolume}, {"transparency", transparency}, {"motionBlur", motionBlur}, {"volume", volume},
        {"spotifyClientId", spotifyClientId}, {"provider", provider},
        {"windowW", windowW}, {"windowH", windowH}, {"maximized", maximized},
    };
    WriteFileAtomic(SettingsPath(), j.dump(2));
}

Library Library::Load()
{
    Library l;
    auto text = ReadFileText(LibraryPath());
    if (!text) return l;
    auto j = json::parse(*text, nullptr, false);
    if (!j.is_object()) return l;
    try
    {
        for (auto& p : j.value("playlists", json::array()))
            l.playlists.push_back({ p.value("name", "Playlist"), p.value("tracks", std::vector<Track>{}), p.value("cover", "") });
        l.queue = j.value("queue", std::vector<Track>{});
        l.queueIndex = j.value("queueIndex", -1);
        l.shuffle = j.value("shuffle", false);
        l.repeat = (RepeatMode)std::clamp(j.value("repeat", 0), 0, 2);
        if (l.queueIndex >= (int)l.queue.size()) l.queueIndex = -1;
    }
    catch (const std::exception& e) { Log(std::string("library.json is damaged: ") + e.what()); }
    return l;
}

void Library::Save() const
{
    json pls = json::array();
    for (auto& p : playlists) pls.push_back({ {"name", p.name}, {"tracks", p.tracks}, {"cover", p.cover} });
    json j = { {"playlists", pls}, {"queue", queue}, {"queueIndex", queueIndex}, {"shuffle", shuffle}, {"repeat", (int)repeat} };
    WriteFileAtomic(LibraryPath(), j.dump());
}
