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
#include <cstdio>
#include <mutex>
#include <utility>
#include <vector>

namespace
{
// Last libVLC errors, written to glass.log when a track fails (libVLC's own error strings say why).
std::mutex g_vlcLogMutex;
std::vector<std::string> g_vlcErrors;

void OnVlcLog(void*, int level, const libvlc_log_t*, const char* fmt, va_list args)
{
    if (level < LIBVLC_ERROR) return;
    char buf[512];
    vsnprintf(buf, sizeof buf, fmt, args);
    std::lock_guard lock(g_vlcLogMutex);
    g_vlcErrors.push_back(buf);
    if (g_vlcErrors.size() > 12) g_vlcErrors.erase(g_vlcErrors.begin());
}

void FlushVlcErrors()
{
    std::lock_guard lock(g_vlcLogMutex);
    for (auto& e : g_vlcErrors) Log("  vlc: " + e);
    g_vlcErrors.clear();
}

// ---------------------------------------------------------------- sound effects
// libVLC 3 has no public API for audio filters other than the equalizer (and that one replaces the whole
// filter chain), so the chain is set through libvlccore's variable API, the way VLC's own UI does it:
// on the media player and on its audio output, whose filters then restart (or update in place for
// parameter changes) without interrupting playback.
namespace Core
{
union Value { int64_t i; float f; const char* s; void* p; };
static_assert(sizeof(Value) == 8);
const int kString = 0x40, kFloat = 0x50;

int (*SetChecked)(void*, const char*, int, Value) = nullptr;
int (*Create)(void*, const char*, int) = nullptr;
int (*Type)(void*, const char*) = nullptr;
void* (*ListChildren)(void*) = nullptr;
void (*ListRelease)(void*) = nullptr;

bool Load()
{
    static bool ok = [] {
        HMODULE m = GetModuleHandleW(L"libvlccore.dll");
        if (!m) return false;
        SetChecked = (decltype(SetChecked))GetProcAddress(m, "var_SetChecked");
        Create = (decltype(Create))GetProcAddress(m, "var_Create");
        Type = (decltype(Type))GetProcAddress(m, "var_Type");
        ListChildren = (decltype(ListChildren))GetProcAddress(m, "vlc_list_children");
        ListRelease = (decltype(ListRelease))GetProcAddress(m, "vlc_list_release");
        return SetChecked && Create && Type && ListChildren && ListRelease;
    }();
    return ok;
}

void SetString(void* obj, const char* name, const std::string& v)
{
    Create(obj, name, kString);
    Value val{};
    val.s = v.c_str();
    SetChecked(obj, name, kString, val);
}

void SetFloat(void* obj, const char* name, float v)
{
    Create(obj, name, kFloat);
    Value val{};
    val.f = v;
    SetChecked(obj, name, kFloat, val);
}

// Calls f on the player's audio output (a child object that has an "audio-filter" variable).
template <class F> void WithAudioOutput(void* player, F&& f)
{
    struct List { int type; int count; Value* values; };
    auto* list = (List*)ListChildren(player);
    if (!list) return;
    for (int i = 0; i < list->count; i++)
        if (void* o = list->values[i].p; o && Type(o, "audio-filter")) { f(o); break; }
    ListRelease(list);
}
}

struct FxPlan
{
    std::string chain;  // audio-filter, e.g. "equalizer:stereo_widen"
    std::string bands;
    float preamp = 12.f;
    std::vector<std::pair<const char*, float>> params;
};

std::string Num(float v)
{
    char b[32];
    snprintf(b, sizeof b, "%.2f", v);
    return b;
}

FxPlan Plan(const AudioFx& fx)
{
    FxPlan p;
    auto add = [&](const char* f) { if (!p.chain.empty()) p.chain += ':'; p.chain += f; };

    if (fx.eqPreset > 0 || fx.bass != 0 || fx.treble != 0)
    {
        // VLC's equalizer scales its input by 1/4 (-12 dB) and the preamp makes up for it: 12 = unity.
        float bands[10] = {}, preamp = 12.f;
        if (fx.eqPreset > 0)
            if (libvlc_equalizer_t* eq = libvlc_audio_equalizer_new_from_preset(fx.eqPreset - 1))
            {
                preamp = libvlc_audio_equalizer_get_preamp(eq);
                for (unsigned i = 0; i < 10; i++) bands[i] = libvlc_audio_equalizer_get_amp_at_index(eq, i);
                libvlc_audio_equalizer_release(eq);
            }
        // bands: 60, 170, 310, 600 Hz, 1, 3, 6, 12, 14, 16 kHz
        static const float bassW[10] = { 1.f, 0.8f, 0.45f, 0.15f, 0, 0, 0, 0, 0, 0 };
        static const float trebW[10] = { 0, 0, 0, 0, 0, 0.15f, 0.45f, 0.8f, 0.95f, 1.f };
        float peak = 0;
        for (int i = 0; i < 10; i++)
        {
            bands[i] = std::clamp(bands[i] + fx.bass * bassW[i] + fx.treble * trebW[i], -20.f, 20.f);
            peak = std::max(peak, bands[i]);
            p.bands += (i ? " " : "") + Num(bands[i]);
        }
        p.preamp = std::clamp(preamp - peak * 0.5f, -20.f, 20.f);  // headroom so boosts don't clip
        add("equalizer");
    }
    if (fx.night)
    {
        add("compressor");
        p.params.insert(p.params.end(), { { "compressor-threshold", -20.f }, { "compressor-ratio", 4.f }, { "compressor-knee", 6.f },
                                          { "compressor-attack", 15.f }, { "compressor-release", 180.f }, { "compressor-makeup-gain", 8.f } });
    }
    if (fx.surround)
    {
        float a = std::clamp(fx.surroundAmount, 0.f, 1.f);
        add("stereo_widen");
        p.params.insert(p.params.end(), { { "stereowiden-delay", 8 + 12 * a }, { "stereowiden-feedback", 0.05f + 0.3f * a },
                                          { "stereowiden-crossfeed", 0.1f + 0.4f * a }, { "stereowiden-dry-mix", 0.95f - 0.25f * a } });
    }
    if (fx.room > 0)
    {
        bool hall = fx.room == 2;
        add("spatializer");
        p.params.insert(p.params.end(), { { "spatializer-roomsize", hall ? 0.85f : 0.35f }, { "spatializer-damp", hall ? 0.35f : 0.6f },
                                          { "spatializer-wet", hall ? 0.28f : 0.16f }, { "spatializer-dry", hall ? 0.8f : 0.9f },
                                          { "spatializer-width", 1.f } });
    }
    if (fx.leveling)
    {
        add("normvol");
        p.params.push_back({ "norm-max-level", 1.6f });
    }
    return p;
}

libvlc_instance_t* CreateInstance()
{
    const char* args[] = {
        "--no-video", "--quiet", "--no-stats", "--no-sub-autodetect-file", "--no-lua",
        "--no-media-library", "--no-osd", "--no-snapshot-preview", "--no-spu",
        "--network-caching=300",  // starts fast, still smooth on normal connections (--http-reconnect covers hiccups)
        "--file-caching=150",
        "--http-reconnect",
    };
    libvlc_instance_t* inst = libvlc_new((int)std::size(args), args);
    if (!inst)
    {
        const char* e = libvlc_errmsg();
        Log(std::string("libVLC failed to start: ") + (e ? e : "unknown"));
        return nullptr;
    }
    libvlc_set_user_agent(inst, "Opal", kBrowserUserAgent);
    libvlc_log_set(inst, OnVlcLog, nullptr);
    return inst;
}
}

