#include "spotify.h"
#include "http.h"
#include "tasks.h"
#include "util.h"

#include <nlohmann/json.hpp>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <wrl.h>
#include <WebView2.h>
#include <WebView2EnvironmentOptions.h>

#include <atomic>
#include <chrono>
#include <stdexcept>
#include <thread>

using json = nlohmann::json;
using Microsoft::WRL::Callback;

static const char* kRedirect = "http://127.0.0.1:5543/callback";
static const char* kScopes = "streaming user-read-email user-read-private user-read-playback-state user-modify-playback-state playlist-read-private";
static fs::path StorePath() { return RoamingDir() / L"spotify.bin"; }

static std::string JStr(const json& j, const char* k)
{
    auto it = j.find(k);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

// ====================================================================== WebPlayer
static const char* kPlayerHtml = R"HTML(<!doctype html><html><body>
<script>
var player = null, tokenCb = null;
function post(o) { window.chrome.webview.postMessage(JSON.stringify(o)); }
window.chrome.webview.addEventListener('message', function (e) {
  if (e.data && e.data.token && tokenCb) { tokenCb(e.data.token); tokenCb = null; }
});
window.onSpotifyWebPlaybackSDKReady = function () {
  player = new Spotify.Player({
    name: 'Opal', volume: 0.8,
    getOAuthToken: function (cb) { tokenCb = cb; post({ type: 'need_token' }); }
  });
  player.addListener('ready', function (d) { post({ type: 'ready', device: d.device_id }); });
  ['initialization_error', 'authentication_error', 'account_error', 'playback_error'].forEach(function (n) {
    player.addListener(n, function (e) { post({ type: 'error', msg: n + ': ' + e.message }); });
  });
  player.addListener('player_state_changed', function (s) {
    if (!s) return;
    post({ type: 'state', paused: s.paused, position: s.position, duration: s.duration, uri: s.track_window.current_track.uri });
  });
  player.connect();
};
</script>
<script src="https://sdk.scdn.co/spotify-player.js"></script>
</body></html>)HTML";

void WebPlayer::Start(HWND hwnd, Spotify* s)
{
    if (started) return;
    started = true;
    sp = s;
    parent = hwnd;
    fs::path site = LocalDir() / L"site";
    std::error_code ec;
    fs::create_directories(site, ec);
    WriteFileAtomic(site / L"player.html", kPlayerHtml);

    auto options = Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
    options->put_AdditionalBrowserArguments(L"--autoplay-policy=no-user-gesture-required");
    std::wstring dataDir = (LocalDir() / L"webview").wstring();
    std::wstring siteDir = site.wstring();

    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(nullptr, dataDir.c_str(), options.Get(),
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [this, hwnd, siteDir](HRESULT r, ICoreWebView2Environment* env) -> HRESULT {
                if (FAILED(r) || !env) { Fail("Microsoft Edge WebView2 isn't installed."); return S_OK; }
                env->CreateCoreWebView2Controller(hwnd, Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                    [this, siteDir](HRESULT r2, ICoreWebView2Controller* c) -> HRESULT {
                        if (FAILED(r2) || !c) { Fail("Couldn't start the Spotify player."); return S_OK; }
                        controller = c;
                        controller->AddRef();
                        controller->put_IsVisible(FALSE);
                        RECT zero{ 0, 0, 0, 0 };
                        controller->put_Bounds(zero);
                        controller->get_CoreWebView2(&webview);
                        ICoreWebView2_3* wv3 = nullptr;
                        if (SUCCEEDED(webview->QueryInterface(IID_PPV_ARGS(&wv3))))
                        {
                            wv3->SetVirtualHostNameToFolderMapping(L"glass.local", siteDir.c_str(), COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW);
                            wv3->Release();
                        }
                        EventRegistrationToken tok;
                        webview->add_WebMessageReceived(Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                            [this](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                                LPWSTR s = nullptr;
                                if (SUCCEEDED(args->TryGetWebMessageAsString(&s)) && s) { OnMessage(Narrow(s)); CoTaskMemFree(s); }
                                return S_OK;
                            }).Get(), &tok);
                        webview->Navigate(L"https://glass.local/player.html");
                        return S_OK;
                    }).Get());
                return S_OK;
            }).Get());
    if (FAILED(hr)) Fail("Microsoft Edge WebView2 isn't installed.");
}

