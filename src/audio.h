#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

struct libvlc_instance_t;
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
    libvlc_instance_t* vlc = nullptr;
    libvlc_media_player_t* player = nullptr;
    std::string pending;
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
