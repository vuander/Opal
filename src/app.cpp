#include "app.h"
#include "updater.h"
#include "tasks.h"
#include "textures.h"
#include "ui.h"
#include "util.h"

#include <imgui_internal.h>

#include <windows.h>
#include <shobjidl.h>

#include <algorithm>
#include <cmath>
#include <random>
#include <thread>

using namespace UI;

enum ListContext { kSearch = 0, kQueue = 1, kPlaylist = 2 };

static std::mt19937& Rng()
{
    static std::mt19937 rng{ std::random_device{}() };
    return rng;
}

static float EaseOut(float t) { t = std::clamp(t, 0.f, 1.f); return 1.f - (1.f - t) * (1.f - t) * (1.f - t); }

static std::string WebUrl(const Track& t)
{
    if (StartsWith(t.openUri, "http")) return t.openUri;
    if (t.source == "YouTube Music") return "https://music.youtube.com/watch?v=" + t.id;
    if (t.source == "Spotify") return "https://open.spotify.com/track/" + t.id;
    return {};
}

// ====================================================================== lifecycle
void App::Init(HWND h, ID3D11Device* device)
{
    hwnd = h;
    Textures::Init(device);
    lib = Library::Load();
    volume = settings.rememberVolume ? std::clamp(settings.volume, 0.f, 1.f) : 0.8f;
    volumeBeforeMute = volume > 0 ? volume : 0.8f;
    strncpy_s(clientIdBuf, settings.spotifyClientId.c_str(), _TRUNCATE);
    spotify.SetClientIdOverride(settings.spotifyClientId);
    spotify.autoLaunch = settings.launchSpotify;
    spotify.web.parent = hwnd;
    settings.provider = std::clamp(settings.provider, 0, 2);

    audio.onEnded = [this] { OnEnded(); };
    audio.onError = [this](const std::string& m) { OnPlaybackError(m); };
    audio.onStarted = [this] { if (backend == Backend::Vlc) { loading = false; consecutiveFailures = 0; } };
    // Discord-style updates: check right away behind a startup screen
    canSelfUpdate = Updater::CanInstallHere();
    if (settings.autoUpdate)
    {
        Updater::Check(false);
        nextUpdateCheck = NowSeconds() + 6 * 3600;
        splash = canSelfUpdate;
        splashStart = NowSeconds();
    }
    appliedFx = settings.fx;
    audio.SetEffects(appliedFx);  // before Init: the first libVLC instance is built with them
    audio.Init();
    audio.SetVolume(volume);

    media.Init(hwnd);
    media.onCommand = [this](MediaControls::Command c) {
        switch (c)
        {
        case MediaControls::Command::Play: if (!playing) TogglePlay(); break;
        case MediaControls::Command::Pause: if (playing) TogglePlay(); break;
        case MediaControls::Command::Next: Next(false); break;
        case MediaControls::Command::Previous: Prev(); break;
        case MediaControls::Command::Stop: if (playing) TogglePlay(); break;
        }
    };
    media.onSeek = [this](int64_t ms) { SeekTo(ms); };

    Dlp::BackgroundUpdate();
    // The Spotify web player (a WebView2 = extra Edge processes) starts only when a Spotify song is played.

    // Restore last session's queue (paused, ready to resume).
    if (lib.queueIndex >= 0 && lib.queueIndex < (int)lib.queue.size())
    {
        now = lib.queue[lib.queueIndex];
        hasNow = true;
        if (lib.shuffle) unshuffled = lib.queue;
        UpdateWindowTitle();
        media.SetTrack(now);
        media.SetPlaying(false);
    }
}

void App::Shutdown()
{
    settings.volume = volume;
    settings.Save();
    lib.Save();
    audio.Shutdown();
    spotify.web.Shutdown();
    media.Clear();
    Textures::Shutdown();
}

void App::OnDpiChanged(float dpi) { ApplyStyle(dpi); }
float App::TitleBarHeight() const { return S(48); }

ImVec4 App::ClearColor() const
{
    // Fully transparent lets the Windows 11 acrylic backdrop show through; the tint is drawn by DrawBackground.
    return settings.transparency ? ImVec4(0, 0, 0, 0) : ImVec4(0.055f, 0.055f, 0.07f, 1.f);
}

bool App::IsCaptionHit(float x, float y) const
{
    if (y >= TitleBarHeight()) return false;
    for (auto& r : titleItems)
        if (x >= r.x && x < r.z && y >= r.y && y < r.w) return false;
    return true;
}

bool App::IsMaxButtonHit(float x, float y) const
{
    return x >= maxButton.x && x < maxButton.z && y >= maxButton.y && y < maxButton.w;
}

void App::ToggleMaximize() { ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE); }

void App::RecordTitleItem()
{
    ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    titleItems.push_back(ImVec4(a.x, a.y, b.x, b.y));
}

bool App::OnAppCommand(int cmd)
{
    switch (cmd)
    {
    case APPCOMMAND_MEDIA_PLAY_PAUSE: TogglePlay(); return true;
    case APPCOMMAND_MEDIA_PLAY: if (!playing) TogglePlay(); return true;
    case APPCOMMAND_MEDIA_PAUSE: if (playing) TogglePlay(); return true;
    case APPCOMMAND_MEDIA_NEXTTRACK: Next(false); return true;
    case APPCOMMAND_MEDIA_PREVIOUSTRACK: Prev(); return true;
    case APPCOMMAND_MEDIA_STOP: if (playing) TogglePlay(); return true;
    }
    return false;
}

void App::Toast(const std::string& msg, bool error)
{
    toast = msg;
    toastError = error;
    toastAt = NowSeconds();
    if (error) Log("UI error: " + msg);
}

void App::ToggleLike(const Track& t)
{
    auto& v = lib.Liked().tracks;
    auto it = std::find(v.begin(), v.end(), t);
    bool nowLiked = it == v.end();
    if (nowLiked) v.insert(v.begin(), t);  // most recent first, like Spotify
    else v.erase(it);
    if (nowLiked) likedKeys.insert(t.Key()); else likedKeys.erase(t.Key());
    likePopKey = t.Key();
    likePopAt = NowSeconds();
    MarkLibraryDirty();
    Toast(nowLiked ? "Added to Liked songs" : "Removed from Liked songs");
}

// Heart toggle: outline / filled pink, with a springy pop and a ring when you like something.
bool App::LikeButton(const char* id, const Track& t, ImVec2 c, float size)
{
    ImGui::SetCursorScreenPos(ImVec2(c.x - size * 0.5f, c.y - size * 0.5f));
    bool clicked = ImGui::InvisibleButton(id, ImVec2(size, size));
    bool hov = ImGui::IsItemHovered();
    if (hov) { ImGui::SetMouseCursor(ImGuiMouseCursor_Hand); ImGui::SetTooltip(IsLiked(t) ? "Remove from Liked songs  (H)" : "Like  (H)"); }
    if (clicked) ToggleLike(t);
    bool liked = IsLiked(t);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float h = Anim(ImGui::GetItemID(), hov ? 1.f : 0.f, 18.f);
    float pop = 0;
    if (likePopKey == t.Key())
    {
        float e = (float)(NowSeconds() - likePopAt);
        pop = std::exp(-e / 0.16f) * std::sin(e * 26.f) * (liked ? 0.38f : 0.18f);  // damped wobble
        if (liked && e < 0.45f)  // ring
        {
            float k = e / 0.45f;
            dl->AddCircle(c, size * (0.3f + 0.45f * k), Col(1.f, 0.36f, 0.5f, 0.55f * (1 - k)), 32, S(2) * (1 - k) + S(0.5f));
        }
    }
    float isz = size * 0.46f * (1 + pop) * (1 + 0.06f * h);
    ImU32 col = liked ? Col(1.f, 0.36f, 0.50f, 1.f) : White(0.55f + 0.35f * h);
    Icon(dl, c, isz, col, liked ? ICON_HEART_FILL : ICON_HEART);
    return clicked;
}

void App::MarkLibraryDirty()
{
    if (!libraryDirty) libraryDirtyAt = NowSeconds();
    libraryDirty = true;
}

void App::UpdateWindowTitle()
{
    std::string t = hasNow ? now.title + " \xE2\x80\x94 " + now.artist + "  \xC2\xB7  Opal" : "Opal";
    SetWindowTextW(hwnd, Widen(t).c_str());
}

// ====================================================================== providers
Provider* App::ProviderFor(const std::string& source)
{
    if (source == "SoundCloud") return &sc;
    if (source == "YouTube Music") return &yt;
    if (source == "Spotify") return &spotify;
    if (source == "Local") return &local;
    return nullptr;
}

Provider* App::SearchProvider()
{
    Provider* list[] = { &yt, &sc, &spotify };
    return list[std::clamp(settings.provider, 0, 2)];
}

// ====================================================================== playback
void App::PlayFromList(const std::vector<Track>& list, int index)
{
    if (index < 0 || index >= (int)list.size()) return;
    lib.queue = list;
    if (lib.shuffle)
    {
        unshuffled = list;
        Track first = list[index];
        std::vector<Track> rest;
        for (int i = 0; i < (int)list.size(); i++) if (i != index) rest.push_back(list[i]);
        std::shuffle(rest.begin(), rest.end(), Rng());
        lib.queue.clear();
        lib.queue.push_back(first);
        lib.queue.insert(lib.queue.end(), rest.begin(), rest.end());
        index = 0;
    }
    PlayIndex(index);
}

void App::PlayIndex(int i, bool automatic)
{
    if (i < 0 || i >= (int)lib.queue.size()) return;
    lib.queueIndex = i;
    MarkLibraryDirty();
    StartTrack(lib.queue[i], automatic);
}

void App::StartTrack(const Track& t, bool automatic)
{
    unsigned gen = ++playGen;
    now = t;
    hasNow = true;
    loading = true;
    playing = true;
    playStart = NowSeconds();
    startedAutomatically = automatic;
    retriedStream = false;
    trackChangedAt = NowSeconds();
    spotifyAdvanced = false;
    seekDragging = false;
    UpdateWindowTitle();
    media.SetTrack(t);
    media.SetPlaying(true);

    if (t.source == "Spotify")
    {
        audio.Stop();
        backend = Backend::Spotify;
        rs = SpotifyState{};
        rs.durationMs = t.durationMs;
        rsStamp = NowSeconds();
        ignorePollUntil = NowSeconds() + 3;
        int vol = (int)std::lround(volume * 100);
        std::string uri = t.openUri;
        Tasks::Run([this, gen, uri, vol] {
            try
            {
                auto device = spotify.Play(uri);
                spotify.Volume(vol);
                Ui::Post([this, gen, device] {
                    if (gen != playGen) return;
                    loading = false;
                    rs.playing = true;
                    rs.progressMs = 0;
                    rsStamp = NowSeconds();
                    if (device != "Opal") Toast("Playing on " + device);
                });
            }
            catch (const std::exception& e)
            {
                std::string msg = e.what();
                Ui::Post([this, gen, msg] { if (gen == playGen) { loading = false; playing = false; media.SetPlaying(false); Toast(msg, true); } });
            }
        });
    }
    else
    {
        if (backend == Backend::Spotify) Tasks::Run([this] { try { spotify.Pause(); } catch (...) {} });
        backend = Backend::Vlc;
        Provider* p = ProviderFor(t.source);
        std::string url;
        if (t.source == "Local") audio.Play(t.openUri);
        else if (StreamCache::Get(t, url)) audio.Play(url);  // already resolved (prefetched): instant
        else if (p)
        {
            audio.Stop();
            Tasks::Run([this, gen, p, t] {
                try
                {
                    auto u = StreamCache::ResolveCached(p, t);
                    Ui::Post([this, gen, u] { if (gen == playGen) audio.Play(u); });
                }
                catch (const std::exception& e)
                {
                    std::string msg = e.what();
                    Ui::Post([this, gen, msg] { if (gen == playGen) OnFailed(msg); });
                }
            });
        }
    }
    PrefetchUpcoming();
}

void App::PrefetchUpcoming()
{
    // Resolve the next two songs now, so "next" (or auto-advance) starts instantly.
    for (int k = 1; k <= 2; k++)
    {
        int i = lib.queueIndex + k;
        if (i >= (int)lib.queue.size())
        {
            if (lib.repeat != RepeatMode::All || lib.queue.empty()) break;
            i %= (int)lib.queue.size();
        }
        const Track& t = lib.queue[i];
        StreamCache::Prefetch(ProviderFor(t.source), t);
    }
}

void App::OnEnded()
{
    if (NowSeconds() - playStart < 2.5)
    {
        OnFailed("Couldn't play this track. Try another one.");
        return;
    }
    consecutiveFailures = 0;
    if (settings.autoplay || lib.repeat == RepeatMode::One) Next(true);
    else { playing = false; media.SetPlaying(false); }
}

void App::OnPlaybackError(const std::string& msg)
{
    // A stream URL can go stale or be refused; get a fresh one another way once before giving up.
    if (backend != Backend::Vlc || !hasNow || now.source == "Local" || now.openUri.empty() || retriedStream) { OnFailed(msg); return; }
    retriedStream = true;
    loading = true;
    StreamCache::Drop(now);
    unsigned gen = playGen;
    Track t = now;
    Log("Retrying through yt-dlp: " + t.openUri);
    Tasks::Run([this, gen, t, msg] {
        std::string u;
        try { u = Dlp::StreamUrl(t.openUri); }
        catch (const std::exception& e) { Log(std::string("yt-dlp retry: ") + e.what()); }
        Ui::Post([this, gen, t, u, msg] {
            if (gen != playGen) return;
            if (u.empty()) { OnFailed(msg); return; }
            StreamCache::Put(t, u);
            audio.Play(u);
        });
    });
}

void App::OnFailed(const std::string& msg)
{
    loading = false;
    playing = false;
    media.SetPlaying(false);
    Toast(msg, true);
    // If we got here by auto-advancing, keep the music going (but don't loop over a broken queue).
    if (startedAutomatically && settings.autoplay && ++consecutiveFailures < 3) Next(true);
}

void App::TogglePlay()
{
    if (!hasNow)
    {
        if (!lib.queue.empty()) PlayIndex(std::max(0, lib.queueIndex));
        else if (!results.empty()) PlayFromList(results, 0);
        return;
    }
    // Restored session or finished track: start it again.
    if (backend == Backend::None || (backend == Backend::Vlc && !audio.Active() && !loading))
    {
        StartTrack(now, false);
        return;
    }
    playing = !playing;
    media.SetPlaying(playing);
    if (backend == Backend::Vlc) audio.SetPaused(!playing);
    else
    {
        int64_t pos = PositionMs();
        rs.progressMs = (int)pos;
        rs.playing = playing;
        rsStamp = NowSeconds();
        ignorePollUntil = NowSeconds() + 2;
        bool resume = playing;
        Tasks::Run([this, resume] {
            try { resume ? spotify.Resume() : spotify.Pause(); }
            catch (const std::exception& e) { std::string m = e.what(); Ui::Post([this, m] { Toast(m, true); }); }
        });
    }
}