void WebPlayer::Fail(const std::string& why)
{
    Log("Spotify web player: " + why);
    { std::lock_guard lock(m); error = why; }
    cv.notify_all();
}

void WebPlayer::OnMessage(const std::string& msg)  // UI thread
{
    auto j = json::parse(msg, nullptr, false);
    if (!j.is_object()) return;
    auto type = JStr(j, "type");
    if (type == "need_token")
    {
        Tasks::Run([this] {
            std::string token;
            try { token = sp->Token(); }
            catch (const std::exception& e) { Fail(e.what()); return; }
            Ui::Post([this, token] {
                if (webview) webview->PostWebMessageAsJson(Widen(json{ {"token", token} }.dump()).c_str());
            });
        });
    }
    else if (type == "ready")
    {
        { std::lock_guard lock(m); deviceId = JStr(j, "device"); error.clear(); }
        cv.notify_all();
    }
    else if (type == "error") Fail(JStr(j, "msg"));
    else if (type == "state")
    {
        std::lock_guard lock(m);
        last.playing = !j.value("paused", true);
        last.progressMs = (int)j.value("position", 0.0);
        last.durationMs = (int)j.value("duration", 0.0);
        last.uri = JStr(j, "uri");
        lastStamp = NowSeconds();
        hasState = true;
    }
}

std::string WebPlayer::WaitReady(int timeoutMs)
{
    if (!started) Ui::Post([this] { if (sp) Start(parent, sp); });
    std::unique_lock lock(m);
    cv.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] { return !deviceId.empty() || !error.empty(); });
    return deviceId;
}

void WebPlayer::Call(const std::string& js)
{
    Ui::Post([this, js] { if (webview) webview->ExecuteScript(Widen("player && player." + js).c_str(), nullptr); });
}

std::optional<SpotifyState> WebPlayer::Current()
{
    std::lock_guard lock(m);
    if (!hasState) return std::nullopt;
    SpotifyState s = last;
    if (s.playing) s.progressMs += (int)((NowSeconds() - lastStamp) * 1000);
    if (s.durationMs > 0) s.progressMs = std::min(s.progressMs, s.durationMs);
    return s;
}

void WebPlayer::ClearState()
{
    std::lock_guard lock(m);
    hasState = false;
}

void WebPlayer::Shutdown()
{
    if (webview) { webview->Release(); webview = nullptr; }
    if (controller) { controller->Close(); controller->Release(); controller = nullptr; }
}

// ====================================================================== Spotify
Spotify::Spotify()
{
    configId = EnvVar("SPOTIFY_CLIENT_ID");
    if (configId.empty())
        if (auto text = ReadFileText(ExeDir() / L"config.json"))
        {
            auto j = json::parse(*text, nullptr, false);
            if (j.is_object()) configId = Trim(JStr(j, "SPOTIFY_CLIENT_ID"));
        }
}

void Spotify::SetClientIdOverride(const std::string& id) { std::lock_guard lock(m); overrideId = Trim(id); }
std::string Spotify::ClientId() const { std::lock_guard lock(m); return overrideId.empty() ? configId : overrideId; }
bool Spotify::Enabled() const { return !ClientId().empty(); }

bool Spotify::SignedIn() const
{
    std::error_code ec;
    std::lock_guard lock(m);
    return !refresh.empty() || fs::exists(StorePath(), ec);
}

void Spotify::SignOut()
{
    std::lock_guard tl(tokenMutex);
    std::lock_guard lock(m);
    access.clear();
    refresh.clear();
    expires = 0;
    std::error_code ec;
    fs::remove(StorePath(), ec);
}

