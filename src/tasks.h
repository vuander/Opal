#pragma once
#include <functional>

// Background work. Two separate pools so a burst of cover-art downloads can never
// delay starting a song or a search (one of the causes of the old "lag" when switching tracks).
namespace Tasks
{
    void Init();
    void Shutdown();
    void Run(std::function<void()> job);       // playback, search, network commands
    void RunImage(std::function<void()> job);  // cover art downloads / decoding
    void RunPrefetch(std::function<void()> job);  // resolving links ahead of time: never delays a click
}

// Work that must happen on the UI thread (ImGui state, libVLC control, WebView2).
namespace Ui
{
    void Post(std::function<void()> fn);  // callable from any thread
    void Drain();                         // UI thread, once per frame
}