void App::Next(bool automatic)
{
    if (lib.queue.empty()) return;
    if (automatic && lib.repeat == RepeatMode::One) { PlayIndex(lib.queueIndex, true); return; }
    int n = lib.queueIndex + 1;
    if (n >= (int)lib.queue.size())
    {
        if (lib.repeat != RepeatMode::All)
        {
            if (automatic) { playing = false; media.SetPlaying(false); }
            else Toast("That was the last song in the queue.");
            return;
        }
        if (lib.shuffle && !unshuffled.empty())
        {
            lib.queue = unshuffled;
            std::shuffle(lib.queue.begin(), lib.queue.end(), Rng());
        }
        n = 0;
    }
    PlayIndex(n, automatic);
}

void App::Prev()
{
    if (hasNow && PositionMs() > 3000) { SeekTo(0); return; }
    if (lib.queue.empty()) return;
    int p = lib.queueIndex - 1;
    if (p < 0)
    {
        if (lib.repeat == RepeatMode::All) p = (int)lib.queue.size() - 1;
        else { SeekTo(0); return; }
    }
    PlayIndex(p);
}

void App::SeekTo(int64_t ms)
{
    if (!hasNow) return;
    if (backend == Backend::Vlc) audio.Seek(ms);
    else if (backend == Backend::Spotify)
    {
        // Show the new position immediately and ignore stale polls for a moment
        // (the old version jumped back because a poll overwrote the seek).
        rs.progressMs = (int)ms;
        rsStamp = NowSeconds();
        ignorePollUntil = NowSeconds() + 2.5;
        if (ms < LengthMs() - 3000) spotifyAdvanced = false;
        int v = (int)ms;
        Tasks::Run([this, v] {
            try { spotify.Seek(v); }
            catch (const std::exception& e) { std::string m = e.what(); Ui::Post([this, m] { Toast(m, true); }); }
        });
    }
    media.SetTimeline(ms, LengthMs());
}

void App::SetVolume(float v)
{
    volume = std::clamp(v, 0.f, 1.f);
    audio.SetVolume(volume);
    if (backend == Backend::Spotify) { volumePending = true; volumeChangedAt = NowSeconds(); }
}

void App::SetShuffle(bool on)
{
    if (lib.shuffle == on) return;
    lib.shuffle = on;
    if (on)
    {
        unshuffled = lib.queue;
        if (!lib.queue.empty())
        {
            int cur = std::clamp(lib.queueIndex, 0, (int)lib.queue.size() - 1);
            Track first = lib.queue[cur];
            std::vector<Track> rest;
            for (int i = 0; i < (int)lib.queue.size(); i++) if (i != cur) rest.push_back(lib.queue[i]);
            std::shuffle(rest.begin(), rest.end(), Rng());
            lib.queue.clear();
            lib.queue.push_back(first);
            lib.queue.insert(lib.queue.end(), rest.begin(), rest.end());
            lib.queueIndex = hasNow ? 0 : -1;
        }
    }
    else if (!unshuffled.empty())
    {
        lib.queue = unshuffled;
        unshuffled.clear();
        lib.queueIndex = -1;
        if (hasNow)
            for (int i = 0; i < (int)lib.queue.size(); i++)
                if (lib.queue[i] == now) { lib.queueIndex = i; break; }
    }
    MarkLibraryDirty();
    PrefetchUpcoming();
    Toast(on ? "Shuffle on" : "Shuffle off");
}

void App::CycleRepeat()
{
    // queue loop (default) -> this song -> off (stop after the last song)
    lib.repeat = lib.repeat == RepeatMode::All ? RepeatMode::One : lib.repeat == RepeatMode::One ? RepeatMode::Off : RepeatMode::All;
    MarkLibraryDirty();
    Toast(lib.repeat == RepeatMode::Off ? "Repeat off: stops after the last song" : lib.repeat == RepeatMode::All ? "Repeat queue" : "Repeat this song");
}

int64_t App::PositionMs()
{
    if (!hasNow) return 0;
    if (backend == Backend::Vlc) return audio.PositionMs();
    if (backend == Backend::Spotify)
    {
        int64_t p = rs.progressMs;
        if (rs.playing && playing) p += (int64_t)((NowSeconds() - rsStamp) * 1000);
        int64_t len = LengthMs();
        return len > 0 ? std::min(p, len) : p;
    }
    return 0;
}

int64_t App::LengthMs()
{
    if (!hasNow) return 0;
    if (backend == Backend::Vlc) { int64_t l = audio.LengthMs(); return l > 0 ? l : now.durationMs; }
    if (backend == Backend::Spotify && rs.durationMs > 0) return rs.durationMs;
    return now.durationMs;
}

void App::UpdateSpotify()
{
    if (backend != Backend::Spotify || loading) return;
    double t = NowSeconds();
    if (volumePending && t - volumeChangedAt > 0.25)
    {
        volumePending = false;
        int v = (int)std::lround(volume * 100);
        Tasks::Run([this, v] { try { spotify.Volume(v); } catch (...) {} });
    }
    if (!polling && t - lastPoll > 1.2 && t > ignorePollUntil)
    {
        polling = true;
        lastPoll = t;
        unsigned gen = playGen;
        std::string uri = now.openUri;
        Tasks::Run([this, gen, uri] {
            std::optional<SpotifyState> st;
            try { st = spotify.State(); }
            catch (...) {}
            Ui::Post([this, gen, uri, st] {
                polling = false;
                if (gen != playGen || !st || NowSeconds() < ignorePollUntil) return;
                if (st->uri != uri && NowSeconds() - playStart < 4) return;  // Spotify hasn't switched yet
                rs = *st;
                rsStamp = NowSeconds();
                if (playing != st->playing) { playing = st->playing; media.SetPlaying(playing); }
            });
        });
    }
    int64_t len = LengthMs();
    if (playing && len > 0 && PositionMs() >= len - 1200 && !spotifyAdvanced)
    {
        spotifyAdvanced = true;
        if (settings.autoplay || lib.repeat == RepeatMode::One) Next(true);
    }
}

// ====================================================================== queue & playlists
void App::AddToQueue(const std::vector<Track>& tracks, bool playNext)
{
    if (tracks.empty()) return;
    int at = playNext ? std::max(0, lib.queueIndex + 1) : (int)lib.queue.size();
    at = std::min(at, (int)lib.queue.size());
    lib.queue.insert(lib.queue.begin() + at, tracks.begin(), tracks.end());
    if (lib.shuffle) unshuffled.insert(unshuffled.end(), tracks.begin(), tracks.end());
    MarkLibraryDirty();
    PrefetchUpcoming();
    if (tracks.size() == 1) Toast(playNext ? "Playing next: " + tracks[0].title : "Added to queue: " + tracks[0].title);
    else Toast("Added " + std::to_string(tracks.size()) + " songs to the queue");
}

void App::RemoveFromQueue(int i)
{
    if (i < 0 || i >= (int)lib.queue.size()) return;
    Track t = lib.queue[i];
    lib.queue.erase(lib.queue.begin() + i);
    if (lib.shuffle)
        for (size_t k = 0; k < unshuffled.size(); k++)
            if (unshuffled[k] == t) { unshuffled.erase(unshuffled.begin() + k); break; }
    if (i < lib.queueIndex) lib.queueIndex--;
    else if (i == lib.queueIndex) lib.queueIndex = std::min(lib.queueIndex, (int)lib.queue.size()) - 1;  // current keeps playing, next is the following song
    MarkLibraryDirty();
}

void App::MoveInQueue(int from, int to)
{
    int n = (int)lib.queue.size();
    if (from < 0 || from >= n || to < 0 || to >= n || from == to) return;
    Track t = lib.queue[from];
    lib.queue.erase(lib.queue.begin() + from);
    lib.queue.insert(lib.queue.begin() + to, t);
    if (lib.queueIndex == from) lib.queueIndex = to;
    else if (from < lib.queueIndex && to >= lib.queueIndex) lib.queueIndex--;
    else if (from > lib.queueIndex && to <= lib.queueIndex) lib.queueIndex++;
    MarkLibraryDirty();
    PrefetchUpcoming();
}

void App::ClearQueue()
{
    // Keep the current song so playback isn't interrupted.
    std::vector<Track> keep;
    if (hasNow && lib.queueIndex >= 0 && lib.queueIndex < (int)lib.queue.size()) keep.push_back(lib.queue[lib.queueIndex]);
    lib.queue = keep;
    lib.queueIndex = keep.empty() ? -1 : 0;
    unshuffled = lib.shuffle ? keep : std::vector<Track>{};
    MarkLibraryDirty();
}

int App::NewPlaylist(const std::string& name, std::vector<Track> tracks)
{
    std::string n = Trim(name);
    if (n.empty()) n = "Playlist " + std::to_string(lib.playlists.size() + 1);
    lib.playlists.push_back({ n, std::move(tracks) });
    MarkLibraryDirty();
    return (int)lib.playlists.size() - 1;
}

// ====================================================================== search & import
void App::Search()
{
    autoSearchPending = false;
    std::string q = Trim(searchBuf);
    if (q.empty()) return;
    Provider* p = SearchProvider();
    tab = Tab::Search;
    if (p == &spotify && !spotify.Enabled())
    {
        results.clear();
        searchMessage = "Spotify needs a free Client ID. Add it in Settings.";
        return;
    }
    unsigned gen = ++searchGen;
    searching = true;
    searchMessage.clear();
    if (p == &spotify && !spotify.SignedIn()) searchMessage = "Approve Opal in your browser to connect Spotify\xE2\x80\xA6";
    Tasks::Run([this, gen, p, q] {
        try
        {
            auto list = p->Search(q);
            Ui::Post([this, gen, list = std::move(list)]() mutable {
                if (gen != searchGen) return;
                results = std::move(list);
                searching = false;
                resultsAt = NowSeconds();
                resultsScrollReset = true;
                searchMessage = results.empty() ? "No results. Try different words." : "";
                // the first results are the likely clicks: have their links ready
                for (size_t k = 0; k < std::min<size_t>(3, results.size()); k++) StreamCache::Prefetch(ProviderFor(results[k].source), results[k]);
            });
        }
        catch (const std::exception& e)
        {
            std::string msg = e.what();
            Ui::Post([this, gen, msg] { if (gen == searchGen) { searching = false; searchMessage = "Search failed: " + msg; } });
        }
    });
}

void App::ImportFromLink(const std::string& raw)
{
    std::string link = Trim(raw);
    if (link.empty() || importing) return;
    importing = true;
    importMessage = "Importing\xE2\x80\xA6";
    Tasks::Run([this, link] {
        try
        {
            std::vector<Track> tracks;
            std::string name;
            if (IContains(link, "spotify"))
            {
                auto pos = link.find("playlist");
                if (pos == std::string::npos) throw std::runtime_error("For Spotify, paste a playlist link.");
                pos += 9;
                std::string id;
                while (pos < link.size() && isalnum((unsigned char)link[pos])) id += link[pos++];
                if (id.empty()) throw std::runtime_error("That Spotify link doesn't look like a playlist.");
                tracks = spotify.Playlist(id, &name);  // public playlists import even without a Client ID
                if (name.empty()) name = "Spotify playlist";
            }
            else if (IContains(link, "youtube.com") || IContains(link, "youtu.be") || IContains(link, "soundcloud.com"))
                tracks = ImportLink(link, &name);
            else
                throw std::runtime_error("Paste a link from YouTube, YouTube Music, SoundCloud or Spotify.");

            Ui::Post([this, tracks = std::move(tracks), name]() mutable {
                importing = false;
                if (tracks.empty()) { importMessage = "Nothing found at that link."; return; }
                size_t n = tracks.size();
                openPlaylist = NewPlaylist(name.empty() ? "Imported playlist" : name, std::move(tracks));
                tab = Tab::Playlists;
                importOpen = false;
                importBuf[0] = 0;
                importMessage.clear();
                Toast("Imported " + std::to_string(n) + (n == 1 ? " song" : " songs"));
            });
        }
        catch (const std::exception& e)
        {
            std::string msg = e.what();
            Ui::Post([this, msg] { importing = false; importMessage = msg; });
        }
    });
}

void App::PickFiles(bool folder)
{
    HWND owner = hwnd;
    // The shell dialog needs an STA thread; running it off the UI thread keeps the window rendering.
    std::thread([this, owner, folder] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        std::vector<std::wstring> paths;
        IFileOpenDialog* dlg = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))))
        {
            DWORD opts = 0;
            dlg->GetOptions(&opts);
            dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | (folder ? FOS_PICKFOLDERS : FOS_ALLOWMULTISELECT | FOS_FILEMUSTEXIST));
            if (!folder)
            {
                COMDLG_FILTERSPEC types[] = {
                    { L"Audio files", L"*.mp3;*.m4a;*.aac;*.wav;*.flac;*.ogg;*.opus;*.wma;*.aiff;*.webm" },
                    { L"All files", L"*.*" } };
                dlg->SetFileTypes(2, types);
            }
            dlg->SetTitle(folder ? L"Add a music folder" : L"Add music files");
            if (SUCCEEDED(dlg->Show(owner)))
            {
                IShellItemArray* items = nullptr;
                if (SUCCEEDED(dlg->GetResults(&items)))
                {
                    DWORD count = 0;
                    items->GetCount(&count);
                    for (DWORD i = 0; i < count; i++)
                    {
                        IShellItem* it = nullptr;
                        if (SUCCEEDED(items->GetItemAt(i, &it)))
                        {
                            PWSTR p = nullptr;
                            if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p))) { paths.push_back(p); CoTaskMemFree(p); }
                            it->Release();
                        }
                    }
                    items->Release();
                }
            }
            dlg->Release();
        }
        CoUninitialize();
        if (paths.empty()) return;
        std::string name = folder ? Narrow(fs::path(paths[0]).filename().wstring()) : "Local files";
        Ui::Post([this, paths, name] { ImportLocal(paths, true, name); });
    }).detach();
}

void App::ImportLocal(std::vector<std::wstring> paths, bool asPlaylist, std::string playlistName)
{
    Toast("Reading your music\xE2\x80\xA6");
    Tasks::Run([this, paths = std::move(paths), asPlaylist, playlistName] {
        std::vector<Track> tracks;
        for (auto& p : paths)
        {
            std::error_code ec;
            if (fs::is_directory(p, ec)) { auto f = LocalFiles::FromFolder(p); tracks.insert(tracks.end(), f.begin(), f.end()); }
            else if (LocalFiles::IsAudioFile(p)) tracks.push_back(LocalFiles::FromPath(p));
        }
        Ui::Post([this, tracks = std::move(tracks), asPlaylist, playlistName]() mutable {
            if (tracks.empty()) { Toast("No music files found there.", true); return; }
            size_t n = tracks.size();
            if (asPlaylist)
            {
                openPlaylist = NewPlaylist(playlistName, std::move(tracks));
                tab = Tab::Playlists;
                importOpen = false;
                Toast("Added " + std::to_string(n) + (n == 1 ? " song" : " songs"));
            }
            else
            {
                bool start = !hasNow || !playing;
                int first = (int)lib.queue.size();
                AddToQueue(tracks, false);
                if (start) PlayIndex(first);
            }
        });
    });
}

void App::OnDropFiles(std::vector<std::wstring> files) { ImportLocal(std::move(files), false, ""); }

