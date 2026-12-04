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
    s.ambientGlow = j.value("ambilight", s.ambientGlow);
    s.rememberVolume = j.value("rememberVolume", s.rememberVolume);
    s.transparency = j.value("transparency", s.transparency);
    s.motionBlur = j.value("motionBlur", s.motionBlur);
    s.autoUpdate = j.value("autoUpdate", s.autoUpdate);
    s.volume = j.value("volume", s.volume);
    s.spotifyClientId = j.value("spotifyClientId", s.spotifyClientId);
    s.provider = j.value("provider", s.provider);
    s.windowW = j.value("windowW", s.windowW);
    s.windowH = j.value("windowH", s.windowH);
    s.maximized = j.value("maximized", s.maximized);
    if (auto o = j.find("lyricsOffsets"); o != j.end() && o->is_object())
        for (auto& [k, v] : o->items())
            if (v.is_number_integer()) s.lyricsOffsets[k] = std::clamp(v.get<int>(), -60000, 60000);
    if (auto f = j.find("sound"); f != j.end() && f->is_object())
    {
        AudioFx& x = s.fx;
        x.eqPreset = std::max(0, f->value("eqPreset", x.eqPreset));
        x.bass = std::clamp(f->value("bass", x.bass), -12.f, 12.f);
        x.treble = std::clamp(f->value("treble", x.treble), -12.f, 12.f);
        x.surround = f->value("surround", x.surround);
        x.surroundAmount = std::clamp(f->value("surroundAmount", x.surroundAmount), 0.f, 1.f);
        x.room = std::clamp(f->value("room", x.room), 0, 2);
        x.leveling = f->value("leveling", x.leveling);
        x.night = f->value("night", x.night);
    }
    return s;
}

void Settings::Save() const
{
    json j = {
        {"autoplay", autoplay}, {"launchSpotify", launchSpotify}, {"ambilight", ambientGlow},
        {"rememberVolume", rememberVolume}, {"transparency", transparency}, {"motionBlur", motionBlur}, {"autoUpdate", autoUpdate}, {"volume", volume},
        {"spotifyClientId", spotifyClientId}, {"provider", provider},
        {"windowW", windowW}, {"windowH", windowH}, {"maximized", maximized},
        {"lyricsOffsets", lyricsOffsets},
        {"sound", {{"eqPreset", fx.eqPreset}, {"bass", fx.bass}, {"treble", fx.treble}, {"surround", fx.surround},
                   {"surroundAmount", fx.surroundAmount}, {"room", fx.room}, {"leveling", fx.leveling}, {"night", fx.night}}},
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
            l.playlists.push_back({ p.value("name", "Playlist"), p.value("tracks", std::vector<Track>{}), p.value("cover", ""), p.value("liked", false) });
        l.queue = j.value("queue", std::vector<Track>{});
        l.queueIndex = j.value("queueIndex", -1);
        l.shuffle = j.value("shuffle", false);
        l.repeat = (RepeatMode)std::clamp(j.value("repeat", 1), 0, 2);
        // Looping the queue became the default: older libraries saved "off" without anyone choosing it.
        if (!j.value("loopByDefault", false) && l.repeat == RepeatMode::Off) l.repeat = RepeatMode::All;
        if (l.queueIndex >= (int)l.queue.size()) l.queueIndex = -1;
    }
    catch (const std::exception& e) { Log(std::string("library.json is damaged: ") + e.what()); }
    // exactly one "Liked songs" playlist, first in the list
    auto it = std::find_if(l.playlists.begin(), l.playlists.end(), [](const Playlist& p) { return p.liked; });
    if (it == l.playlists.end()) l.playlists.insert(l.playlists.begin(), Playlist{ "Liked songs", {}, "", true });
    else if (it != l.playlists.begin()) std::rotate(l.playlists.begin(), it, it + 1);
    return l;
}

void Library::Save() const
{
    json pls = json::array();
    for (auto& p : playlists) pls.push_back({ {"name", p.name}, {"tracks", p.tracks}, {"cover", p.cover}, {"liked", p.liked} });
    json j = { {"playlists", pls}, {"queue", queue}, {"queueIndex", queueIndex}, {"shuffle", shuffle}, {"repeat", (int)repeat}, {"loopByDefault", true} };
    WriteFileAtomic(LibraryPath(), j.dump());
}