static std::string Form(std::initializer_list<std::pair<const char*, std::string>> kv)
{
    std::string r;
    for (auto& [k, v] : kv) r += (r.empty() ? "" : "&") + std::string(k) + "=" + UrlEncode(v);
    return r;
}

void Spotify::Exchange(const std::string& form)
{
    auto r = HttpRequest("POST", "https://accounts.spotify.com/api/token", form, { "Content-Type: application/x-www-form-urlencoded" });
    if (!r.ok()) throw std::runtime_error("Spotify sign-in failed.");
    auto j = json::parse(r.body);
    std::lock_guard lock(m);
    access = JStr(j, "access_token");
    expires = NowSeconds() + j.value("expires_in", 3600) - 60;
    auto rt = JStr(j, "refresh_token");
    if (!rt.empty())
    {
        refresh = rt;
        WriteFileAtomic(StorePath(), Protect(rt));
    }
}

std::string Spotify::Token()
{
    std::lock_guard tl(tokenMutex);
    {
        std::lock_guard lock(m);
        if (!access.empty() && NowSeconds() < expires) return access;
        if (refresh.empty())
            if (auto blob = ReadFileText(StorePath()))
                if (auto plain = Unprotect(*blob)) refresh = *plain;
    }
    auto id = ClientId();
    if (id.empty()) throw std::runtime_error("Spotify needs a Client ID (see Settings).");
    std::string rt;
    { std::lock_guard lock(m); rt = refresh; }
    if (!rt.empty())
    {
        try { Exchange(Form({ {"grant_type", "refresh_token"}, {"refresh_token", rt}, {"client_id", id} })); std::lock_guard lock(m); return access; }
        catch (...) { std::lock_guard lock(m); refresh.clear(); }
    }
    Login();
    std::lock_guard lock(m);
    return access;
}

// PKCE sign-in: open the browser, catch the redirect on a tiny loopback server.
void Spotify::Login()
{
    auto verifier = Base64Url(RandomBytes(64));
    auto challenge = Base64Url(Sha256(verifier));
    auto state = Base64Url(RandomBytes(16));
    auto id = ClientId();

    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(5543);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    BOOL reuse = TRUE;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, (const char*)&reuse, sizeof reuse);
    if (srv == INVALID_SOCKET || bind(srv, (sockaddr*)&addr, sizeof addr) != 0 || listen(srv, 4) != 0)
    {
        closesocket(srv);
        throw std::runtime_error("Port 5543 is busy, so Spotify sign-in can't finish. Close the other app using it and retry.");
    }

    OpenInShell("https://accounts.spotify.com/authorize?client_id=" + id + "&response_type=code&redirect_uri=" + UrlEncode(kRedirect) +
                "&scope=" + UrlEncode(kScopes) + "&code_challenge_method=S256&code_challenge=" + challenge + "&state=" + state);

    std::string code, gotState;
    double deadline = NowSeconds() + 180;
    while (NowSeconds() < deadline && code.empty())
    {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(srv, &fds);
        timeval tv{ 1, 0 };
        if (select(0, &fds, nullptr, nullptr, &tv) <= 0) continue;
        SOCKET c = accept(srv, nullptr, nullptr);
        if (c == INVALID_SOCKET) continue;
        char buf[8192];
        int n = recv(c, buf, sizeof buf - 1, 0);
        std::string req(buf, n > 0 ? n : 0);
        // "GET /callback?code=...&state=... HTTP/1.1"
        bool isCallback = req.rfind("GET /callback?", 0) == 0;
        if (isCallback)
        {
            auto q = req.substr(14, req.find(' ', 14) - 14);
            size_t pos = 0;
            while (pos < q.size())
            {
                size_t amp = q.find('&', pos);
                if (amp == std::string::npos) amp = q.size();
                auto kv = q.substr(pos, amp - pos);
                auto eq = kv.find('=');
                if (eq != std::string::npos)
                {
                    auto k = kv.substr(0, eq), v = UrlDecode(kv.substr(eq + 1));
                    if (k == "code") code = v;
                    else if (k == "state") gotState = v;
                }
                pos = amp + 1;
            }
            if (code.empty()) code = "-";  // denied: stop waiting
        }
        std::string page = isCallback
            ? "<body style='font-family:Segoe UI;background:#111;color:#fff;text-align:center;padding-top:20vh'><h2>Spotify connected</h2><p>You can close this tab and go back to Opal.</p>"
            : "";
        std::string resp = std::string(isCallback ? "HTTP/1.1 200 OK" : "HTTP/1.1 404 Not Found") +
                           "\r\nContent-Type: text/html; charset=utf-8\r\nConnection: close\r\nContent-Length: " + std::to_string(page.size()) + "\r\n\r\n" + page;
        send(c, resp.data(), (int)resp.size(), 0);
        closesocket(c);
    }
    closesocket(srv);
    if (code.empty() || code == "-" || gotState != state) throw std::runtime_error("Spotify sign-in was cancelled.");
    Exchange(Form({ {"grant_type", "authorization_code"}, {"code", code}, {"redirect_uri", kRedirect}, {"client_id", id}, {"code_verifier", verifier} }));
}