// ====================================================================== frame
void App::Frame()
{
    Textures::BeginFrame();
    UI::BeginFrame();
    likedKeys.clear();
    for (auto& lt : lib.Liked().tracks) likedKeys.insert(lt.Key());
    UI::MotionBlurEnabled = settings.motionBlur;
    if (settings.autoUpdate && nextUpdateCheck > 0 && NowSeconds() >= nextUpdateCheck)
    {
        Updater::Check(false);
        nextUpdateCheck = NowSeconds() + 6 * 3600;
    }
    // a new version found while running downloads quietly; the title bar offers the restart when it's ready
    if (!splash && canSelfUpdate && Updater::GetState() == Updater::State::Available) Updater::Download();
    // Effects apply live; the settings file is written once the edit is finished.
    if (!(settings.fx == appliedFx)) { appliedFx = settings.fx; audio.SetEffects(appliedFx); }
    if (fxChangedAt > 0 && NowSeconds() - fxChangedAt > 0.4 && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) { fxChangedAt = 0; settings.Save(); }
    { static int frames = 0; if (++frames == 240) LogMemory("running (4 s)"); }
    titleItems.clear();
    ImGuiIO& io = ImGui::GetIO();
    double t = NowSeconds();

    // accent follows the cover art
    ImVec4 avg;
    if (hasNow && Textures::AverageColor(now.art, avg))
    {
        float h, s, v;
        ImGui::ColorConvertRGBtoHSV(avg.x, avg.y, avg.z, h, s, v);
        s = std::clamp(s * 1.2f, 0.35f, 0.75f);
        v = std::clamp(v * 1.4f, 0.75f, 0.95f);
        ImGui::ColorConvertHSVtoRGB(h, s, v, accentTarget.x, accentTarget.y, accentTarget.z);
    }
    float k = 1.f - std::exp(-io.DeltaTime * 3.f);
    Accent.x += (accentTarget.x - Accent.x) * k;
    Accent.y += (accentTarget.y - Accent.y) * k;
    Accent.z += (accentTarget.z - Accent.z) * k;

    UpdateSpotify();
    if (autoSearchPending && t - typedAt > 0.45 && strlen(searchBuf) >= 2 && !(SearchProvider() == &spotify && !spotify.SignedIn())) Search();
    if (libraryDirty && t - libraryDirtyAt > 2.0) { libraryDirty = false; lib.Save(); }
    if (playing && t - lastTimeline > 1.0) { lastTimeline = t; media.SetTimeline(PositionMs(), LengthMs()); }

    HandleShortcuts();

    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->Pos);
    ImGui::SetNextWindowSize(vp->Size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::Begin("##main", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove |
                                    ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();

    DrawBackground();
    DrawTitleBar();

    float pad = S(20);
    float top = TitleBarHeight();
    float W = vp->Size.x, H = vp->Size.y;
    float leftW = std::clamp(W * 0.5f, S(400), W - S(380));
    DrawLeftPane(pad, top, leftW - pad, H - top - pad);
    DrawNowPlaying(leftW + pad, top, W - leftW - pad * 2, H - top - pad);

    DrawSettings();
    DrawImport();
    DrawSplash();
    DrawToast();
    ImGui::End();
}

void App::HandleShortcuts()
{
    ImGuiIO& io = ImGui::GetIO();
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
    {
        if (importOpen) importOpen = false;
        else if (settingsOpen) settingsOpen = false;
    }
    if (io.WantTextInput || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) return;

    bool ctrl = io.KeyCtrl, shift = io.KeyShift;
    if (ImGui::IsKeyPressed(ImGuiKey_Space, false)) TogglePlay();
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_RightArrow)) Next(false);
    else if (ctrl && ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) Prev();
    else if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) SeekTo(PositionMs() + (shift ? 15000 : 5000));
    else if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) SeekTo(std::max<int64_t>(0, PositionMs() - (shift ? 15000 : 5000)));
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) SetVolume(volume + 0.05f);
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) SetVolume(volume - 0.05f);
    if (ImGui::IsKeyPressed(ImGuiKey_M, false))
    {
        if (volume > 0) { volumeBeforeMute = volume; SetVolume(0); }
        else SetVolume(volumeBeforeMute > 0 ? volumeBeforeMute : 0.8f);
    }
    if (!ctrl && ImGui::IsKeyPressed(ImGuiKey_S, false)) SetShuffle(!lib.shuffle);
    if (!ctrl && ImGui::IsKeyPressed(ImGuiKey_R, false)) CycleRepeat();
    if (!ctrl && ImGui::IsKeyPressed(ImGuiKey_L, false)) lyricsOpen = !lyricsOpen;
    if (!ctrl && ImGui::IsKeyPressed(ImGuiKey_H, false) && hasNow) ToggleLike(now);
    if (lyricsOpen && hasNow && lyrics.synced)
    {
        // typed characters, so it works on any keyboard layout (AZERTY has no easy [ ])
        int step = 0;
        if (!ImGui::GetIO().WantTextInput)
            for (ImWchar ch : ImGui::GetIO().InputQueueCharacters)
            {
                if (ch == '+' || ch == ']') step += 250;
                if (ch == '-' || ch == '[') step -= 250;
            }
        if (step) { int& o = settings.lyricsOffsets[now.Key()]; o = std::clamp(o + step, -60000, 60000); if (!o) settings.lyricsOffsets.erase(now.Key()); settings.Save(); }
    }
    if ((ctrl && ImGui::IsKeyPressed(ImGuiKey_F, false)) || ImGui::IsKeyPressed(ImGuiKey_Slash, false)) { tab = Tab::Search; focusSearch = true; }
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_L, false)) { importOpen = true; overlayOpenedAt = NowSeconds(); }
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_O, false)) PickFiles(false);
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_Comma, false)) { settingsOpen = true; overlayOpenedAt = NowSeconds(); RefreshProfile(); }
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_1, false)) tab = Tab::Search;
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_2, false)) tab = Tab::Queue;
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_3, false)) tab = Tab::Playlists;
}

// ====================================================================== drawing
void App::DrawBackground()
{
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* bg = ImGui::GetBackgroundDrawList();
    ImVec2 a = vp->Pos, b(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y);
    bg->AddRectFilled(a, b, Col(0.06f, 0.06f, 0.08f, settings.transparency ? 0.55f : 1.f));

}

// Ambilight: light leaving each edge of the cover in the color of the art at that spot, fading out.
// Built from gradient quads on the background layer, so it sits under all the UI.
static ImVec4 GridAt(const std::vector<ImVec4>& g, float u, float v)
{
    float x = std::clamp(u * 16 - 0.5f, 0.f, 15.f), y = std::clamp(v * 16 - 0.5f, 0.f, 15.f);
    int x0 = (int)x, y0 = (int)y, x1 = std::min(x0 + 1, 15), y1 = std::min(y0 + 1, 15);
    float fx = x - x0, fy = y - y0;
    auto at = [&](int xx, int yy) { return g[yy * 16 + xx]; };
    auto lerp = [](ImVec4 a, ImVec4 b, float t) { return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, 1); };
    ImVec4 c = lerp(lerp(at(x0, y0), at(x1, y0), fx), lerp(at(x0, y1), at(x1, y1), fx), fy);
    // a bit more saturated and bright than the art, like light rather than paint
    float l = c.x * 0.299f + c.y * 0.587f + c.z * 0.114f;
    auto sat = [&](float ch) { return std::max(0.f, l + (ch - l) * 1.5f); };
    ImVec4 o(sat(c.x), sat(c.y), sat(c.z), 1);
    // Lift dark colors to a visible brightness while keeping their hue (light from a dark edge is still light).
    float m = std::max({ o.x, o.y, o.z });
    float chroma = m > 0.015f ? (m - std::min({ o.x, o.y, o.z })) / m : 0.f;  // 0 = grey, 1 = pure hue
    float k = m > 0.015f ? 1.f + (std::clamp(0.8f / m, 1.f, 5.f) - 1.f) * std::clamp(chroma * 1.6f, 0.f, 1.f) : 1.f;
    return ImVec4(std::min(o.x * k, 1.f), std::min(o.y * k, 1.f), std::min(o.z * k, 1.f), 1);
}

static void DrawAmbilight(ImDrawList* dl, ImVec2 a0, ImVec2 a1, const std::vector<ImVec4>& grid, float alpha)
{
    if (grid.size() != 256 || alpha <= 0.01f) return;
    const int N = 12;
    float inset = S(10);  // starts under the rounded corners (radius 26), so no gap shows there
    ImVec2 i0(a0.x + inset, a0.y + inset), i1(a1.x - inset, a1.y - inset);
    float w = i1.x - i0.x, h = i1.y - i0.y;
    auto col = [&](float u, float v, float a) { ImVec4 c = GridAt(grid, u, v); return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, a)); };
    // Three layers (short and bright, medium, long and faint) add up to a soft, light-like falloff.
    const float spreads[3] = { S(56), S(140), S(280) }, strengths[3] = { 0.55f, 0.30f, 0.14f };
    const float e = 0.04f;  // sample just inside the art's edge
    for (int L = 0; L < 3; L++)
    {
        float sp = spreads[L], k = strengths[L] * alpha;
        for (int i = 0; i < N; i++)
        {
            float t0 = (float)i / N, t1 = (float)(i + 1) / N;
            float x0 = i0.x + w * t0, x1 = i0.x + w * t1, y0 = i0.y + h * t0, y1 = i0.y + h * t1;
            // top, bottom, left, right (corner colors: upper-left, upper-right, lower-right, lower-left)
            dl->AddRectFilledMultiColor(ImVec2(x0, i0.y - sp), ImVec2(x1, i0.y), col(t0, e, 0), col(t1, e, 0), col(t1, e, k), col(t0, e, k));
            dl->AddRectFilledMultiColor(ImVec2(x0, i1.y), ImVec2(x1, i1.y + sp), col(t0, 1 - e, k), col(t1, 1 - e, k), col(t1, 1 - e, 0), col(t0, 1 - e, 0));
            dl->AddRectFilledMultiColor(ImVec2(i0.x - sp, y0), ImVec2(i0.x, y1), col(e, t0, 0), col(e, t0, k), col(e, t1, k), col(e, t1, 0));
            dl->AddRectFilledMultiColor(ImVec2(i1.x, y0), ImVec2(i1.x + sp, y1), col(1 - e, t0, k), col(1 - e, t0, 0), col(1 - e, t1, 0), col(1 - e, t1, k));
        }
        // corners
        dl->AddRectFilledMultiColor(ImVec2(i0.x - sp, i0.y - sp), i0, col(e, e, 0), col(e, e, 0), col(e, e, k), col(e, e, 0));
        dl->AddRectFilledMultiColor(ImVec2(i1.x, i0.y - sp), ImVec2(i1.x + sp, i0.y), col(1 - e, e, 0), col(1 - e, e, 0), col(1 - e, e, 0), col(1 - e, e, k));
        dl->AddRectFilledMultiColor(i1, ImVec2(i1.x + sp, i1.y + sp), col(1 - e, 1 - e, k), col(1 - e, 1 - e, 0), col(1 - e, 1 - e, 0), col(1 - e, 1 - e, 0));
        dl->AddRectFilledMultiColor(ImVec2(i0.x - sp, i1.y), ImVec2(i0.x, i1.y + sp), col(e, 1 - e, 0), col(e, 1 - e, k), col(e, 1 - e, 0), col(e, 1 - e, 0));
    }
}

void App::DrawTitleBar()
{
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float h = TitleBarHeight();
    float x0 = vp->Pos.x;

    // window buttons (custom title bar)
    float bw = S(46), bh = S(32);
    float cy = bh * 0.5f + S(4);  // shared vertical center for everything in the bar
    float logo = S(20);
    if (ImTextureID tex = Textures::AppIcon((int)std::round(logo)))
        dl->AddImage(ImTextureRef(tex), ImVec2(x0 + S(18), std::round(cy - logo * 0.5f)), ImVec2(x0 + S(18) + logo, std::round(cy - logo * 0.5f) + logo));
    dl->AddText(Semibold, S(14), ImVec2(x0 + S(46), TextTop(Semibold, S(14), cy)), White(0.92f), "Opal");
    float x = vp->Pos.x + vp->Size.x - bw * 3;
    auto winButton = [&](const char* id, const char* icon, bool danger, bool forceHover) {
        ImGui::SetCursorScreenPos(ImVec2(x, 0));
        bool pressed = ImGui::InvisibleButton(id, ImVec2(bw, bh));
        bool hov = ImGui::IsItemHovered() || forceHover;
        float a = Anim(ImGui::GetItemID(), hov ? 1.f : 0.f, 20.f);
        ImVec2 p = ImGui::GetItemRectMin();
        if (a > 0.01f) dl->AddRectFilled(p, ImVec2(p.x + bw, p.y + bh), danger ? Col(0.77f, 0.17f, 0.11f, a) : White(0.08f * a));
        Icon(dl, ImVec2(p.x + bw * 0.5f, p.y + bh * 0.5f), S(10), White(0.75f + 0.25f * a), icon);
        x += bw;
        return pressed;
    };
    if (winButton("##min", ICON_MINIMIZE, false, false)) ShowWindow(hwnd, SW_MINIMIZE);
    RecordTitleItem();
    if (winButton("##max", IsZoomed(hwnd) ? ICON_RESTORE : ICON_MAXIMIZE, false, ncMaxHover)) ToggleMaximize();
    RecordTitleItem();
    { ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax(); maxButton = ImVec4(a.x, a.y, b.x, b.y); }
    if (winButton("##close", ICON_CLOSE, true, false)) PostMessageW(hwnd, WM_CLOSE, 0, 0);
    RecordTitleItem();

    // "Update" pill next to the settings button when a new version is out
    auto ust = Updater::GetState();
    bool readyPill = ust == Updater::State::Ready, githubPill = !canSelfUpdate && ust == Updater::State::Available;
    if (readyPill || githubPill)
    {
        const char* label = readyPill ? "Restart to update" : "Update available";
        float pw = TextWidth(Semibold, S(12), label) + S(26), ph = S(24);
        ImVec2 p0(vp->Pos.x + vp->Size.x - bw * 3 - S(50) - pw, cy - ph * 0.5f);
        ImGui::SetCursorScreenPos(p0);
        bool clicked = ImGui::InvisibleButton("##updatepill", ImVec2(pw, ph));
        float hv = Anim("##updatepillhv", ImGui::IsItemHovered() ? 1.f : 0.f, 16.f);
        if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        RecordTitleItem();
        ImVec2 p1(p0.x + pw, p0.y + ph);
        dl->AddRectFilled(p0, p1, AccentCol(0.22f + 0.12f * hv), ph * 0.5f);
        dl->AddRect(p0, p1, AccentCol(0.45f), ph * 0.5f, S(1));
        dl->AddCircleFilled(ImVec2(p0.x + S(11), p0.y + ph * 0.5f), S(3), AccentCol(1.f), 12);
        dl->AddText(Semibold, S(12), ImVec2(p0.x + S(19), TextTop(Semibold, S(12), p0.y + ph * 0.5f)), White(0.95f), label);
        if (clicked)
        {
            if (readyPill) { settings.Save(); if (!Updater::Install(hwnd)) Toast("Couldn't start the update. Try again later.", true); }
            else OpenInShell(Updater::GetRelease().pageUrl);
        }
    }

    ImGui::SetCursorScreenPos(ImVec2(vp->Pos.x + vp->Size.x - bw * 3 - S(42), 0));
    if (IconButton("##settings", ICON_SETTINGS, S(32), S(14), false, "Settings (Ctrl+,)"))
    {
        settingsOpen = true;
        overlayOpenedAt = NowSeconds();
        RefreshProfile();
    }
    RecordTitleItem();
    (void)h;
}

