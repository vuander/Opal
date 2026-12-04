#pragma once
#include "providers.h"

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <string>

typedef struct HWND__* HWND;
struct ICoreWebView2;
struct ICoreWebView2Controller;
class Spotify;

struct SpotifyState
{
    bool playing = false;
    int progressMs = 0, durationMs = 0;
    std::string uri;
};

// Spotify's Web Playback SDK running in a hidden WebView2, so Opal is its own Spotify
// device ("Opal") and no Spotify app is needed. Needs Spotify Premium.
class WebPlayer
{
public:
    void Start(HWND parent, Spotify* sp);         // UI thread
    std::string WaitReady(int timeoutMs);         // worker thread; device id or "" on failure
    void Call(const std::string& js);             // any thread
    std::optional<SpotifyState> Current();        // any thread, interpolated
    void ClearState();
    void Shutdown();
    HWND parent = nullptr;

private:
    void OnMessage(const std::string& msg);
    void Fail(const std::string& why);
    Spotify* sp = nullptr;
    ICoreWebView2Controller* controller = nullptr;
    ICoreWebView2* webview = nullptr;
    bool started = false;

    std::mutex m;
    std::condition_variable cv;
    std::string deviceId, error;
    bool hasState = false;
    SpotifyState last;
    double lastStamp = 0;
};

class Spotify : public Provider
{
public:
    Spotify();
    const char* Name() const override { return "Spotify"; }
    bool Enabled() const override;
    std::vector<Track> Search(const std::string& q) override;
    std::string Resolve(const Track&) override;  // not streamable through VLC: see Play()

    void SetClientIdOverride(const std::string& id);
    std::string ClientId() const;
    bool SignedIn() const;
    void SignOut();
    std::string Token();  // blocking; may open the browser to sign in

    struct Profile { std::string name, plan, country, image; };
    std::optional<Profile> GetProfile();
    // Tries the Web API, then Spotify's public embed page (works for any public playlist, no sign-in).
    std::vector<Track> Playlist(const std::string& id, std::string* name = nullptr);

    // playback (blocking, worker thread)
    std::string Play(const std::string& uri);  // returns the device name
    void Pause();
    void Resume();
    void Seek(int ms);
    void Volume(int percent);
    std::optional<SpotifyState> State();

    WebPlayer web;
    bool autoLaunch = true;

private:
    struct Resp { int status; std::string body; };
    Resp Send(const std::string& method, const std::string& path, const std::string& jsonBody = {});
    void Exchange(const std::string& form);
    void Login();
    void Command(std::string path, bool quiet = false);
    std::pair<std::string, std::string> PickDevice();

    mutable std::mutex m;
    std::recursive_mutex tokenMutex;
    std::string configId, overrideId;
    std::string access, refresh;
    double expires = 0;
    std::string deviceId;
    std::atomic<bool> useWeb{ false };
};
