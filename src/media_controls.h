#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

struct Track;
typedef struct HWND__* HWND;

// Windows media overlay + hardware media keys (System Media Transport Controls).
// Commands arrive on the UI thread.
class MediaControls
{
public:
    enum class Command { Play, Pause, Next, Previous, Stop };

    MediaControls();
    ~MediaControls();
    void Init(HWND hwnd);
    void SetTrack(const Track& t);
    void SetPlaying(bool playing);
    void SetTimeline(int64_t positionMs, int64_t lengthMs);
    void Clear();

    std::function<void(Command)> onCommand;
    std::function<void(int64_t)> onSeek;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