void App::DrawLeftPane(float x, float y, float w, float h)
{
    // tabs: segmented control with a sliding highlight
    const float tabH = S(38);
    ImGui::SetCursorScreenPos(ImVec2(x, y));
    std::string count = lib.queue.empty() ? std::string() : std::to_string(lib.queue.size());
    const char* labels[] = { "Search", "Queue", "Playlists" };
    const char* badges[] = { nullptr, count.c_str(), nullptr };
    int clicked = PillGroup("##tabs", labels, badges, 3, (int)tab, tabH);
    if (clicked >= 0 && clicked != (int)tab) tab = (Tab)clicked;
    if (tab != shownTab) { shownTab = tab; tabChangedAt = NowSeconds(); }

    // actions, vertically centered on the tabs
    float ib = S(36);
    ImGui::SetCursorScreenPos(ImVec2(x + w - ib * 2 - S(4), y + (tabH - ib) * 0.5f));
    if (IconButton("##importlink", ICON_LINK, ib, S(15), false, "Import a playlist link (Ctrl+L)")) { importOpen = true; overlayOpenedAt = NowSeconds(); importMessage.clear(); }
    ImGui::SameLine(0, S(4));
    if (IconButton("##addfiles", ICON_FOLDER, ib, S(15), false, "Add music from this PC (Ctrl+O)")) PickFiles(false);

    // glass card holding the current page
    float top = y + tabH + S(14);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    Panel(dl, ImVec2(x, top), ImVec2(x + w, y + h), S(20));

    // page transition: fade + short slide
    float e = EaseOut((float)(NowSeconds() - tabChangedAt) / 0.28f);
    float pad = S(14);
    ImGui::SetCursorScreenPos(ImVec2(x + pad + (1.f - e) * S(18), top + pad));
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 0.15f + 0.85f * e);
    float bw = w - pad * 2, bh = y + h - top - pad * 2;
    switch (tab)
    {
    case Tab::Search: DrawSearchTab(bw, bh); break;
    case Tab::Queue: DrawQueueTab(bw, bh); break;
    case Tab::Playlists: DrawPlaylistsTab(bw, bh); break;
    }
    ImGui::PopStyleVar();
}

void App::DrawSearchTab(float w, float h)
{
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float boxH = S(44);
    bool searchFocused = ImGui::GetActiveID() != 0 && ImGui::GetActiveID() == ImGui::GetID("##search");
    float focus = Anim("##searchfocus", searchFocused ? 1.f : 0.f, 18.f);
    ImVec2 b(p.x + w, p.y + boxH);
    dl->AddRectFilled(p, b, Col(0.06f, 0.06f, 0.08f, 0.55f), S(14));
    dl->AddRectFilled(p, b, White(0.05f + 0.04f * focus), S(14));
    dl->AddRect(p, b, focus > 0.01f ? AccentCol(0.25f + 0.45f * focus) : White(0.08f), S(14), S(1) + S(0.5f) * focus);
    Icon(dl, ImVec2(p.x + S(22), p.y + boxH * 0.5f), S(15), White(0.5f + 0.4f * focus), ICON_SEARCH);
    ImGui::SetCursorScreenPos(ImVec2(p.x + S(40), p.y + (boxH - ImGui::GetFrameHeight()) * 0.5f));
    ImGui::SetNextItemWidth(w - S(52));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVarX(ImGuiStyleVar_FramePadding, S(4));
    if (focusSearch) { ImGui::SetKeyboardFocusHere(); focusSearch = false; }
    std::string hint = std::string("Search ") + SearchProvider()->Name() + "\xE2\x80\xA6";
    if (ImGui::InputTextWithHint("##search", hint.c_str(), searchBuf, sizeof searchBuf, ImGuiInputTextFlags_EnterReturnsTrue))
        Search();
    else if (ImGui::IsItemEdited()) { typedAt = NowSeconds(); autoSearchPending = true; }
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(3);

    // sources
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + boxH + S(12)));
    const char* names[] = { "YouTube Music", "SoundCloud", "Spotify" };
    int pick = PillGroup("##sources", names, nullptr, 3, settings.provider, S(32));
    if (pick >= 0 && pick != settings.provider)
    {
        settings.provider = pick;
        settings.Save();
        if (searchBuf[0]) Search();
    }

    float listY = p.y + boxH + S(56);
    ImGui::SetCursorScreenPos(ImVec2(p.x, listY));
    float listH = h - (listY - p.y);
    if (searching && results.empty())
    {
        Spinner(ImVec2(p.x + w * 0.5f, listY + S(60)), S(12), S(3));
        if (!searchMessage.empty())
        {
            float tw = TextWidth(Regular, S(14), searchMessage);
            dl->AddText(Regular, S(14), ImVec2(p.x + (w - tw) * 0.5f, listY + S(90)), White(0.55f), searchMessage.c_str());
        }
        return;
    }
    if (results.empty())
    {
        float tw = TextWidth(Regular, S(14), searchMessage);
        dl->AddText(Regular, S(14), ImVec2(p.x + (w - tw) * 0.5f, listY + S(60)), White(0.5f), searchMessage.c_str());
        return;
    }
    if (searching) Spinner(ImVec2(p.x + w - S(14), p.y + boxH + S(24)), S(7), S(2));
    DrawTrackList("##results", results, kSearch, w, listH, resultsAt, resultsScrollReset);
    resultsScrollReset = false;
}

void App::DrawQueueTab(float w, float h)
{
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (lib.queue.empty())
    {
        const char* msg = "Your queue is empty. Play something from Search or a playlist.";
        float tw = TextWidth(Regular, S(14), msg);
        dl->AddText(Regular, S(14), ImVec2(p.x + (w - tw) * 0.5f, p.y + S(60)), White(0.5f), msg);
        return;
    }
    std::string info = std::to_string(lib.queue.size()) + " songs  \xC2\xB7  drag to reorder, double-click to play";
    dl->AddText(Regular, S(13), ImVec2(p.x + S(4), p.y + S(8)), White(0.5f), info.c_str());
    ImGui::SetCursorScreenPos(ImVec2(p.x + w - S(80), p.y));
    if (Button("Clear", false, S(80))) ClearQueue();
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + S(46)));
    DrawTrackList("##queue", lib.queue, kQueue, w, h - S(46), 0, false);
}

void App::DeletePlaylist(int i)
{
    if (i < 0 || i >= (int)lib.playlists.size() || lib.playlists[i].liked) return;
    RemovePlaylistCover(i);
    lib.playlists.erase(lib.playlists.begin() + i);
    if (openPlaylist == i) openPlaylist = -1;
    else if (openPlaylist > i) openPlaylist--;
    MarkLibraryDirty();
}

void App::RemovePlaylistCover(int i)
{
    if (i < 0 || i >= (int)lib.playlists.size() || lib.playlists[i].cover.empty()) return;
    std::error_code ec;
    fs::remove(fs::path(Widen(lib.playlists[i].cover.substr(4))), ec);
    lib.playlists[i].cover.clear();
    MarkLibraryDirty();
}

void App::PickPlaylistCover(int index)
{
    HWND owner = hwnd;
    std::string name = lib.playlists[index].name;
    std::thread([this, owner, index, name] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        std::wstring path;
        IFileOpenDialog* dlg = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))))
        {
            DWORD opts = 0;
            dlg->GetOptions(&opts);
            dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST);
            COMDLG_FILTERSPEC types[] = { { L"Images", L"*.jpg;*.jpeg;*.png;*.webp;*.bmp;*.gif" } };
            dlg->SetFileTypes(1, types);
            dlg->SetTitle(Widen("Cover for \xE2\x80\x9C" + name + "\xE2\x80\x9D").c_str());
            IShellItem* it = nullptr;
            if (SUCCEEDED(dlg->Show(owner)) && SUCCEEDED(dlg->GetResult(&it)))
            {
                PWSTR p = nullptr;
                if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p))) { path = p; CoTaskMemFree(p); }
                it->Release();
            }
            dlg->Release();
        }
        CoUninitialize();
        if (path.empty()) return;
        // Keep our own copy so the cover survives the original being moved or deleted.
        fs::path dir = RoamingDir() / L"covers";
        std::error_code ec;
        fs::create_directories(dir, ec);
        auto ext = fs::path(path).extension().wstring();
        fs::path dest = dir / (Widen(Base64Url(RandomBytes(9))) + ext);
        if (!fs::copy_file(path, dest, fs::copy_options::overwrite_existing, ec))
        {
            Ui::Post([this] { Toast("Couldn't copy that image.", true); });
            return;
        }
        std::string cover = "img:" + Narrow(dest.wstring());
        Ui::Post([this, index, name, cover] {
            if (index >= (int)lib.playlists.size() || lib.playlists[index].name != name) return;
            RemovePlaylistCover(index);
            lib.playlists[index].cover = cover;
            MarkLibraryDirty();
            Toast("Cover updated");
        });
    }).detach();
}

void App::DrawPlaylistArt(ImDrawList* dl, const Playlist& pl, ImVec2 a0, float size, float rounding)
{
    ImVec2 a1(a0.x + size, a0.y + size);
    int px = size > S(60) ? 512 : 96;
    if (!pl.cover.empty())
    {
        Cover(dl, Textures::Get(pl.cover, px), a0, a1, rounding);
        return;
    }
    if (pl.liked)
    {
        int v0 = dl->VtxBuffer.Size;
        dl->AddRectFilled(a0, a1, White(1.f), rounding);
        ImVec4 c0(0.98f, 0.36f, 0.55f, 1), c1(0.47f, 0.33f, 0.98f, 1);  // pink -> violet, diagonal
        for (int v = v0; v < dl->VtxBuffer.Size; v++)
        {
            ImDrawVert& vx = dl->VtxBuffer[v];
            float k = std::clamp(((vx.pos.x - a0.x) + (vx.pos.y - a0.y)) / (2 * size), 0.f, 1.f);
            ImU32 al = vx.col & IM_COL32_A_MASK;
            vx.col = (ImGui::ColorConvertFloat4ToU32(ImVec4(c0.x + (c1.x - c0.x) * k, c0.y + (c1.y - c0.y) * k, c0.z + (c1.z - c0.z) * k, 1)) & ~IM_COL32_A_MASK) | al;
        }
        Icon(dl, ImVec2(a0.x + size * 0.5f, a0.y + size * 0.52f), size * 0.42f, White(1.f), ICON_HEART_FILL);
        return;
    }
    if (pl.tracks.size() >= 4)
    {
        // automatic 2x2 mosaic of the first covers, clipped to the rounded square
        float half = size * 0.5f;
        ImDrawFlags corners[4] = { ImDrawFlags_RoundCornersTopLeft, ImDrawFlags_RoundCornersTopRight,
                                   ImDrawFlags_RoundCornersBottomLeft, ImDrawFlags_RoundCornersBottomRight };
        for (int k = 0; k < 4; k++)
        {
            ImVec2 m(a0.x + (k % 2) * half, a0.y + (k / 2) * half);
            ImTextureID t = Textures::Get(pl.tracks[k].art, px == 512 ? 256 : 96);
            if (t) dl->AddImageRounded(ImTextureRef(t), m, ImVec2(m.x + half, m.y + half), ImVec2(0, 0), ImVec2(1, 1), White(1), rounding, corners[k]);
            else dl->AddRectFilled(m, ImVec2(m.x + half, m.y + half), White(0.07f), rounding, corners[k]);
        }
        dl->AddRect(a0, a1, White(0.08f), rounding, S(1));
    }
    else Cover(dl, pl.tracks.empty() ? ImTextureID{} : Textures::Get(pl.tracks[0].art, px), a0, a1, rounding);
}

static std::string TotalDuration(const std::vector<Track>& tracks)
{
    int64_t ms = 0;
    for (auto& t : tracks) ms += t.durationMs;
    int64_t min = ms / 60000;
    if (min <= 0) return {};
    return min >= 60 ? std::to_string(min / 60) + " h " + std::to_string(min % 60) + " min" : std::to_string(min) + " min";
}