Spotify::Resp Spotify::Send(const std::string& method, const std::string& path, const std::string& body)
{
    std::vector<std::string> headers = { "Authorization: Bearer " + Token() };
    if (method != "GET") headers.push_back("Content-Type: application/json");
    auto r = HttpRequest(method, "https://api.spotify.com/v1" + path, body, headers);
    if (!r.error.empty()) throw std::runtime_error(r.error);
    return { r.status, std::move(r.body) };
}

static Track ToTrack(const json& t)
{
    Track tr;
    tr.id = JStr(t, "id");
    tr.title = JStr(t, "name");
    if (t.contains("artists") && !t["artists"].empty()) tr.artist = JStr(t["artists"][0], "name");
    if (t.contains("album") && t["album"].contains("images") && !t["album"]["images"].empty()) tr.art = JStr(t["album"]["images"][0], "url");
    tr.source = "Spotify";
    tr.openUri = JStr(t, "uri");
    tr.durationMs = t.value("duration_ms", 0);
    return tr;
}

std::vector<Track> Spotify::Search(const std::string& q)
{
    if (!Enabled()) throw std::runtime_error("Spotify needs a free Client ID. Add it in Settings.");
    auto r = Send("GET", "/search?type=track&limit=30&q=" + UrlEncode(q));
    if (r.status != 200) throw std::runtime_error("Spotify search failed (" + std::to_string(r.status) + ")");
    std::vector<Track> list;
    for (auto& t : json::parse(r.body)["tracks"]["items"]) list.push_back(ToTrack(t));
    return list;
}

std::string Spotify::Resolve(const Track&) { throw std::runtime_error("Spotify tracks play through Spotify Connect."); }

