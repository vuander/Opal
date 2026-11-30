#pragma once
#include <string>

typedef struct HWND__* HWND;

// Built-in updates from the project's GitHub releases.
// Check -> Download (zip, verified against GitHub's SHA-256) -> Install: a small script waits for Opal
// to close, copies the new files over the old ones and starts Opal again. User data lives in AppData.
namespace Updater
{
    enum class State { Idle, Checking, UpToDate, Available, Downloading, Ready, Failed };

    struct Release
    {
        std::string version;   // "1.0.7"
        std::string notes;     // release text, Markdown stripped
        std::string pageUrl;   // release page on GitHub
    };

    const char* CurrentVersion();
    void Check(bool manual);      // async; manual checks report "up to date" too
    void Download();              // async, after Check found something
    bool Install(HWND window);    // starts the copy script and asks the window to close; false if it can't
    bool CanInstallHere();        // the app folder is writable (not e.g. Program Files)

    State GetState();
    Release GetRelease();
    float Progress();             // 0..1 while downloading
    std::string Error();
    double LastCheck();           // NowSeconds() of the last finished check, 0 if none
}