void App::DrawPlaylistsTab(float w, float h)
{
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (openPlaylist >= (int)lib.playlists.size()) openPlaylist = -1;

    if (openPlaylist < 0)
    {
        if (Button(ICON_ADD "  New playlist", true))
        {
            int i = NewPlaylist("");
            renaming = i;
            strncpy_s(renameBuf, lib.playlists[i].name.c_str(), _TRUNCATE);
            openPlaylist = i;
        }
        ImGui::SameLine(0, S(8));
        if (Button(ICON_LINK "  Import link")) { importOpen = true; overlayOpenedAt = NowSeconds(); importMessage.clear(); }
        ImGui::SameLine(0, S(8));
        if (Button(ICON_FOLDER "  Add folder")) PickFiles(true);

        float y = p.y + S(52);
        ImGui::SetCursorScreenPos(ImVec2(p.x, y));
        if (lib.playlists.empty())
        {
            const char* msg = "No playlists yet. Create one, import a link or add a folder.";
            float tw = TextWidth(Regular, S(14), msg);
            dl->AddText(Regular, S(14), ImVec2(p.x + (w - tw) * 0.5f, y + S(50)), White(0.5f), msg);
            return;
        }
        ImGui::BeginChild("##playlists", ImVec2(w, h - S(52)), 0, ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBackground);
        SmoothScroll();
        ImDrawList* cdl = ImGui::GetWindowDrawList();
        int deleteAt = -1;
        for (int i = 0; i < (int)lib.playlists.size(); i++)
        {
            auto& pl = lib.playlists[i];
            ImGui::PushID(i);
            ImVec2 rp = ImGui::GetCursorScreenPos();
            float rh = S(68), rw = ImGui::GetContentRegionAvail().x;
            bool clicked = ImGui::InvisibleButton("##pl", ImVec2(rw, rh));
            ImGuiID rid = ImGui::GetItemID();
            float hv = Anim(rid, ImGui::IsItemHovered() ? 1.f : 0.f, 18.f);
            if (hv > 0.01f) cdl->AddRectFilled(rp, ImVec2(rp.x + rw, rp.y + rh), White(0.06f * hv), S(12));
            float art = S(52) * (1.f + 0.05f * hv);
            ImVec2 a0(rp.x + S(34) - art * 0.5f, rp.y + rh * 0.5f - art * 0.5f);
            DrawPlaylistArt(cdl, pl, a0, art, S(10));
            float tx = rp.x + S(74) + S(3) * hv;
            TextEllipsis(Semibold, S(15), pl.name, ImVec2(tx, rp.y + S(15)), rw - S(110), White(0.95f));
            std::string sub = std::to_string(pl.tracks.size()) + (pl.tracks.size() == 1 ? " song" : " songs");
            auto dur = TotalDuration(pl.tracks);
            if (!dur.empty()) sub += "  \xC2\xB7  " + dur;
            cdl->AddText(Regular, S(13), ImVec2(tx, rp.y + S(38)), White(0.5f), sub.c_str());
            Icon(cdl, ImVec2(rp.x + rw - S(22), rp.y + rh * 0.5f), S(12), White(0.25f + 0.45f * hv), "\xEE\x9D\xAC");  // E76C chevron
            if (clicked) openPlaylist = i;
            if (UI::BeginContextMenu("##plctx"))
            {
                if (UI::MenuItem("Play", ICON_PLAY) && !pl.tracks.empty()) PlayFromList(pl.tracks, 0);
                if (UI::MenuItem("Add to queue", ICON_LIST)) AddToQueue(pl.tracks, false);
                UI::MenuSeparator();
                if (UI::MenuItem("Change cover\xE2\x80\xA6", "\xEE\xA4\x9B")) PickPlaylistCover(i);
                if (!pl.cover.empty() && UI::MenuItem("Remove cover", ICON_CLOSE)) RemovePlaylistCover(i);
                if (!pl.liked)
                {
                    if (UI::MenuItem("Rename", ICON_EDIT)) { openPlaylist = i; renaming = i; strncpy_s(renameBuf, pl.name.c_str(), _TRUNCATE); }
                    UI::MenuSeparator();
                    if (UI::MenuItem("Delete", ICON_DELETE, true)) deleteAt = i;
                }
                UI::EndMenu();
            }
            ImGui::PopID();
        }
        ImGui::EndChild();
        if (deleteAt >= 0) DeletePlaylist(deleteAt);
        return;
    }

    // ----- one playlist: header with a big cover you can click to change
    auto& pl = lib.playlists[openPlaylist];
    if (IconButton("##back", ICON_BACK, S(36), S(14), false, "All playlists")) { openPlaylist = -1; renaming = -1; return; }

    float cs = S(108);
    ImVec2 c0(p.x + S(46), p.y);
    ImGui::SetCursorScreenPos(c0);
    bool coverClicked = ImGui::InvisibleButton("##cover", ImVec2(cs, cs));
    ImGuiID cid = ImGui::GetItemID();
    float ch = Anim(cid, ImGui::IsItemHovered() ? 1.f : 0.f, 16.f);
    float cp = Anim(cid + 1, ImGui::IsItemActive() ? 0.95f : 1.f, 22.f);
    if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    float side = cs * cp;
    ImVec2 q0(c0.x + (cs - side) * 0.5f, c0.y + (cs - side) * 0.5f), q1(q0.x + side, q0.y + side);
    Shadow(dl, q0, q1, S(12), Col(0, 0, 0, 0.25f), ImVec2(0, S(4)), S(16));
    DrawPlaylistArt(dl, pl, q0, side, S(16));
    if (ch > 0.01f)
    {
        dl->AddRectFilled(q0, q1, Col(0, 0, 0, 0.55f * ch), S(16));
        Icon(dl, ImVec2((q0.x + q1.x) * 0.5f, (q0.y + q1.y) * 0.5f - S(9)), S(18), White(ch), ICON_EDIT);
        const char* lbl = "Change cover";
        float lw = TextWidth(Semibold, S(11.5f), lbl);
        dl->AddText(Semibold, S(11.5f), ImVec2(std::round((q0.x + q1.x - lw) * 0.5f), (q0.y + q1.y) * 0.5f + S(8)), White(0.95f * ch), lbl);
    }
    if (coverClicked) PickPlaylistCover(openPlaylist);

    float tx = c0.x + cs + S(18);
    float tw = w - (tx - p.x);
    if (renaming == openPlaylist)
    {
        ImGui::SetCursorScreenPos(ImVec2(tx, p.y + S(8)));
        ImGui::SetNextItemWidth(tw);
        if (ImGui::IsWindowAppearing() || !ImGui::IsAnyItemActive()) ImGui::SetKeyboardFocusHere();
        bool done = ImGui::InputText("##rename", renameBuf, sizeof renameBuf, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
        if (done || (!ImGui::IsItemActive() && ImGui::IsMouseClicked(0) && !ImGui::IsItemHovered()))
        {
            if (Trim(renameBuf).size()) pl.name = Trim(renameBuf);
            renaming = -1;
            MarkLibraryDirty();
        }
    }
    else TextEllipsis(Bold, S(22), pl.name, ImVec2(tx, p.y + S(10)), tw, White(0.97f));
    std::string sub = std::to_string(pl.tracks.size()) + (pl.tracks.size() == 1 ? " song" : " songs");
    auto dur = TotalDuration(pl.tracks);
    if (!dur.empty()) sub += "  \xC2\xB7  " + dur;
    dl->AddText(Regular, S(13), ImVec2(tx, p.y + S(42)), White(0.55f), sub.c_str());

    ImGui::SetCursorScreenPos(ImVec2(tx, p.y + S(68)));
    if (Button(ICON_PLAY "  Play", true, S(96)) && !pl.tracks.empty()) { if (lib.shuffle) SetShuffle(false); PlayFromList(pl.tracks, 0); }
    ImGui::SameLine(0, S(8));
    ImGui::SetCursorPosY(ImGui::GetCursorPosY());
    if (IconButton("##shuffleplay", ICON_SHUFFLE, S(36), S(14), false, "Shuffle play") && !pl.tracks.empty())
    {
        lib.shuffle = true;
        PlayFromList(pl.tracks, (int)(Rng()() % pl.tracks.size()));
    }
    ImGui::SameLine(0, S(2));
    if (IconButton("##plmore", ICON_MORE, S(36), S(14))) ImGui::OpenPopup("##plmenu");
    bool deleted = false;
    if (UI::BeginMenuPopup("##plmenu"))
    {
        if (UI::MenuItem("Add all to queue", ICON_LIST)) AddToQueue(pl.tracks, false);
        if (UI::MenuItem("Change cover\xE2\x80\xA6", "\xEE\xA4\x9B")) PickPlaylistCover(openPlaylist);
        if (!pl.cover.empty() && UI::MenuItem("Remove cover", ICON_CLOSE)) RemovePlaylistCover(openPlaylist);
        if (!pl.liked)
        {
            if (UI::MenuItem("Rename", ICON_EDIT)) { renaming = openPlaylist; strncpy_s(renameBuf, pl.name.c_str(), _TRUNCATE); }
            UI::MenuSeparator();
            if (UI::MenuItem("Delete playlist", ICON_DELETE, true)) deleted = true;
        }
        UI::EndMenu();
    }
    if (deleted) { DeletePlaylist(openPlaylist); return; }

    float listTop = p.y + cs + S(18);
    ImGui::SetCursorScreenPos(ImVec2(p.x, listTop));
    if (pl.tracks.empty())
    {
        const char* msg = pl.liked ? "No liked songs yet. Click the heart next to a song to add it here."
                                   : "Empty playlist. Right-click any song \xE2\x86\x92 Add to playlist.";
        float mw = TextWidth(Regular, S(14), msg);
        dl->AddText(Regular, S(14), ImVec2(p.x + (w - mw) * 0.5f, listTop + S(40)), White(0.5f), msg);
        return;
    }
    DrawTrackList("##pltracks", pl.tracks, kPlaylist, w, h - (listTop - p.y), 0, false);
}

void App::DrawTrackList(const char* id, const std::vector<Track>& tracks, int context, float w, float h, double appearAt, bool resetScroll)
{
    ImGui::BeginChild(id, ImVec2(w, h), 0, ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBackground);
    SmoothScroll(resetScroll);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float rowH = S(60), gap = S(2);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, gap));
    double t = NowSeconds();
    bool anyHover = false;

    ImGuiListClipper clipper;
    clipper.Begin((int)tracks.size(), rowH + gap);
    int moveFrom = -1, moveTo = -1, playAt = -1, removeAt = -1;
    while (clipper.Step())
    {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; i++)
        {
            const Track& tr = tracks[i];
            ImGui::PushID(i);
            float appear = appearAt > 0 && i < 24 ? EaseOut((float)((t - appearAt - i * 0.025) / 0.3)) : 1.f;
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, appear);
            ImVec2 rp = ImGui::GetCursorScreenPos();
            float rw = ImGui::GetContentRegionAvail().x;
            bool clicked = ImGui::InvisibleButton("##row", ImVec2(rw, rowH));
            bool hovered = ImGui::IsItemHovered();
            bool dbl = hovered && ImGui::IsMouseDoubleClicked(0);
            ImGuiID rowId = ImGui::GetItemID();
            rp.y += (1.f - appear) * S(12);

            bool isCurrent = hasNow && tr == now && (context != kQueue || i == lib.queueIndex);
            float hv = Anim(rowId, hovered ? 1.f : 0.f, 18.f);
            float press = Anim(rowId + 1, ImGui::IsItemActive() ? 1.f : 0.f, 24.f);
            ImVec2 r0(rp.x + S(2) * press, rp.y + S(1) * press), r1(rp.x + rw - S(2) * press, rp.y + rowH - S(1) * press);
            if (isCurrent)
            {
                // accent tint that fades out towards the right (rounded rect, alpha shaded per vertex)
                int v0 = dl->VtxBuffer.Size;
                dl->AddRectFilled(r0, r1, AccentCol(1.f), S(12));
                for (int v = v0; v < dl->VtxBuffer.Size; v++)
                {
                    ImDrawVert& vx = dl->VtxBuffer[v];
                    float t = std::clamp((vx.pos.x - r0.x) / std::max(1.f, r1.x - r0.x), 0.f, 1.f);
                    float k = 0.20f * (1.f - t) * (1.f - t);
                    ImU32 a = (vx.col >> IM_COL32_A_SHIFT) & 0xFF;
                    vx.col = (vx.col & ~IM_COL32_A_MASK) | ((ImU32)(a * k) << IM_COL32_A_SHIFT);
                }
            }
            if (hv > 0.01f) dl->AddRectFilled(r0, r1, White(0.06f * hv), S(12));

            float art = S(44) * (1.f + 0.06f * hv);  // cover pops a little on hover
            float nudge = S(3) * hv;                  // text slides right on hover
            ImVec2 a0(rp.x + S(30) - art * 0.5f, rp.y + rowH * 0.5f - art * 0.5f), a1(a0.x + art, a0.y + art);
            Cover(dl, Textures::Get(tr.art, 96), a0, a1, S(9), appear);
            a0 = ImVec2(rp.x + S(8), rp.y + (rowH - S(44)) * 0.5f);
            a1 = ImVec2(a0.x + S(44), a0.y + S(44));
            if (isCurrent)
            {
                dl->AddRectFilled(a0, a1, Col(0, 0, 0, 0.45f), S(9));
                // little animated equalizer
                for (int b = 0; b < 3; b++)
                {
                    float ph = playing ? (float)(0.5 + 0.5 * std::sin(ImGui::GetTime() * (6.0 + b * 1.7) + b)) : 0.3f;
                    float bh = S(6) + S(12) * ph;
                    float bx = a0.x + S(13) + b * S(7);
                    dl->AddRectFilled(ImVec2(bx, a1.y - S(12) - bh), ImVec2(bx + S(4), a1.y - S(12)), AccentCol(1.f), S(1));
                }
            }
            float tx = a1.x + S(14) + nudge;
            bool likedRow = IsLiked(tr);
            float durW = (tr.durationMs > 0 ? S(54) : S(10)) + (likedRow ? S(22) : 0);
            float textW = rw - (tx - rp.x) - durW - S(10);
            TextEllipsis(Semibold, S(14.5f), tr.title, ImVec2(tx, rp.y + S(11)), textW, isCurrent ? AccentCol(1.f) : White(0.95f));
            std::string sub = tr.artist;
            if (context != kSearch && tr.source != "Local") sub += "  \xC2\xB7  " + tr.source;
            TextEllipsis(Regular, S(13), sub, ImVec2(tx, rp.y + S(32)), textW, White(0.5f));
            if (tr.durationMs > 0)
            {
                auto d = FormatTime(tr.durationMs);
                float dw = TextWidth(Regular, S(13), d);
                dl->AddText(Regular, S(13), ImVec2(std::round(rp.x + rw - dw - S(14)), TextTop(Regular, S(13), rp.y + rowH * 0.5f)), White(0.45f + 0.25f * hv), d.c_str());
            }
            if (likedRow)
                Icon(dl, ImVec2(rp.x + rw - S(14) - (tr.durationMs > 0 ? S(44) : 0) - S(12), rp.y + rowH * 0.5f), S(11), Col(1.f, 0.36f, 0.5f, 0.9f), ICON_HEART_FILL);

            // queue: drag & drop reordering
            if (context == kQueue)
            {
                if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID))
                {
                    ImGui::SetDragDropPayload("GLASS_QUEUE_ROW", &i, sizeof(int));
                    ImGui::TextUnformatted(tr.title.c_str());
                    ImGui::EndDragDropSource();
                }
                if (ImGui::BeginDragDropTarget())
                {
                    if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload("GLASS_QUEUE_ROW"))
                    {
                        moveFrom = *(const int*)pl->Data;
                        moveTo = i;
                    }
                    ImGui::EndDragDropTarget();
                }
                if (dbl) playAt = i;
            }
            else if (clicked) playAt = i;

            if (hovered)
            {
                anyHover = true;
                // Hovering a song for a moment resolves its stream, so clicking it starts instantly.
                if (hoverPrefetchKey != tr.Key()) { hoverPrefetchKey = tr.Key(); hoverStart = t; }
                else if (t - hoverStart > 0.15 && hoverStart > 0) { StreamCache::Prefetch(ProviderFor(tr.source), tr); hoverStart = -1; }
            }

            ImGui::PopStyleVar();  // alpha
            if (UI::BeginContextMenu("##ctx"))
            {
                TrackContextMenu(tr, i, context);
                if (context == kQueue || context == kPlaylist) UI::MenuSeparator();
                if (context == kQueue && UI::MenuItem("Remove from queue", ICON_CLOSE, true)) removeAt = i;
                if (context == kPlaylist && UI::MenuItem("Remove from playlist", ICON_CLOSE, true)) removeAt = i;
                UI::EndMenu();
            }
            ImGui::PopID();
        }
    }
    ImGui::PopStyleVar();
    if (!anyHover && ImGui::IsWindowHovered()) hoverPrefetchKey.clear();
    ImGui::EndChild();

    // apply after iterating (the vectors may change)
    if (context == kQueue)
    {
        if (moveFrom >= 0) MoveInQueue(moveFrom, moveTo);
        if (removeAt >= 0) RemoveFromQueue(removeAt);
        if (playAt >= 0) PlayIndex(playAt);
    }
    else if (context == kPlaylist && openPlaylist >= 0)
    {
        if (removeAt >= 0)
        {
            auto& v = lib.playlists[openPlaylist].tracks;
            if (removeAt < (int)v.size()) v.erase(v.begin() + removeAt);
            MarkLibraryDirty();
        }
        else if (playAt >= 0) PlayFromList(lib.playlists[openPlaylist].tracks, playAt);
    }
    else if (context == kSearch && playAt >= 0) PlayFromList(results, playAt);
}