// Public embed page (open.spotify.com/embed/playlist/<id>): the track list is in the page's __NEXT_DATA__ JSON.
// Spotify restricts the Web API for apps in development mode; this works for any public playlist (first 100 songs).
static std::vector<Track> EmbedPlaylist(const std::string& id, std::string* name)
{
    auto r = HttpGet("https://open.spotify.com/embed/playlist/" + id, { std::string("User-Agent: ") + kBrowserUserAgent }, 20000);
    if (!r.ok()) throw std::runtime_error("Couldn't open that Spotify playlist (" + std::to_string(r.status) + ").");
    const std::string tag = R"(<script id="__NEXT_DATA__" type="application/json">)";
    size_t a = r.body.find(tag), b = a == std::string::npos ? a : r.body.find("</script>", a);
    if (b == std::string::npos) throw std::runtime_error("Spotify changed its playlist page; this link can't be read.");
    a += tag.size();
    auto j = json::parse(r.body.substr(a, b - a));
    const json& ent = j["props"]["pageProps"]["state"]["data"]["entity"];
    // Emoji variation selectors (U+FE0F) have no glyph in our fonts and would show as "?"
    if (name) *name = ReplaceAll(JStr(ent, "name"), "\xEF\xB8\x8F", "");
    std::string cover;
    if (ent.contains("coverArt") && ent["coverArt"].contains("sources") && !ent["coverArt"]["sources"].empty())
        cover = JStr(ent["coverArt"]["sources"][0], "url");

    std::vector<Track> list;
    for (auto& t : ent.value("trackList", json::array()))
    {
        std::string uri = JStr(t, "uri");
        if (uri.rfind("spotify:track:", 0) != 0) continue;
        Track tr;
        tr.id = uri.substr(14);
        tr.title = ReplaceAll(JStr(t, "title"), "\xEF\xB8\x8F", "");
        tr.artist = JStr(t, "subtitle");
        tr.source = "Spotify";
        tr.openUri = uri;
        tr.durationMs = t.value("duration", 0);
        tr.art = cover;
        list.push_back(std::move(tr));
    }

    // Each song's own cover from the public oEmbed endpoint, a few at a time (falls back to the playlist cover).
    std::atomic<size_t> nextIndex{ 0 };
    std::vector<std::thread> workers;
    for (int w = 0; w < 6; w++)
        workers.emplace_back([&] {
            for (size_t i; (i = nextIndex++) < list.size();)
            {
                auto o = HttpGet("https://open.spotify.com/oembed?url=" + UrlEncode("https://open.spotify.com/track/" + list[i].id), {}, 8000);
                if (!o.ok()) continue;
                auto oj = json::parse(o.body, nullptr, false);
                if (oj.is_object() && oj.contains("thumbnail_url") && oj["thumbnail_url"].is_string()) list[i].art = oj["thumbnail_url"].get<std::string>();
            }
        });
    for (auto& t : workers) t.join();
    return list;
}

std::vector<Track> Spotify::Playlist(const std::string& id, std::string* name)
{
    if (Enabled() && SignedIn())
    {
        std::vector<Track> list;
        std::string next = "/playlists/" + id + "/tracks?limit=100";
        int status = 200;
        while (!next.empty() && list.size() < 500)
        {
            auto r = Send("GET", next);
            if (r.status != 200) { status = r.status; break; }
            auto j = json::parse(r.body);
            for (auto& it : j["items"])
                if (it.contains("track") && it["track"].is_object()) try { list.push_back(ToTrack(it["track"])); } catch (...) {}
            next = j.contains("next") && j["next"].is_string() ? ReplaceAll(j["next"].get<std::string>(), "https://api.spotify.com/v1", "") : "";
        }
        if (status == 200 && !list.empty())
        {
            if (name)
                if (auto meta = Send("GET", "/playlists/" + id + "?fields=name"); meta.status == 200)
                    *name = JStr(json::parse(meta.body), "name");
            return list;
        }
        Log("Spotify API playlist read failed (" + std::to_string(status) + "), using the public page");
    }
    return EmbedPlaylist(id, name);
}

std::optional<Spotify::Profile> Spotify::GetProfile()
{
    if (!SignedIn()) return std::nullopt;
    auto r = Send("GET", "/me");
    if (r.status != 200) return std::nullopt;
    auto j = json::parse(r.body);
    Profile p;
    p.name = JStr(j, "display_name");
    if (p.name.empty()) p.name = JStr(j, "id");
    p.plan = JStr(j, "product");
    p.country = JStr(j, "country");
    if (j.contains("images") && j["images"].is_array() && !j["images"].empty()) p.image = JStr(j["images"][0], "url");
    return p;
}

std::pair<std::string, std::string> Spotify::PickDevice()
{
    bool launched = false;
    for (int attempt = 0; attempt < 9; attempt++)
    {
        auto r = Send("GET", "/me/player/devices");
        if (r.status != 200) throw std::runtime_error("Spotify error (" + std::to_string(r.status) + ")");
        auto devs = json::parse(r.body)["devices"];
        auto isPc = [](const json& d) { return JStr(d, "type") == "Computer" && !d.value("is_restricted", false); };
        const json* pick = nullptr;
        for (auto& d : devs) if (isPc(d) && d.value("is_active", false)) { pick = &d; break; }
        if (!pick) for (auto& d : devs) if (isPc(d)) { pick = &d; break; }
        if (!pick && autoLaunch && attempt < 6)
        {
            if (!launched) { launched = true; OpenInShell("spotify:"); }
            std::this_thread::sleep_for(std::chrono::milliseconds(1000));
            continue;
        }
        if (!pick) for (auto& d : devs) if (d.value("is_active", false)) { pick = &d; break; }
        if (!pick && !devs.empty()) pick = &devs[0];
        if (pick) return { JStr(*pick, "id"), JStr(*pick, "name") };
        if (!autoLaunch) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1000));
    }
    throw std::runtime_error("No Spotify device found. Open the Spotify app on this PC, then try again.");
}

