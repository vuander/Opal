#pragma once
#include "audio.h"
#include "library.h"
#include "media_controls.h"
#include "lyrics.h"
#include "providers.h"
#include "spotify.h"

#include <imgui.h>

#include <string>
#include <unordered_set>
#include <vector>

typedef struct HWND__* HWND;
struct ID3D11Device;

class App
{
public:
    void Init(HWND hwnd, ID3D11Device* device);
    void Frame();
    void Shutdown();

    // window integration (main.cpp)
    bool IsCaptionHit(float x, float y) const;  // client coords
    bool IsMaxButtonHit(float x, float y) const;
    bool OnAppCommand(int cmd);
    void OnDropFiles(std::vector<std::wstring> files);
    void OnDpiChanged(float dpi);
    void SetNcMaxHover(bool h) { ncMaxHover = h; }
    void ToggleMaximize();
    ImVec4 ClearColor() const;
    float TitleBarHeight() const;

    Settings settings;

private:
    enum class Tab { Search, Queue, Playlists };
    enum class Backend { None, Vlc, Spotify };

    // --- providers
    Provider* ProviderFor(const std::string& source);
    Provider* SearchProvider();
    YouTubeMusic yt;
    SoundCloud sc;
    Spotify spotify;
    LocalFiles local;

    // --- playback
    void PlayFromList(const std::vector<Track>& list, int index);
    void PlayIndex(int i, bool automatic = false);
    void StartTrack(const Track& t, bool automatic);
    void TogglePlay();
    void Next(bool automatic);
    void Prev();
    void SeekTo(int64_t ms);
    void SetVolume(float v);
    void SetShuffle(bool on);
    void CycleRepeat();
    void OnEnded();
    void OnFailed(const std::string& msg);
    void PrefetchUpcoming();
    void UpdateSpotify();
    int64_t PositionMs();
    int64_t LengthMs();

    // --- queue & playlists
    void AddToQueue(const std::vector<Track>& tracks, bool playNext);
    void RemoveFromQueue(int i);
    void MoveInQueue(int from, int to);
    void ClearQueue();
    int NewPlaylist(const std::string& name, std::vector<Track> tracks = {});
    void DeletePlaylist(int i);
    void PickPlaylistCover(int i);
    void RemovePlaylistCover(int i);
    void DrawPlaylistArt(ImDrawList* dl, const Playlist& pl, ImVec2 a0, float size, float rounding);
    void MarkLibraryDirty();
    void ToggleLike(const Track& t);
    bool IsLiked(const Track& t) const { return likedKeys.count(t.Key()) > 0; }
    bool LikeButton(const char* id, const Track& t, ImVec2 center, float size);

    // --- search & import
    void Search();
    void ImportFromLink(const std::string& link);
    void PickFiles(bool folder);
    void ImportLocal(std::vector<std::wstring> paths, bool asPlaylist, std::string playlistName);

    // --- ui
    void HandleShortcuts();
    void DrawBackground();
    void DrawTitleBar();
    void DrawLeftPane(float x, float y, float w, float h);
    void DrawSearchTab(float w, float h);
    void DrawQueueTab(float w, float h);
    void DrawPlaylistsTab(float w, float h);
    void DrawTrackList(const char* id, const std::vector<Track>& tracks, int context, float w, float h, double appearAt, bool resetScroll);
    void TrackContextMenu(const Track& t, int index, int context);
    void DrawNowPlaying(float x, float y, float w, float h);
    void DrawLyrics(ImVec2 a, ImVec2 b, float alpha);
    void DrawSettings();
    void DrawImport();
    void DrawSplash();
    void DrawToast();
    void Toast(const std::string& msg, bool error = false);
    void RefreshProfile();
    void UpdateWindowTitle();
    void RecordTitleItem();

    HWND hwnd = nullptr;
    AudioEngine audio;
    MediaControls media;
    Library lib;
    std::vector<Track> unshuffled;  // queue order before shuffle was turned on

    Tab tab = Tab::Search;
    char searchBuf[512] = {};
    double typedAt = 0;
    bool autoSearchPending = false;
    bool searching = false;
    unsigned searchGen = 0;
    std::vector<Track> results;
    std::string searchMessage = "Search for songs, artists or albums.";
    double resultsAt = 0;
    bool resultsScrollReset = false;
    bool focusSearch = false;

    int openPlaylist = -1;
    char renameBuf[256] = {};
    int renaming = -1;

    // playback state
    Track now;
    bool hasNow = false;
    Backend backend = Backend::None;
    bool playing = false;
    bool loading = false;
    unsigned playGen = 0;
    double playStart = 0;
    bool startedAutomatically = false;
    int consecutiveFailures = 0;
    AudioFx appliedFx;            // what the audio engine runs with (settings.fx is applied shortly after edits)
    double fxChangedAt = 0;
    // lyrics (fetched for every song, shown in place of the cover)
    bool lyricsOpen = false;
    std::string lyricsKey;        // track the lyrics below belong to
    bool lyricsLoading = false;
    bool lyricsSnap = true;       // jump (don't glide) to the current line on the next frame
    Lyrics::Result lyrics;
    float lyricsScroll = 0, lyricsManual = 0;
    double lyricsManualUntil = 0;
    bool retriedStream = false;  // one fresh resolve (via yt-dlp) after a VLC error
    void OnPlaybackError(const std::string& msg);
    void DrawSoundSettings();
    float volume = 0.8f, volumeBeforeMute = 0.8f;
    bool volumePending = false;
    double volumeChangedAt = 0;
    bool seekDragging = false;
    float seekFrac = 0;

    // spotify remote state
    SpotifyState rs;
    double rsStamp = 0, lastPoll = 0, ignorePollUntil = 0;
    bool polling = false, spotifyAdvanced = false;
    std::optional<Spotify::Profile> profile;
    bool profileLoading = false, connecting = false;
    std::string spotifyMessage;
    char clientIdBuf[128] = {};

    // overlays
    bool settingsOpen = false, importOpen = false;
    std::unordered_set<std::string> likedKeys;  // rebuilt every frame from the Liked songs playlist
    std::string likePopKey;                      // the heart that was just clicked (for its pop)
    double likePopAt = -10;
    // updates, Discord-style: checked on a startup screen (installed right away if found), then
    // downloaded silently while running, with a "restart to update" pill when ready
    double nextUpdateCheck = 0;
    bool splash = false, splashInstalling = false, canSelfUpdate = true;
    double splashStart = 0, splashEnd = 0;
    double overlayOpenedAt = 0;
    char importBuf[1024] = {};
    bool importing = false;
    std::string importMessage;

    // toast
    std::string toast;
    bool toastError = false;
    double toastAt = -100;

    // visuals
    std::string artShown, artPrev;
    double trackChangedAt = 0, tabChangedAt = 0;
    Tab shownTab = Tab::Search;
    double artChangedAt = 0;
    ImVec4 accentTarget = ImVec4(0.55f, 0.65f, 1.0f, 1.f);
    double lastTimeline = 0;
    bool libraryDirty = false;
    double libraryDirtyAt = 0;
    std::string hoverPrefetchKey;
    double hoverStart = 0;

    // title bar hit testing (client coords, last frame)
    std::vector<ImVec4> titleItems;
    ImVec4 maxButton{ 0, 0, 0, 0 };
    bool ncMaxHover = false;
};