void App::TrackContextMenu(const Track& t, int index, int context)
{
    if (UI::MenuItem("Play", ICON_PLAY))
    {
        if (context == kQueue) PlayIndex(index);
        else if (context == kSearch) PlayFromList(results, index);
        else if (openPlaylist >= 0) PlayFromList(lib.playlists[openPlaylist].tracks, index);
    }
    if (context != kQueue)
    {
        if (UI::MenuItem("Play next", ICON_NEXT)) AddToQueue({ t }, true);
        if (UI::MenuItem("Add to queue", ICON_LIST)) AddToQueue({ t }, false);
    }
    if (IsLiked(t) ? UI::MenuItem("Remove from Liked songs", ICON_HEART_FILL) : UI::MenuItem("Like", ICON_HEART)) ToggleLike(t);
    if (UI::BeginSubMenu("Add to playlist", ICON_LIBRARY))
    {
        for (int i = 0; i < (int)lib.playlists.size(); i++)
        {
            if (lib.playlists[i].liked) continue;
            ImGui::PushID(i);
            if (UI::MenuItem(lib.playlists[i].name.c_str(), ICON_MUSIC))
            {
                lib.playlists[i].tracks.push_back(t);
                MarkLibraryDirty();
                Toast("Added to " + lib.playlists[i].name);
            }
            ImGui::PopID();
        }
        if (lib.playlists.size() > 1) UI::MenuSeparator();
        if (UI::MenuItem("New playlist", ICON_ADD))
        {
            int i = NewPlaylist("", { t });
            Toast("Created " + lib.playlists[i].name);
        }
        UI::EndSubMenu();
    }
    auto url = WebUrl(t);
    if (!url.empty() || t.source == "Local") UI::MenuSeparator();
    if (!url.empty() && UI::MenuItem("Open in browser", ICON_OPEN)) OpenInShell(url);
    if (t.source == "Local" && UI::MenuItem("Show in folder", ICON_FOLDER)) OpenInShell(Narrow(fs::path(Widen(t.openUri)).parent_path().wstring()));
}

void App::DrawNowPlaying(float x, float y, float w, float h)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float colW = std::min(w - S(20), S(440));
    float cx = x + w * 0.5f;

    // Cover: only switch once the new image is decoded, then crossfade (no flash of the placeholder).
    if (hasNow && now.art != artShown && Textures::Get(now.art, 512))
    {
        artPrev = artShown;
        artShown = now.art;
        artChangedAt = NowSeconds();
    }
    if (!hasNow && !artShown.empty()) { artPrev = artShown; artShown.clear(); artChangedAt = NowSeconds(); }

    float controlsH = S(250);
    float art = std::clamp(std::min(colW, h - controlsH - S(30)), S(140), S(420));
    float blockH = art + controlsH;
    float top = y + std::max(S(10), (h - blockH) * 0.45f);

    float fade = EaseOut((float)(NowSeconds() - artChangedAt) / 0.45f);
    float scale = Anim("##artscale", playing ? 1.f : 0.90f, 6.f) * (0.96f + 0.04f * fade);  // breathes with play/pause, pops on a new song
    float side = art * scale;
    ImVec2 a0(cx - side * 0.5f, top + (art - side) * 0.5f), a1(a0.x + side, a0.y + side);
    // two-layer shadow: wide accent-colored glow + tight dark contact shadow
    float lift = Anim("##artlift", playing ? 1.f : 0.f, 6.f);
    // Lyrics: fetched in the background for every song so opening them is instant.
    if (hasNow && lyricsKey != now.Key())
    {
        lyricsKey = now.Key();
        lyricsLoading = true;
        lyrics = {};
        lyricsSnap = true;
        lyricsManual = 0;
        Track t = now;
        Tasks::Run([this, t] {
            auto r = Lyrics::Fetch(t);
            Ui::Post([this, t, r] { if (lyricsKey == t.Key()) { lyrics = r; lyricsLoading = false; lyricsSnap = true; } });
        });
    }
    float lyr = Anim("##lyricsview", lyricsOpen ? 1.f : 0.f, 10.f);
    // Ambient light around the cover (crossfades with the art, dims a little when paused or showing lyrics)
    float glow = Anim("##glow", settings.ambientGlow && hasNow ? 1.f : 0.f, 3.f) * (0.7f + 0.3f * lift) * (1.f - 0.3f * lyr);
    if (glow > 0.01f)
    {
        // the light leaves the cover's edges, or the lyrics panel's edges while the lyrics are shown
        ImVec2 p0(cx - colW * 0.5f, top), p1(cx + colW * 0.5f, top + art);
        ImVec2 g0(a0.x + (p0.x - a0.x) * lyr, a0.y + (p0.y - a0.y) * lyr), g1(a1.x + (p1.x - a1.x) * lyr, a1.y + (p1.y - a1.y) * lyr);
        ImDrawList* bgl = ImGui::GetBackgroundDrawList();
        std::vector<ImVec4> grid;
        if (fade < 1.f && Textures::ColorGrid(artPrev, grid)) DrawAmbilight(bgl, g0, g1, grid, glow * (1.f - fade));
        if (Textures::ColorGrid(artShown, grid)) DrawAmbilight(bgl, g0, g1, grid, glow * fade);
    }
    float coverA = 1.f - lyr;
    if (coverA > 0.01f)
    {
        // the cover shrinks back a little as the lyrics come in
        float k = 1.f - 0.06f * lyr;
        ImVec2 m((a0.x + a1.x) * 0.5f, (a0.y + a1.y) * 0.5f), hs((a1.x - a0.x) * 0.5f * k, (a1.y - a0.y) * 0.5f * k);
        ImVec2 c0(m.x - hs.x, m.y - hs.y), c1(m.x + hs.x, m.y + hs.y);
        Shadow(dl, c0, c1, S(18), Col(0, 0, 0, 0.30f * coverA), ImVec2(0, S(6) + S(2) * lift), S(26));
        ImTextureID prevTex = artPrev.empty() ? ImTextureID{} : Textures::Get(artPrev, 512);
        ImTextureID curTex = artShown.empty() ? ImTextureID{} : Textures::Get(artShown, 512);
        if (fade < 1.f) Cover(dl, prevTex, c0, c1, S(26), coverA);
        if (curTex || fade >= 1.f) Cover(dl, curTex, c0, c1, S(26), (curTex ? fade : 1.f) * coverA);
    }
    if (lyr > 0.01f) DrawLyrics(ImVec2(cx - colW * 0.5f, top), ImVec2(cx + colW * 0.5f, top + art), lyr);

    float ty = top + art + S(26);
    std::string title = hasNow ? now.title : "Nothing playing";
    std::string artist = hasNow ? now.artist : "Search for a song or import a playlist";
    // the text slides up and fades in when the song changes (title first, then artist)
    double since = NowSeconds() - trackChangedAt;
    float e1 = EaseOut((float)(since / 0.40)), e2 = EaseOut((float)((since - 0.06) / 0.40)), e3 = EaseOut((float)((since - 0.12) / 0.40));
    float tw = std::min(TextWidth(Bold, S(23), title), colW);
    TextEllipsis(Bold, S(23), title, ImVec2(cx - tw * 0.5f, ty + (1 - e1) * S(10)), colW, White(0.97f * e1));
    float aw = std::min(TextWidth(Regular, S(15), artist), colW);
    TextEllipsis(Regular, S(15), artist, ImVec2(cx - aw * 0.5f, ty + S(32) + (1 - e2) * S(10)), colW, White(0.6f * e2));
    if (hasNow)
    {
        std::string src = now.source == "Local" ? "This PC" : now.source;
        float sw = TextWidth(Semibold, S(11), src) + S(16);
        ImVec2 s0(std::round(cx - sw * 0.5f), ty + S(56) + (1 - e3) * S(8)), s1(s0.x + sw, s0.y + S(20));
        dl->AddRectFilled(s0, s1, AccentCol(0.16f * e3), S(10));
        dl->AddText(Semibold, S(11), ImVec2(s0.x + S(8), TextTop(Semibold, S(11), (s0.y + s1.y) * 0.5f)), AccentCol(0.95f * e3), src.c_str());
    }
    if (hasNow) LikeButton("##likenow", now, ImVec2(cx + tw * 0.5f + S(26), ty + S(15) + (1 - e1) * S(10)), S(34));
    if (loading) Spinner(ImVec2(cx + tw * 0.5f + S(58), ty + S(13)), S(7), S(2));

    // seek bar: shows the drag position while dragging and seeks ONCE on release
    float sy = ty + S(92);
    int64_t len = LengthMs(), pos = PositionMs();
    float frac = seekDragging ? seekFrac : (len > 0 ? (float)pos / (float)len : 0.f);
    ImGui::SetCursorScreenPos(ImVec2(cx - colW * 0.5f, sy));
    bool active = false;
    if (SeekBar("##seek", &frac, colW, &active, len) && len > 0) SeekTo((int64_t)(frac * len));
    seekDragging = active;
    if (active) seekFrac = frac;
    int64_t shownPos = seekDragging ? (int64_t)(seekFrac * len) : pos;
    auto cur = FormatTime(shownPos), tot = FormatTime(len);
    dl->AddText(Regular, S(12.5f), ImVec2(cx - colW * 0.5f, sy + S(24)), White(0.5f), cur.c_str());
    float totW = TextWidth(Regular, S(12.5f), tot);
    dl->AddText(Regular, S(12.5f), ImVec2(cx + colW * 0.5f - totW, sy + S(24)), White(0.5f), tot.c_str());

    // transport
    float by = sy + S(52);
    float play = S(62), btn = S(44), gap = S(14);
    float rowW = btn * 4 + play + gap * 4;
    ImGui::SetCursorScreenPos(ImVec2(cx - rowW * 0.5f, by + (play - btn) * 0.5f));
    if (IconButton("##shuffle", ICON_SHUFFLE, btn, S(16), lib.shuffle, "Shuffle (S)")) SetShuffle(!lib.shuffle);
    ImGui::SameLine(0, gap);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY());
    if (IconButton("##prev", ICON_PREV, btn, S(18), false, "Previous (Ctrl+Left)")) Prev();
    ImGui::SameLine(0, gap);
    ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, by));
    if (PlayButton("##play", playing, play)) TogglePlay();
    ImGui::SameLine(0, gap);
    ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, by + (play - btn) * 0.5f));
    if (IconButton("##next", ICON_NEXT, btn, S(18), false, "Next (Ctrl+Right)")) Next(false);
    ImGui::SameLine(0, gap);
    const char* rIcon = lib.repeat == RepeatMode::One ? ICON_REPEAT_ONE : ICON_REPEAT_ALL;
    if (IconButton("##repeat", rIcon, btn, S(16), lib.repeat != RepeatMode::Off, "Repeat (R)")) CycleRepeat();

    // volume
    float vy = by + play + S(22);
    float vw = S(150);
    ImGui::SetCursorScreenPos(ImVec2(cx - (vw + S(84)) * 0.5f, vy));
    if (IconButton("##mute", volume <= 0.001f ? ICON_MUTE : ICON_VOLUME, S(32), S(14), false, "Mute (M)"))
    {
        if (volume > 0) { volumeBeforeMute = volume; SetVolume(0); }
        else SetVolume(volumeBeforeMute > 0 ? volumeBeforeMute : 0.8f);
    }
    ImGui::SameLine(0, S(8));
    ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, vy + S(6)));
    float v = volume;
    if (VolumeSlider("##volume", &v, vw)) SetVolume(v);
    ImGui::SameLine(0, S(12));
    ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, vy));
    if (IconButton("##lyrics", ICON_MIC, S(32), S(14), lyricsOpen, "Lyrics (L)")) lyricsOpen = !lyricsOpen;
}

