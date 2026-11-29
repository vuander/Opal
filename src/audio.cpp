#include "audio.h"
#include "http.h"
#include "tasks.h"
#include "util.h"

#include <windows.h>
#include <BaseTsd.h>
typedef SSIZE_T ssize_t;
#include <vlc/vlc.h>

#include <algorithm>
#include <cmath>
#include <vector>

void AudioEngine::Init()
{
    Tasks::Run([this] {
        std::vector<const char*> args = {
            "--no-video", "--quiet", "--no-stats", "--no-sub-autodetect-file", "--no-lua",
            "--no-media-library", "--no-osd", "--no-snapshot-preview", "--no-spu",
            "--network-caching=600",  // starts fast, still smooth on normal connections
            "--file-caching=150",
            "--http-reconnect",
        };
        libvlc_instance_t* inst = libvlc_new((int)args.size(), args.data());
        if (!inst)
        {
            const char* e = libvlc_errmsg();
            Log(std::string("libVLC failed to start: ") + (e ? e : "unknown"));
            Ui::Post([this] { if (onError) onError("The audio engine (VLC) failed to start."); });
            return;
        }
        libvlc_set_user_agent(inst, "Opal", kBrowserUserAgent);
        libvlc_media_player_t* mp = libvlc_media_player_new(inst);
        LogMemory("libVLC ready");
        Ui::Post([this, inst, mp] {
            vlc = inst;
            player = mp;
            Attach();
            libvlc_audio_set_volume(player, (int)std::lround(volume * 100));
            if (hasPending) { hasPending = false; Play(pending); }
        });
    });
}

void AudioEngine::Attach()
{
    auto* em = libvlc_media_player_event_manager(player);
    // These fire on a libVLC thread: never call back into libVLC from here, just hop to the UI thread.
    libvlc_event_attach(em, libvlc_MediaPlayerEndReached, [](const libvlc_event_t*, void* self) {
        auto* a = (AudioEngine*)self;
        unsigned gen = a->generation;
        Ui::Post([a, gen] { if (gen == a->generation && a->active) { a->active = false; if (a->onEnded) a->onEnded(); } });
    }, this);
    libvlc_event_attach(em, libvlc_MediaPlayerEncounteredError, [](const libvlc_event_t*, void* self) {
        auto* a = (AudioEngine*)self;
        unsigned gen = a->generation;
        Ui::Post([a, gen] { if (gen == a->generation && a->active) { a->active = false; if (a->onError) a->onError("Couldn't play this track."); } });
    }, this);
    libvlc_event_attach(em, libvlc_MediaPlayerPlaying, [](const libvlc_event_t*, void* self) {
        auto* a = (AudioEngine*)self;
        unsigned gen = a->generation;
        Ui::Post([a, gen] {
            if (gen != a->generation || !a->player) return;
            libvlc_audio_set_volume(a->player, (int)std::lround(a->volume * 100));  // the audio output only exists now
            if (a->onStarted) a->onStarted();
        });
    }, this);
}

void AudioEngine::Shutdown()
{
    if (player) { libvlc_media_player_stop(player); libvlc_media_player_release(player); player = nullptr; }
    if (vlc) { libvlc_release(vlc); vlc = nullptr; }
}

void AudioEngine::Play(const std::string& src)
{
    generation++;
    paused = false;
    active = true;
    lastVlcTime = -1;
    seekTarget = -1;
    if (!player) { pending = src; hasPending = true; return; }

    bool isUrl = StartsWith(src, "http://") || StartsWith(src, "https://");
    libvlc_media_t* m = isUrl ? libvlc_media_new_location(vlc, src.c_str()) : libvlc_media_new_path(vlc, src.c_str());
    if (!m) { active = false; if (onError) onError("Couldn't open this track."); return; }
    libvlc_media_player_set_media(player, m);
    libvlc_media_release(m);
    if (libvlc_media_player_play(player) != 0) { active = false; if (onError) onError("VLC refused to play this track."); }
}

void AudioEngine::SetPaused(bool p)
{
    paused = p;
    lastVlcTime = -1;
    if (player) libvlc_media_player_set_pause(player, p ? 1 : 0);
}

void AudioEngine::Stop()
{
    generation++;
    active = false;
    hasPending = false;
    paused = false;
    if (player) libvlc_media_player_stop(player);
}

void AudioEngine::Seek(int64_t ms)
{
    if (!player) return;
    int64_t len = LengthMs();
    if (len > 0) ms = std::clamp<int64_t>(ms, 0, len - 250);
    libvlc_media_player_set_time(player, ms);
    // Report the new position right away, even before VLC has finished buffering there.
    seekTarget = ms;
    seekStamp = NowSeconds();
    lastVlcTime = -1;
}

void AudioEngine::SetVolume(float v)
{
    volume = std::clamp(v, 0.f, 1.f);
    if (player) libvlc_audio_set_volume(player, (int)std::lround(volume * 100));
}

int64_t AudioEngine::LengthMs()
{
    return player ? std::max<int64_t>(0, libvlc_media_player_get_length(player)) : 0;
}

int64_t AudioEngine::PositionMs()
{
    if (!player || !active) return 0;
    double now = NowSeconds();
    int64_t t = libvlc_media_player_get_time(player);

    if (seekTarget >= 0)
    {
        // Hold the requested position until VLC catches up (or gives up after 1.5 s).
        if ((t >= 0 && std::llabs(t - seekTarget) < 1500) || now - seekStamp > 1.5) seekTarget = -1;
        else return seekTarget;
    }
    if (t < 0) return 0;

    // libVLC updates its clock in steps; interpolate in between so the bar moves smoothly.
    bool playing = libvlc_media_player_is_playing(player) != 0;
    if (t != lastVlcTime) { lastVlcTime = t; lastVlcStamp = now; return t; }
    if (!playing || paused) return t;
    int64_t extra = (int64_t)((now - lastVlcStamp) * 1000.0);
    return t + std::min<int64_t>(extra, 1000);
}