std::string Spotify::Play(const std::string& uri)
{
    json body = { {"uris", json::array({ uri })} };
    // 1) Preferred: play inside Opal itself.
    auto dev = web.WaitReady(12000);
    if (!dev.empty())
    {
        web.ClearState();
        for (int i = 0; i < 3; i++)
        {
            auto r = Send("PUT", "/me/player/play?device_id=" + dev, body.dump());
            if (r.status == 403) throw std::runtime_error("Spotify Premium is required for playback.");
            if (r.status >= 200 && r.status < 300) { std::lock_guard lock(m); deviceId = dev; useWeb = true; return "Opal"; }
            if (r.status != 404) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(600));
        }
    }
    { std::lock_guard lock(m); useWeb = false; }

    // 2) Fallback: remote-control the Spotify app.
    for (int attempt = 0; attempt < 3; attempt++)
    {
        auto [id, name] = PickDevice();
        { std::lock_guard lock(m); deviceId = id; }
        Send("PUT", "/me/player", json{ {"device_ids", json::array({ id })}, {"play", false} }.dump());
        std::this_thread::sleep_for(std::chrono::milliseconds(attempt == 0 ? 400 : 1200));
        auto r = Send("PUT", "/me/player/play?device_id=" + id, body.dump());
        if (r.status == 403) throw std::runtime_error("Spotify Premium is required for playback.");
        if (r.status >= 200 && r.status < 300) return name;
        std::this_thread::sleep_for(std::chrono::milliseconds(800));
    }
    throw std::runtime_error("Couldn't start playback. Check that your Spotify Premium is active, then try again.");
}

void Spotify::Command(std::string path, bool quiet)
{
    std::string dev;
    { std::lock_guard lock(m); dev = deviceId; }
    if (!dev.empty()) path += (path.find('?') != std::string::npos ? "&" : "?") + std::string("device_id=") + dev;
    auto r = Send("PUT", path);
    if ((r.status < 200 || r.status >= 300) && r.status != 403 && !quiet)
        throw std::runtime_error("Spotify error (" + std::to_string(r.status) + ")");
}

void Spotify::Pause() { if (useWeb) web.Call("pause()"); else Command("/me/player/pause", true); }
void Spotify::Resume() { if (useWeb) web.Call("resume()"); else Command("/me/player/play"); }
void Spotify::Seek(int ms) { if (useWeb) web.Call("seek(" + std::to_string(ms) + ")"); else Command("/me/player/seek?position_ms=" + std::to_string(ms)); }

void Spotify::Volume(int pct)
{
    if (useWeb)
    {
        char buf[32];
        snprintf(buf, sizeof buf, "setVolume(%.2f)", pct / 100.0);
        web.Call(buf);
    }
    else Command("/me/player/volume?volume_percent=" + std::to_string(pct), true);
}

std::optional<SpotifyState> Spotify::State()
{
    if (useWeb) return web.Current();
    auto r = Send("GET", "/me/player");
    if (r.status != 200) return std::nullopt;
    auto j = json::parse(r.body);
    if (!j.contains("item") || !j["item"].is_object()) return std::nullopt;
    SpotifyState s;
    s.playing = j.value("is_playing", false);
    s.progressMs = j.value("progress_ms", 0);
    s.durationMs = j["item"].value("duration_ms", 0);
    s.uri = JStr(j["item"], "uri");
    return s;
}