// Lyrics in place of the cover. Synced lyrics follow the song: the current line is lit and kept
// near the upper third, the others dim with distance and fade at the edges. Click a line to jump there.
void App::DrawLyrics(ImVec2 a, ImVec2 b, float alpha)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 pa = a, pb = b;  // the panel
    ImVec2 c((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
    auto message = [&](const char* msg) {
        float tw = TextWidth(Semibold, S(15), msg);
        dl->AddText(Semibold, S(15), ImVec2(c.x - tw * 0.5f, c.y - S(10)), White(0.55f * alpha), msg);
    };
    // Backdrop: the blurred cover, darkened so the text reads well (also fills the ambient light's center).
    if (ImTextureID blurred = artShown.empty() ? ImTextureID{} : Textures::GetBlurred(artShown))
        dl->AddImageRounded(ImTextureRef(blurred), a, b, ImVec2(0.1f, 0.1f), ImVec2(0.9f, 0.9f), White(alpha), S(26));
    dl->AddRectFilled(a, b, Col(0.04f, 0.04f, 0.06f, 0.45f * alpha), S(26));
    dl->AddRect(a, b, White(0.08f * alpha), S(26), S(1));
    a.x += S(28); b.x -= S(28); a.y += S(14); b.y -= S(14);  // text area inside the panel
    float W = b.x - a.x, H = b.y - a.y;
    if (!hasNow) { message("Nothing playing"); return; }
    if (lyricsLoading) { Spinner(c, S(10), S(2.5f)); return; }
    if (lyrics.instrumental) { message("Instrumental"); return; }
    if (!lyrics.found) { message("No lyrics found for this song"); return; }

    // Layout: big bold lines, left-aligned and word-wrapped (like Apple Music).
    ImFont* font = Bold;
    const float fs = S(25), lh = fs * 1.22f, gap = S(16);
    struct Row { const char* s; const char* e; };
    size_t n = lyrics.lines.size();
    std::vector<std::vector<Row>> rows(n);
    std::vector<float> lineY(n), lineH(n);
    static const std::string note = "\xE2\x99\xAA";  // instrumental break in synced lyrics
    float y = 0;
    for (size_t i = 0; i < n; i++)
    {
        const std::string& text = lyrics.lines[i].text.empty() && lyrics.synced ? note : lyrics.lines[i].text;
        const char* s = text.c_str();
        const char* e = s + text.size();
        while (s < e)
        {
            const char* wrap = font->CalcWordWrapPosition(fs, s, e, W);
            if (wrap <= s) wrap = s + 1;
            rows[i].push_back({ s, wrap });
            s = wrap;
            while (s < e && *s == ' ') s++;
        }
        lineY[i] = y;
        lineH[i] = rows[i].empty() ? lh * 0.5f : rows[i].size() * lh;
        y += lineH[i] + gap;
    }
    float total = y;

    auto off = settings.lyricsOffsets.find(this->now.Key());
    int offset = off != settings.lyricsOffsets.end() ? off->second : 0;
    int cur = -1;
    if (lyrics.synced)
    {
        int64_t pos = PositionMs() - offset + 100;  // a hair early, so the line is lit as it's sung
        for (size_t i = 0; i < n && lyrics.lines[i].ms <= pos; i++) cur = (int)i;
    }

    // Scrolling: keep the sung line in the upper third; the wheel takes over for a few seconds.
    ImGuiIO& io = ImGui::GetIO();
    bool panelHovered = ImGui::IsMouseHoveringRect(pa, pb) && ImGui::IsWindowHovered();
    double now = NowSeconds();
    if (panelHovered && io.MouseWheel != 0) { lyricsManual -= io.MouseWheel * S(80); lyricsManualUntil = now + 4; }
    float follow = cur >= 0 ? lineY[cur] - H * 0.30f : -H * 0.30f;
    float target;
    if (lyrics.synced)
    {
        if (now > lyricsManualUntil) lyricsManual *= std::exp(-io.DeltaTime * 6.f);
        target = follow + lyricsManual;
    }
    else
    {
        lyricsManual = std::clamp(lyricsManual, 0.f, std::max(0.f, total - H + S(40)));
        target = lyricsManual - S(10);
    }
    if (lyricsSnap) { lyricsScroll = target; lyricsSnap = false; }
    lyricsScroll += (target - lyricsScroll) * (1.f - std::exp(-io.DeltaTime * 9.f));

    // Sync pill geometry (top-right of the panel): its clicks aren't line clicks.
    bool differs = lyrics.synced && lyrics.durationMs > 0 && this->now.durationMs > 0 && std::abs(lyrics.durationMs - this->now.durationMs) > 3000;
    char label[32];
    if (offset == 0) snprintf(label, sizeof label, "Sync");
    else snprintf(label, sizeof label, "%+.2f s", offset / 1000.0);
    const float ph = S(28), bw = S(28);
    float lw = TextWidth(Semibold, S(11.5f), label) + S(8);
    float pw = bw * 2 + lw;
    ImVec2 g0(pb.x - S(14) - pw, pa.y + S(14)), g1(g0.x + pw, g0.y + ph);
    bool overPill = lyrics.synced && ImGui::IsMouseHoveringRect(g0, g1);

    dl->PushClipRect(a, b, true);
    for (size_t i = 0; i < n; i++)
    {
        float ly = a.y + lineY[i] - lyricsScroll;
        if (ly + lineH[i] < a.y || ly > b.y) continue;
        bool isCur = (int)i == cur;
        float base = !lyrics.synced ? 0.85f : isCur ? 1.f : (int)i < cur ? 0.26f : std::max(0.22f, 0.42f - 0.05f * (float)(i - cur - 1));
        float lit = Anim(ImGui::GetID((void*)(intptr_t)(i + 1)), base, 10.f);  // brightness glides between lines
        // fade near the top and bottom of the panel
        float cy = ly + lineH[i] * 0.5f;
        float edge = std::clamp((cy - a.y) / S(60), 0.f, 1.f) * std::clamp((b.y - cy) / S(60), 0.f, 1.f);
        ImVec2 r0(pa.x, ly - gap * 0.5f), r1(pb.x, ly + lineH[i] + gap * 0.5f);
        bool hov = lyrics.synced && panelHovered && !overPill && ImGui::IsMouseHoveringRect(r0, r1);
        if (hov)
        {
            lit = std::min(1.f, lit + 0.2f);
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) { SeekTo(lyrics.lines[i].ms); lyricsManual = 0; lyricsManualUntil = 0; }
        }
        ImU32 col = White(lit * edge * alpha);
        for (size_t r = 0; r < rows[i].size(); r++)
            dl->AddText(font, fs, ImVec2(a.x, ly + r * lh), col, rows[i][r].s, rows[i][r].e);
    }
    dl->PopClipRect();

    if (!lyrics.synced)
    {
        const char* hint = "Lyrics aren't synced for this song";
        float tw = TextWidth(Regular, S(11.5f), hint);
        dl->AddText(Regular, S(11.5f), ImVec2(c.x - tw * 0.5f, pb.y + S(4)), White(0.35f * alpha), hint);
        return;
    }

    // Sync pill: shows on hover; stays faintly visible when an offset is set or the versions differ.
    float vis = Anim("##lyrsyncvis", panelHovered ? 1.f : (offset != 0 || differs) ? 0.45f : 0.f, 12.f) * alpha;
    if (vis < 0.01f) return;
    dl->AddRectFilled(g0, g1, Col(0.10f, 0.10f, 0.13f, 0.55f * vis), ph * 0.5f);
    dl->AddRect(g0, g1, White(0.14f * vis), ph * 0.5f, S(1));
    auto step = [&](const char* id, const char* glyph, int delta, float x) {
        ImGui::SetCursorScreenPos(ImVec2(x, g0.y));
        bool clicked = ImGui::InvisibleButton(id, ImVec2(bw, ph));
        bool hv = ImGui::IsItemHovered();
        float h = Anim(ImGui::GetItemID(), hv ? 1.f : 0.f, 18.f);
        ImVec2 cc(x + bw * 0.5f, g0.y + ph * 0.5f);
        if (h > 0.01f) dl->AddCircleFilled(cc, ph * 0.5f - S(3), White(0.12f * h * vis), 24);
        Icon(dl, cc, S(9), White((0.7f + 0.3f * h) * vis), glyph);
        if (hv) { ImGui::SetMouseCursor(ImGuiMouseCursor_Hand); ImGui::SetTooltip(delta > 0 ? "Lyrics later  (+)" : "Lyrics earlier  (-)"); }
        if (clicked)
        {
            int& o = settings.lyricsOffsets[this->now.Key()];
            o = std::clamp(o + delta, -60000, 60000);
            if (!o) settings.lyricsOffsets.erase(this->now.Key());
            settings.Save();
        }
    };
    step("##lyrless", "\xEE\x9C\xB8", -250, g0.x);  // E738 minus
    step("##lyrmore", ICON_ADD, 250, g1.x - bw);
    float tw = TextWidth(Semibold, S(11.5f), label);
    ImVec2 lp(g0.x + bw + (lw - tw) * 0.5f, TextTop(Semibold, S(11.5f), g0.y + ph * 0.5f));
    dl->AddText(Semibold, S(11.5f), lp, White((offset ? 0.95f : 0.65f) * vis), label);
    if (differs && offset == 0) dl->AddCircleFilled(ImVec2(lp.x + tw + S(4), lp.y + S(2)), S(2.5f), AccentCol(vis), 12);
    if (ImGui::IsMouseHoveringRect(ImVec2(g0.x + bw, g0.y), ImVec2(g1.x - bw, g1.y)))
        ImGui::SetTooltip(differs && offset == 0 ? "This version's length differs from the lyrics': nudge them with - / +"
                                                 : "Lyrics timing for this song (- / +)");
}

void App::RefreshProfile()
{
    if (!spotify.Enabled() || !spotify.SignedIn() || profileLoading) return;
    profileLoading = true;
    Tasks::Run([this] {
        std::optional<Spotify::Profile> p;
        std::string err;
        try { p = spotify.GetProfile(); }
        catch (const std::exception& e) { err = e.what(); }
        Ui::Post([this, p, err] { profileLoading = false; profile = p; if (!err.empty()) spotifyMessage = err; });
    });
}

static void SectionTitle(const char* text)
{
    ImGui::Dummy(ImVec2(0, S(6)));
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddText(Semibold, S(12.5f), p, White(0.5f), text);
    ImGui::Dummy(ImVec2(0, S(20)));
}

static bool SettingRow(const char* label, const char* help, bool* v)
{
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x;
    float rh = help ? S(50) : S(38);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddText(Regular, S(14.5f), ImVec2(p.x, p.y + (help ? S(6) : S(10))), White(0.95f), label);
    if (help) dl->AddText(Regular, S(12.5f), ImVec2(p.x, p.y + S(27)), White(0.5f), help);
    ImGui::SetCursorScreenPos(ImVec2(p.x + w - S(44), p.y + (rh - S(24)) * 0.5f));
    ImGui::PushID(label);
    bool changed = Toggle("##t", v);
    ImGui::PopID();
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + rh));
    ImGui::Dummy(ImVec2(w, 0));
    return changed;
}

static bool SliderRow(const char* label, float* v, float lo, float hi, float step, std::string (*fmt)(float))
{
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x;
    float rh = S(38), sw = S(190);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddText(Regular, S(14.5f), ImVec2(p.x, p.y + S(10)), White(0.95f), label);
    std::string val = fmt(*v);
    float vw = TextWidth(Semibold, S(13), val);
    dl->AddText(Semibold, S(13), ImVec2(p.x + w - sw - S(14) - vw, p.y + S(11)), White(0.6f), val.c_str());
    ImGui::SetCursorScreenPos(ImVec2(p.x + w - sw, p.y + (rh - S(20)) * 0.5f));
    float t = (*v - lo) / (hi - lo);
    ImGui::PushID(label);
    bool changed = false;
    if (VolumeSlider("##s", &t, sw))
    {
        float nv = std::clamp(std::round((lo + t * (hi - lo)) / step) * step, lo, hi);
        if (nv != *v) { *v = nv; changed = true; }
    }
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && lo < 0 && hi > 0) { *v = 0; changed = true; }
    ImGui::PopID();
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + rh));
    ImGui::Dummy(ImVec2(w, 0));
    return changed;
}

static std::string FmtDb(float v)
{
    char b[16];
    if (std::fabs(v) < 0.05f) return "0 dB";
    snprintf(b, sizeof b, "%+.0f dB", v);
    return b;
}

static std::string FmtPercent(float v)
{
    return std::to_string((int)std::lround(v * 100)) + " %";
}

// Label (and help) on the left, the caller's control on the right.
static ImVec2 RowStart(const char* label, const char* help, float controlW, float controlH, float& rowH)
{
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x;
    rowH = help ? S(50) : S(40);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddText(Regular, S(14.5f), ImVec2(p.x, p.y + (help ? S(6) : S(11))), White(0.95f), label);
    if (help) dl->AddText(Regular, S(12.5f), ImVec2(p.x, p.y + S(27)), White(0.5f), help);
    ImGui::SetCursorScreenPos(ImVec2(p.x + w - controlW, p.y + (rowH - controlH) * 0.5f));
    return p;
}

static void RowEnd(ImVec2 p, float rowH)
{
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + rowH));
    ImGui::Dummy(ImVec2(ImGui::GetContentRegionAvail().x, 0));
}

void App::DrawSoundSettings()
{
    AudioFx before = settings.fx;
    AudioFx& fx = settings.fx;

    // Equalizer preset
    static std::vector<std::string> presets = [] {
        std::vector<std::string> v = { "None" };
        for (auto& n : AudioFx::PresetNames()) v.push_back(n);
        return v;
    }();
    fx.eqPreset = std::clamp(fx.eqPreset, 0, (int)presets.size() - 1);
    float rh;
    float cw = S(190);
    ImVec2 p = RowStart("Equalizer", nullptr, cw, ImGui::GetFrameHeight(), rh);
    ImGui::SetNextItemWidth(cw);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, S(8));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, S(10));
    if (ImGui::BeginCombo("##eqpreset", presets[fx.eqPreset].c_str(), ImGuiComboFlags_HeightLarge))
    {
        for (int i = 0; i < (int)presets.size(); i++)
            if (ImGui::Selectable(presets[i].c_str(), i == fx.eqPreset)) fx.eqPreset = i;
        ImGui::EndCombo();
    }
    ImGui::PopStyleVar(2);
    RowEnd(p, rh);

    SliderRow("Bass", &fx.bass, -12, 12, 1, FmtDb);
    SliderRow("Treble", &fx.treble, -12, 12, 1, FmtDb);

    SettingRow("3D surround", "Wider, roomier stereo. Best with headphones", &fx.surround);
    if (fx.surround) SliderRow("Surround width", &fx.surroundAmount, 0.f, 1.f, 0.05f, FmtPercent);

    // Room reverb
    static const char* rooms[] = { "Off", "Small room", "Concert hall" };
    float pw = S(6);
    for (auto r : rooms) pw += Semibold->CalcTextSizeA(S(13.5f), FLT_MAX, 0, r).x + S(30);
    p = RowStart("Room", "Adds the echo of a real space", pw, S(32), rh);
    if (int pick = PillGroup("##room", rooms, nullptr, 3, fx.room, S(32)); pick >= 0) fx.room = pick;
    RowEnd(p, rh);

    SettingRow("Volume leveling", "Keeps loud and quiet songs at a similar volume", &fx.leveling);
    SettingRow("Night mode", "Softens loud peaks so you can listen quietly", &fx.night);

    p = RowStart("Spatial sound", "Dolby Atmos or Windows Sonic for headphones, set up in Windows", S(96), S(34), rh);
    if (Button("Open", false, S(96))) OpenInShell("ms-settings:sound");
    RowEnd(p, rh);

    ImGui::PushTextWrapPos(0);
    ImGui::TextDisabled("Effects don't apply to songs played through Spotify.");
    ImGui::PopTextWrapPos();
    if (!(fx == AudioFx{}) && ImGui::SmallButton("Reset sound")) fx = AudioFx{};

    if (!(fx == before)) fxChangedAt = NowSeconds();
}

static void ModalBackground()
{
    // Frosted glass: what's behind the dialog is blurred on the GPU, then a light tint and a fine edge.
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 a = ImGui::GetWindowPos(), b(a.x + ImGui::GetWindowSize().x, a.y + ImGui::GetWindowSize().y);
    float r = S(20);
    float alpha = ImGui::GetStyle().Alpha;
    AddBackdrop(a, b, r, alpha);
    dl->PushClipRectFullScreen();
    Shadow(dl, a, b, S(20), Col(0, 0, 0, 0.28f * alpha), ImVec2(0, S(6)), r);
    dl->AddRectFilled(a, b, Col(0.10f, 0.10f, 0.13f, 0.66f), r);
    dl->AddRect(a, b, White(0.10f), r, S(1));
    dl->PopClipRect();
}

