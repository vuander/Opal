#include "media_controls.h"
#include "providers.h"
#include "tasks.h"
#include "util.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <systemmediatransportcontrolsinterop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.h>
#include <winrt/Windows.Storage.Streams.h>

using namespace winrt;
using namespace winrt::Windows::Media;

struct MediaControls::Impl
{
    SystemMediaTransportControls smtc{ nullptr };
};

MediaControls::MediaControls() : impl(std::make_unique<Impl>()) {}
MediaControls::~MediaControls() = default;

void MediaControls::Init(HWND hwnd)
{
    try
    {
        auto interop = get_activation_factory<SystemMediaTransportControls, ISystemMediaTransportControlsInterop>();
        SystemMediaTransportControls smtc{ nullptr };
        check_hresult(interop->GetForWindow(hwnd, guid_of<SystemMediaTransportControls>(), put_abi(smtc)));
        smtc.IsEnabled(true);
        smtc.IsPlayEnabled(true);
        smtc.IsPauseEnabled(true);
        smtc.IsNextEnabled(true);
        smtc.IsPreviousEnabled(true);
        smtc.IsStopEnabled(true);
        smtc.PlaybackStatus(MediaPlaybackStatus::Closed);

        // Raised on a background thread: hop to the UI thread.
        smtc.ButtonPressed([this](auto&&, SystemMediaTransportControlsButtonPressedEventArgs const& args) {
            Command c;
            switch (args.Button())
            {
            case SystemMediaTransportControlsButton::Play: c = Command::Play; break;
            case SystemMediaTransportControlsButton::Pause: c = Command::Pause; break;
            case SystemMediaTransportControlsButton::Next: c = Command::Next; break;
            case SystemMediaTransportControlsButton::Previous: c = Command::Previous; break;
            case SystemMediaTransportControlsButton::Stop: c = Command::Stop; break;
            default: return;
            }
            Ui::Post([this, c] { if (onCommand) onCommand(c); });
        });
        smtc.PlaybackPositionChangeRequested([this](auto&&, PlaybackPositionChangeRequestedEventArgs const& args) {
            int64_t ms = std::chrono::duration_cast<std::chrono::milliseconds>(args.RequestedPlaybackPosition()).count();
            Ui::Post([this, ms] { if (onSeek) onSeek(ms); });
        });
        impl->smtc = smtc;
    }
    catch (const hresult_error& e)
    {
        Log("Media controls unavailable: " + to_string(e.message()));
    }
}

void MediaControls::SetTrack(const Track& t)
{
    if (!impl->smtc) return;
    try
    {
        auto up = impl->smtc.DisplayUpdater();
        up.ClearAll();
        up.Type(MediaPlaybackType::Music);
        up.MusicProperties().Title(to_hstring(t.title));
        up.MusicProperties().Artist(to_hstring(t.artist));
        if (StartsWith(t.art, "http"))
            up.Thumbnail(Windows::Storage::Streams::RandomAccessStreamReference::CreateFromUri(Windows::Foundation::Uri(to_hstring(t.art))));
        up.Update();
    }
    catch (const hresult_error& e) { Log("SMTC SetTrack: " + to_string(e.message())); }
}

void MediaControls::SetPlaying(bool playing)
{
    if (!impl->smtc) return;
    try { impl->smtc.PlaybackStatus(playing ? MediaPlaybackStatus::Playing : MediaPlaybackStatus::Paused); }
    catch (...) {}
}

void MediaControls::SetTimeline(int64_t pos, int64_t len)
{
    if (!impl->smtc || len <= 0) return;
    try
    {
        using ms = std::chrono::milliseconds;
        SystemMediaTransportControlsTimelineProperties tl;
        tl.StartTime(ms(0));
        tl.EndTime(ms(len));
        tl.MinSeekTime(ms(0));
        tl.MaxSeekTime(ms(len));
        tl.Position(ms(std::clamp<int64_t>(pos, 0, len)));
        impl->smtc.UpdateTimelineProperties(tl);
    }
    catch (...) {}
}

void MediaControls::Clear()
{
    if (!impl->smtc) return;
    try
    {
        impl->smtc.DisplayUpdater().ClearAll();
        impl->smtc.DisplayUpdater().Update();
        impl->smtc.PlaybackStatus(MediaPlaybackStatus::Closed);
    }
    catch (...) {}
}
