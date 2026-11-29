#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct libvlc_instance_t;

// Sound effects, done by libVLC's audio filters (not applied to Spotify playback).
struct AudioFx
{
    int eqPreset = 0;            // 0 = none, else libVLC preset index + 1
    float bass = 0, treble = 0;  // dB, -12..12
    bool surround = false;       // stereo widening ("3D")
    float surroundAmount = 0.5f; // 0..1
    int room = 0;                // 0 off, 1 small room, 2 concert hall
    bool leveling = false;       // keep songs at a similar loudness
    bool night = false;          // soften loud peaks

    bool operator==(const AudioFx&) const = default;
    static std::vector<std::string> PresetNames();  // libVLC's equalizer presets
};
struct libvlc_media_player_t;

// libVLC player. All methods are UI-thread only. libVLC itself starts on a worker thread
// (it can take a moment the first time) and anything asked before it is ready is replayed.
class AudioEngine
{
public:
    void Init();
    void Shutdown();

    void Play(const std::string& urlOrPath);   // streams URLs directly, no full download first
    void SetPaused(bool paused);
    void Stop();
    void Seek(int64_t ms);                      // one seek, applied instantly to the reported position
    void SetVolume(float v01);
    void SetEffects(const AudioFx& fx);        // applied live, without interrupting playback

    int64_t PositionMs();                       // smooth (interpolated between libVLC updates)
    int64_t LengthMs();
    bool Ready() const { return player != nullptr; }
    bool Paused() const { return paused; }
    bool Active() const { return active; }      // a track is loaded and has not ended

    std::function<void()> onEnded;
    std::function<void(const std::string&)> onError;
    std::function<void()> onStarted;            // first audio is playing

private:
    void Attach();
    void ApplyEffects();
    AudioFx fx;
    std::string appliedChain;                  // audio-filter currently set on libVLC
    libvlc_instance_t* vlc = nullptr;
    libvlc_media_player_t* player = nullptr;
    std::string pending;
    std::string current;                       // source of the loaded track
    bool hasPending = false;
    bool paused = false;
    bool active = false;
    float volume = 0.8f;

    // position smoothing
    int64_t lastVlcTime = -1;
    double lastVlcStamp = 0;
    int64_t seekTarget = -1;
    double seekStamp = 0;
    std::atomic<unsigned> generation{ 0 };  // read from libVLC event threads
};