void App::DrawSettings()
{
    if (settingsOpen && !ImGui::IsPopupOpen("Settings")) ImGui::OpenPopup("Settings");
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImVec2 size(std::min(S(560), vp->Size.x - S(40)), std::min(S(640), vp->Size.y - S(80)));
    float alpha = EaseOut((float)(NowSeconds() - overlayOpenedAt) / 0.25f);
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f + (1 - alpha) * S(24)), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(size);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(26), S(22)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, S(20));
    bool open = ImGui::BeginPopupModal("Settings", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar(3);
    if (!open) { settingsOpen = false; return; }
    if (!settingsOpen) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    ModalBackground();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    dl->AddText(Bold, S(22), p, White(0.97f), "Settings");
    ImGui::SetCursorScreenPos(ImVec2(p.x + ImGui::GetContentRegionAvail().x - S(32), p.y - S(2)));
    if (IconButton("##closesettings", ICON_CLOSE, S(32), S(11))) settingsOpen = false;
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + S(40)));

    ImGui::BeginChild("##settingsbody", ImVec2(0, 0), 0, ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBackground);
    SmoothScroll();
    bool save = false;
    SectionTitle("PLAYBACK");
    save |= SettingRow("Autoplay", "Play the next song in the queue automatically", &settings.autoplay);
    save |= SettingRow("Remember volume", nullptr, &settings.rememberVolume);

    SectionTitle("SOUND");
    DrawSoundSettings();

    SectionTitle("LOOK");
    save |= SettingRow("Ambient light", "Glow around the cover in its own colors, like Ambilight", &settings.ambientGlow);
    save |= SettingRow("Transparent window", "Windows 11 acrylic behind Opal", &settings.transparency);
    save |= SettingRow("Motion blur", "Lists blur slightly while they scroll fast, like a camera", &settings.motionBlur);

    SectionTitle("SPOTIFY");
    ImVec2 sp = ImGui::GetCursorScreenPos();
    float cw = ImGui::GetContentRegionAvail().x;
    std::string who, detail;
    if (!spotify.Enabled()) { who = "Not set up"; detail = "Paste your Client ID below to turn Spotify on."; }
    else if (!spotify.SignedIn()) { who = "Not connected"; detail = "Connect your Premium account to play full songs."; }
    else if (profileLoading) { who = "Loading\xE2\x80\xA6"; }
    else if (profile)
    {
        who = profile->name;
        detail = profile->plan == "premium" ? "Spotify Premium" : profile->plan.empty() ? "Connected" : "Free plan. Playback needs Premium";
        if (!profile->country.empty()) detail += " (" + profile->country + ")";
    }
    else { who = "Connected"; detail = spotifyMessage; }
    float av = S(44);
    if (profile && !profile->image.empty()) Cover(dl, Textures::Get(profile->image, 96), sp, ImVec2(sp.x + av, sp.y + av), av * 0.5f);
    else
    {
        dl->AddCircleFilled(ImVec2(sp.x + av * 0.5f, sp.y + av * 0.5f), av * 0.5f, Col(0.11f, 0.73f, 0.33f, 1.f), 32);
        ImVec2 ts = Bold->CalcTextSizeA(S(18), FLT_MAX, 0, "S");
        dl->AddText(Bold, S(18), ImVec2(sp.x + (av - ts.x) * 0.5f, sp.y + (av - ts.y) * 0.5f), White(1.f), "S");
    }
    TextEllipsis(Semibold, S(15), who, ImVec2(sp.x + av + S(14), sp.y + S(3)), cw - av - S(150), White(0.95f));
    TextEllipsis(Regular, S(12.5f), detail, ImVec2(sp.x + av + S(14), sp.y + S(25)), cw - av - S(150), White(0.5f));
    if (spotify.Enabled())
    {
        ImGui::SetCursorScreenPos(ImVec2(sp.x + cw - S(120), sp.y + S(4)));
        if (spotify.SignedIn())
        {
            if (Button("Sign out", false, S(120)))
            {
                if (backend == Backend::Spotify) { Tasks::Run([this] { try { spotify.Pause(); } catch (...) {} }); playing = false; backend = Backend::None; }
                spotify.SignOut();
                profile.reset();
            }
        }
        else if (Button(connecting ? "Waiting\xE2\x80\xA6" : "Connect", true, S(120)) && !connecting)
        {
            connecting = true;
            spotifyMessage = "Approve Opal in your browser\xE2\x80\xA6";
            Tasks::Run([this] {
                std::string err;
                try { spotify.Token(); }
                catch (const std::exception& e) { err = e.what(); }
                Ui::Post([this, err] {
                    connecting = false;
                    spotifyMessage = err;
                    if (err.empty()) { spotify.web.Start(hwnd, &spotify); RefreshProfile(); }
                    else Toast(err, true);
                });
            });
        }
    }
    ImGui::SetCursorScreenPos(ImVec2(sp.x, sp.y + av + S(16)));
    ImGui::TextDisabled("Client ID");
    ImGui::SetNextItemWidth(cw - S(100));
    ImGui::InputTextWithHint("##clientid", "From developer.spotify.com/dashboard", clientIdBuf, sizeof clientIdBuf);
    ImGui::SameLine(0, S(8));
    if (Button("Save", false, S(88)))
    {
        settings.spotifyClientId = Trim(clientIdBuf);
        spotify.SetClientIdOverride(settings.spotifyClientId);
        save = true;
        Toast(settings.spotifyClientId.empty() ? "Client ID cleared" : "Client ID saved");
    }
    ImGui::PushTextWrapPos(0);
    ImGui::TextDisabled("Create an app on the Spotify Developer Dashboard and add this Redirect URI: http://127.0.0.1:5543/callback");
    ImGui::PopTextWrapPos();
    if (ImGui::SmallButton("Open the dashboard")) OpenInShell("https://developer.spotify.com/dashboard");
    ImGui::Dummy(ImVec2(0, S(4)));
    if (SettingRow("Use the Spotify app as a fallback", "If the built-in player can't start, play through the Spotify app", &settings.launchSpotify))
    {
        spotify.autoLaunch = settings.launchSpotify;
        save = true;
    }

    SectionTitle("ABOUT");
    {
        ImVec2 ap = ImGui::GetCursorScreenPos();
        float aw = ImGui::GetContentRegionAvail().x;
        std::string ver = std::string("Opal ") + Updater::CurrentVersion();
        dl->AddText(Semibold, S(15), ImVec2(ap.x, ap.y + S(4)), White(0.95f), ver.c_str());
        std::string status;
        switch (Updater::GetState())
        {
        case Updater::State::Checking: status = "Checking for updates\xE2\x80\xA6"; break;
        case Updater::State::UpToDate: status = "You have the latest version"; break;
        case Updater::State::Available: status = "Version " + Updater::GetRelease().version + " is available"; break;
        case Updater::State::Downloading: status = "Downloading the update\xE2\x80\xA6"; break;
        case Updater::State::Ready: status = "Update ready: restart to install it"; break;
        case Updater::State::Failed: status = Updater::Error(); break;
        default: status = "Updates come from GitHub"; break;
        }
        TextEllipsis(Regular, S(12.5f), status, ImVec2(ap.x, ap.y + S(26)), aw - S(170), White(0.5f));
        ImGui::SetCursorScreenPos(ImVec2(ap.x + aw - S(160), ap.y + S(6)));
        auto st = Updater::GetState();
        if (st == Updater::State::Ready)
        {
            if (Button("Restart to update", true, S(160))) { settings.Save(); if (!Updater::Install(hwnd)) Toast("Couldn't start the update. Try again later.", true); }
        }
        else if (st == Updater::State::Available)
        {
            if (Button(canSelfUpdate ? "Download" : "Open GitHub", true, S(160)))
            {
                if (canSelfUpdate) Updater::Download();
                else OpenInShell(Updater::GetRelease().pageUrl);
            }
        }
        else if (Button("Check for updates", false, S(160)) && st != Updater::State::Checking && st != Updater::State::Downloading)
            Updater::Check(true);
        ImGui::SetCursorScreenPos(ImVec2(ap.x, ap.y + S(56)));
        ImGui::Dummy(ImVec2(aw, 0));
        save |= SettingRow("Check for updates automatically", "At launch, then every few hours", &settings.autoUpdate);
    }

    SectionTitle("KEYBOARD SHORTCUTS");
    static const char* keys[][2] = {
        { "Space", "Play / pause" }, { "Ctrl + \xE2\x86\x92 / \xE2\x86\x90", "Next / previous song" },
        { "\xE2\x86\x92 / \xE2\x86\x90", "Seek 5 s (Shift: 15 s)" }, { "\xE2\x86\x91 / \xE2\x86\x93", "Volume" },
        { "M", "Mute" }, { "H", "Like the current song" }, { "S", "Shuffle" }, { "R", "Repeat: queue / song / off" },
        { "Ctrl + F  or  /", "Search" }, { "Ctrl + L", "Import a link" }, { "Ctrl + O", "Add files" },
        { "Ctrl + 1 / 2 / 3", "Search / Queue / Playlists" }, { "Media keys", "Work even when Opal is in the background" },
    };
    for (auto& k : keys)
    {
        ImVec2 kp = ImGui::GetCursorScreenPos();
        float kw = TextWidth(Semibold, S(12.5f), k[0]) + S(16);
        dl->AddRectFilled(kp, ImVec2(kp.x + kw, kp.y + S(24)), White(0.08f), S(6));
        dl->AddText(Semibold, S(12.5f), ImVec2(kp.x + S(8), kp.y + S(4)), White(0.85f), k[0]);
        dl->AddText(Regular, S(13.5f), ImVec2(kp.x + S(170), kp.y + S(3)), White(0.65f), k[1]);
        ImGui::Dummy(ImVec2(cw, S(30)));
    }

    SectionTitle("ABOUT");
    ImGui::TextDisabled("Opal 1.0 (C++ / Dear ImGui). GPL-3.0. Based on GlassPlayer by Jonzu00.");
    if (ImGui::SmallButton("Open data folder")) OpenInShell(Narrow(RoamingDir().wstring()));
    ImGui::SameLine();
    if (ImGui::SmallButton("Open log")) OpenInShell(Narrow((LocalDir() / L"glass.log").wstring()));
    ImGui::Dummy(ImVec2(0, S(10)));
    ImGui::EndChild();
    if (save) settings.Save();
    ImGui::EndPopup();
}

// Startup screen (Discord-style): checks for an update; if there is one it downloads, installs and
// restarts by itself. With no update (or no network) it fades into the app after a moment.
void App::DrawSplash()
{
    if (!splash) return;
    double now = NowSeconds(), t = now - splashStart;
    auto st = Updater::GetState();
    if (splashEnd == 0)
    {
        if (st == Updater::State::Available) Updater::Download();
        else if (st == Updater::State::Ready && !splashInstalling)
        {
            splashInstalling = true;
            settings.Save();
            if (!Updater::Install(hwnd)) splashEnd = now;  // couldn't: just open the app
        }
        else if (st == Updater::State::Downloading || splashInstalling) {}
        else if (st == Updater::State::Checking && t < 4.0) {}       // slow network: don't hold the app up for long
        else if (t > 0.45) splashEnd = now;                           // up to date, offline, or failed
    }
    float alpha = splashEnd > 0 ? 1.f - (float)((now - splashEnd) / 0.35) : 1.f;
    if (alpha <= 0.f) { splash = false; return; }

    // a full-window layer above everything (below the title bar, so its buttons keep working)
    ImGuiViewport* vp = ImGui::GetMainViewport();
    float top = TitleBarHeight();
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x, vp->Pos.y + top));
    ImGui::SetNextWindowSize(ImVec2(vp->Size.x, vp->Size.y - top));
    ImGui::SetNextWindowBgAlpha(0.f);
    ImGui::SetNextWindowFocus();
    ImGui::Begin("##splash", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                      ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 a0 = ImGui::GetWindowPos(), a1(a0.x + ImGui::GetWindowSize().x, a0.y + ImGui::GetWindowSize().y);
    dl->AddRectFilled(ImVec2(vp->Pos.x, vp->Pos.y), a1, Col(0.055f, 0.055f, 0.075f, alpha));
    ImGui::InvisibleButton("##splashblock", ImGui::GetContentRegionAvail());  // swallow clicks meant for the app below

    ImVec2 c((a0.x + a1.x) * 0.5f, (a0.y + a1.y) * 0.5f - S(30));
    float pulse = 1.f + 0.04f * std::sin((float)t * 3.2f);
    float logo = S(84) * pulse;
    if (ImTextureID tex = Textures::AppIcon(128))
        dl->AddImage(ImTextureRef(tex), ImVec2(c.x - logo * 0.5f, c.y - logo * 0.5f), ImVec2(c.x + logo * 0.5f, c.y + logo * 0.5f), ImVec2(0, 0), ImVec2(1, 1), White(alpha));

    std::string status;
    if (splashInstalling || st == Updater::State::Ready) status = "Installing update\xE2\x80\xA6";
    else if (st == Updater::State::Downloading)
        status = "Downloading update\xE2\x80\xA6 " + std::to_string((int)std::lround(Updater::Progress() * 100)) + " %";
    else if (st == Updater::State::Checking || st == Updater::State::Available) status = "Checking for updates\xE2\x80\xA6";
    else status = "Starting\xE2\x80\xA6";
    float tw = TextWidth(Semibold, S(14), status);
    float ty = c.y + S(66);
    dl->AddText(Semibold, S(14), ImVec2(c.x - tw * 0.5f, ty), White(0.8f * alpha), status.c_str());
    if (st == Updater::State::Downloading)
    {
        float bw = S(200), bh = S(4);
        float f = Anim("##splashprog", Updater::Progress(), 10.f);
        ImVec2 b0(c.x - bw * 0.5f, ty + S(30));
        dl->AddRectFilled(b0, ImVec2(b0.x + bw, b0.y + bh), White(0.12f * alpha), bh);
        dl->AddRectFilled(b0, ImVec2(b0.x + bw * f, b0.y + bh), AccentCol(alpha), bh);
    }
    std::string ver = std::string("v") + Updater::CurrentVersion();
    float vw = TextWidth(Regular, S(11.5f), ver);
    dl->AddText(Regular, S(11.5f), ImVec2(c.x - vw * 0.5f, a1.y - S(36)), White(0.3f * alpha), ver.c_str());
    ImGui::End();
}

void App::DrawImport()
{
    if (importOpen && !ImGui::IsPopupOpen("Import")) ImGui::OpenPopup("Import");
    ImGuiViewport* vp = ImGui::GetMainViewport();
    float alpha = EaseOut((float)(NowSeconds() - overlayOpenedAt) / 0.25f);
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f + (1 - alpha) * S(24)), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(S(520), vp->Size.x - S(40)), 0));
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(26), S(22)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, S(20));
    bool open = ImGui::BeginPopupModal("Import", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBackground |
                                                          ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PopStyleVar(3);
    if (!open) { importOpen = false; return; }
    if (!importOpen) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    ModalBackground();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    float cw = ImGui::GetContentRegionAvail().x;
    dl->AddText(Bold, S(20), p, White(0.97f), "Import music");
    ImGui::SetCursorScreenPos(ImVec2(p.x + cw - S(32), p.y - S(4)));
    if (IconButton("##closeimport", ICON_CLOSE, S(32), S(11))) importOpen = false;
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + S(36)));
    ImGui::TextDisabled("A playlist or song link from YouTube, YouTube Music, SoundCloud or Spotify.");
    ImGui::SetNextItemWidth(cw - S(110));
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    bool go = ImGui::InputTextWithHint("##link", "https://\xE2\x80\xA6", importBuf, sizeof importBuf, ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine(0, S(8));
    ImGui::BeginDisabled(importing);
    go |= Button(importing ? "\xE2\x80\xA6" : "Import", true, S(100));
    ImGui::EndDisabled();
    if (go) ImportFromLink(importBuf);
    if (!importMessage.empty())
    {
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(importing ? ImVec4(1, 1, 1, 0.6f) : ImVec4(1.f, 0.55f, 0.5f, 1), "%s", importMessage.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::Dummy(ImVec2(0, S(8)));
    ImGui::TextDisabled("Or from this PC (you can also drop files on the window):");
    if (Button(ICON_FILE "  Add files")) PickFiles(false);
    ImGui::SameLine(0, S(8));
    if (Button(ICON_FOLDER "  Add a folder")) PickFiles(true);
    ImGui::EndPopup();
}

void App::DrawToast()
{
    double age = NowSeconds() - toastAt;
    if (age > 3.6 || toast.empty()) return;
    float a = (float)std::min({ age / 0.15, (3.6 - age) / 0.4, 1.0 });
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* fg = ImGui::GetForegroundDrawList();
    float maxW = std::min(S(520), vp->Size.x - S(40));
    float tw = std::min(TextWidth(Regular, S(14), toast), maxW);
    ImVec2 size(tw + S(36), S(40));
    float slide = (1.f - EaseOut((float)(age / 0.25))) * S(16);
    ImVec2 p(vp->Pos.x + (vp->Size.x - size.x) * 0.5f, vp->Pos.y + vp->Size.y - size.y - S(26) + slide);
    AddBackdrop(p, ImVec2(p.x + size.x, p.y + size.y), size.y * 0.5f, a, fg);
    Shadow(fg, p, ImVec2(p.x + size.x, p.y + size.y), S(10), Col(0, 0, 0, 0.22f * a), ImVec2(0, S(3)), size.y * 0.5f);
    fg->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), toastError ? Col(0.45f, 0.13f, 0.13f, 0.72f * a) : Col(0.12f, 0.12f, 0.15f, 0.62f * a), size.y * 0.5f);
    fg->AddRect(p, ImVec2(p.x + size.x, p.y + size.y), White(0.10f * a), size.y * 0.5f, S(1));
    fg->PushClipRect(p, ImVec2(p.x + size.x - S(18), p.y + size.y));
    fg->AddText(Regular, S(14), ImVec2(p.x + S(18), p.y + (size.y - S(14)) * 0.5f - S(1)), White(0.95f * a), toast.c_str());
    fg->PopClipRect();
}
