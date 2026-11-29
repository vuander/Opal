#pragma once
#include "audio.h"
#include "providers.h"

#include <string>
#include <vector>

struct Settings
{
    bool autoplay = true;
    bool launchSpotify = true;    // fallback: open the Spotify app if the built-in player can't start
    bool ambientGlow = true;      // Ambilight-style light around the cover
    bool rememberVolume = true;
    bool transparency = true;     // Windows 11 acrylic behind the window
    bool motionBlur = true;       // blur lists while they scroll fast
    float volume = 0.8f;
    AudioFx fx;                   // equalizer and sound effects
    std::string spotifyClientId;  // overrides config.json / env var when set
    int provider = 0;             // last used search source
    int windowW = 1180, windowH = 760;
    bool maximized = false;

    static Settings Load();
    void Save() const;
};

struct Playlist
{
    std::string name;
    std::vector<Track> tracks;
    std::string cover;  // custom cover image (copied into %AppData%\Opal\covers), empty = automatic mosaic
};

enum class RepeatMode { Off, All, One };

struct Library
{
    std::vector<Playlist> playlists;
    // last session, restored on launch
    std::vector<Track> queue;
    int queueIndex = -1;
    bool shuffle = false;
    RepeatMode repeat = RepeatMode::Off;

    static Library Load();
    void Save() const;
};