std::vector<std::string> AudioFx::PresetNames()
{
    std::vector<std::string> names;
    for (unsigned i = 0, n = libvlc_audio_equalizer_get_preset_count(); i < n; i++)
        if (const char* s = libvlc_audio_equalizer_get_preset_name(i)) names.push_back(s);
    return names;
}

void AudioEngine::Init()
{
    Tasks::Run([this] {
        libvlc_instance_t* inst = CreateInstance();
        if (!inst)
        {
            Ui::Post([this] { if (onError) onError("The audio engine (VLC) failed to start."); });
            return;
        }
        libvlc_media_player_t* mp = libvlc_media_player_new(inst);
        LogMemory("libVLC ready");
        Ui::Post([this, inst, mp] {
            vlc = inst;
            player = mp;
            Attach();
            libvlc_audio_set_volume(player, (int)std::lround(volume * 100));
            ApplyEffects();
            if (hasPending) { hasPending = false; Play(pending); }
        });
    });
}

void AudioEngine::SetEffects(const AudioFx& f)
{
    fx = f;
    ApplyEffects();
}

void AudioEngine::ApplyEffects()
{
    if (!player || !Core::Load()) return;
    FxPlan p = Plan(fx);
    // Parameters first (filters that are already running pick them up in place), then the chain itself.
    auto apply = [&](void* obj, bool chainChanged) {
        if (!p.bands.empty())
        {
            Core::SetString(obj, "equalizer-bands", p.bands);
            Core::SetFloat(obj, "equalizer-preamp", p.preamp);
        }
        for (auto& [name, v] : p.params) Core::SetFloat(obj, name, v);
        if (chainChanged) Core::SetString(obj, "audio-filter", p.chain);
    };
    bool changed = p.chain != appliedChain;
    apply(player, changed);  // inherited by an audio output created later
    Core::WithAudioOutput(player, [&](void* aout) { apply(aout, changed); });
    if (changed) Log("Sound effects: " + (p.chain.empty() ? std::string("none") : p.chain));
    appliedChain = p.chain;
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
        Ui::Post([a, gen] {
            if (gen != a->generation || !a->active) return;
            a->active = false;
            Log("libVLC couldn't play: " + a->current.substr(0, 160));
            FlushVlcErrors();
            if (a->onError) a->onError("Couldn't play this track.");
        });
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
    current = src;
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
    current.clear();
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
