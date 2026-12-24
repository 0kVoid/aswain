#include "platform/SmtcController.hpp"

#include <eventtoken.h>
#include <roapi.h>
#include <systemmediatransportcontrolsinterop.h>
#include <windows.foundation.h>
#include <windows.media.h>
#include <windows.storage.streams.h>
#include <winstring.h>
#include <wrl/client.h>
#include "platform/WrlCompat.hpp"
#include <wrl/wrappers/corewrappers.h>

#include <algorithm>
#include <cmath>
#include <string_view>

namespace our::platform {

using ABI::Windows::Foundation::IUriRuntimeClass;
using ABI::Windows::Foundation::IUriRuntimeClassFactory;
using ABI::Windows::Foundation::ITypedEventHandler;
using ABI::Windows::Foundation::TimeSpan;
using ABI::Windows::Media::IMusicDisplayProperties;
using ABI::Windows::Media::ISystemMediaTransportControls;
using ABI::Windows::Media::ISystemMediaTransportControls2;
using ABI::Windows::Media::ISystemMediaTransportControlsButtonPressedEventArgs;
using ABI::Windows::Media::ISystemMediaTransportControlsDisplayUpdater;
using ABI::Windows::Media::ISystemMediaTransportControlsTimelineProperties;
using ABI::Windows::Media::MediaPlaybackStatus;
using ABI::Windows::Media::MediaPlaybackType;
using ABI::Windows::Media::SystemMediaTransportControls;
using ABI::Windows::Media::SystemMediaTransportControlsButton;
using ABI::Windows::Media::SystemMediaTransportControlsButtonPressedEventArgs;
using ABI::Windows::Storage::Streams::IRandomAccessStreamReference;
using ABI::Windows::Storage::Streams::IRandomAccessStreamReferenceStatics;
using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Wrappers::HStringReference;

namespace {

std::wstring utf8ToWide(std::string_view s) {
    if (s.empty()) {
        return {};
    }
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) {
        return {};
    }
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

}  // namespace

struct SmtcController::Impl {
    ComPtr<ISystemMediaTransportControls> smtc;
    EventRegistrationToken buttonToken{};
    ActionCallback onAction;
    std::string lastArtworkUrl;
};

SmtcController::SmtcController() : impl_(std::make_unique<Impl>()) {}

SmtcController::~SmtcController() {
    shutdown();
}

bool SmtcController::initialize(HWND hwnd, ActionCallback onAction) {
    shutdown();
    if (!hwnd) {
        return false;
    }
    impl_->onAction = std::move(onAction);

    RoInitialize(RO_INIT_SINGLETHREADED);

    ComPtr<ISystemMediaTransportControlsInterop> interop;
    const HRESULT hrFactory = RoGetActivationFactory(
        HStringReference(RuntimeClass_Windows_Media_SystemMediaTransportControls).Get(),
        IID_PPV_ARGS(&interop));
    if (FAILED(hrFactory) || !interop) {
        return false;
    }

    const HRESULT hrGet = interop->GetForWindow(hwnd, IID_PPV_ARGS(&impl_->smtc));
    if (FAILED(hrGet) || !impl_->smtc) {
        return false;
    }

    impl_->smtc->put_IsEnabled(TRUE);
    impl_->smtc->put_IsPlayEnabled(TRUE);
    impl_->smtc->put_IsPauseEnabled(TRUE);
    impl_->smtc->put_IsNextEnabled(TRUE);
    impl_->smtc->put_IsPreviousEnabled(TRUE);
    impl_->smtc->put_IsStopEnabled(TRUE);
    impl_->smtc->put_PlaybackStatus(MediaPlaybackStatus::MediaPlaybackStatus_Closed);

    using Handler = ITypedEventHandler<SystemMediaTransportControls*, SystemMediaTransportControlsButtonPressedEventArgs*>;
    impl_->smtc->add_ButtonPressed(
        Callback<Handler>(
            [this](ISystemMediaTransportControls* /*sender*/,
                   ISystemMediaTransportControlsButtonPressedEventArgs* args) -> HRESULT {
                if (!args || !impl_->onAction) {
                    return S_OK;
                }
                SystemMediaTransportControlsButton btn{};
                if (SUCCEEDED(args->get_Button(&btn))) {
                    switch (btn) {
                        case SystemMediaTransportControlsButton::SystemMediaTransportControlsButton_Play:
                        case SystemMediaTransportControlsButton::SystemMediaTransportControlsButton_Pause:
                            impl_->onAction(MediaAction::PlayPause);
                            break;
                        case SystemMediaTransportControlsButton::SystemMediaTransportControlsButton_Next:
                            impl_->onAction(MediaAction::Next);
                            break;
                        case SystemMediaTransportControlsButton::SystemMediaTransportControlsButton_Previous:
                            impl_->onAction(MediaAction::Previous);
                            break;
                        case SystemMediaTransportControlsButton::SystemMediaTransportControlsButton_Stop:
                            impl_->onAction(MediaAction::Stop);
                            break;
                        default:
                            break;
                    }
                }
                return S_OK;
            })
            .Get(),
        &impl_->buttonToken);

    return true;
}

void SmtcController::shutdown() {
    if (!impl_) {
        return;
    }
    if (impl_->smtc) {
        if (impl_->buttonToken.value != 0) {
            impl_->smtc->remove_ButtonPressed(impl_->buttonToken);
            impl_->buttonToken.value = 0;
        }
        impl_->smtc->put_IsEnabled(FALSE);
        impl_->smtc.Reset();
    }
    impl_->onAction = nullptr;
}

bool SmtcController::isActive() const noexcept {
    return impl_ && impl_->smtc != nullptr;
}

void SmtcController::updateMetadata(
    const std::string& title,
    const std::string& artist,
    const std::string& artworkUrl) {
    if (!isActive()) {
        return;
    }
    ComPtr<ISystemMediaTransportControlsDisplayUpdater> updater;
    if (FAILED(impl_->smtc->get_DisplayUpdater(&updater)) || !updater) {
        return;
    }

    updater->put_Type(MediaPlaybackType::MediaPlaybackType_Music);

    ComPtr<IMusicDisplayProperties> music;
    if (SUCCEEDED(updater->get_MusicProperties(&music)) && music) {
        const std::wstring wTitle = utf8ToWide(title);
        const std::wstring wArtist = utf8ToWide(artist);
        HSTRING hTitle = nullptr;
        HSTRING hArtist = nullptr;
        if (!wTitle.empty() && SUCCEEDED(WindowsCreateString(wTitle.c_str(), static_cast<UINT32>(wTitle.size()), &hTitle))) {
            music->put_Title(hTitle);
            WindowsDeleteString(hTitle);
        }
        if (!wArtist.empty() && SUCCEEDED(WindowsCreateString(wArtist.c_str(), static_cast<UINT32>(wArtist.size()), &hArtist))) {
            music->put_Artist(hArtist);
            WindowsDeleteString(hArtist);
        }
    }

    if (artworkUrl != impl_->lastArtworkUrl) {
        impl_->lastArtworkUrl = artworkUrl;
        if (artworkUrl.rfind("http", 0) == 0) {
            const std::wstring wUrl = utf8ToWide(artworkUrl);
            ComPtr<IUriRuntimeClassFactory> uriFactory;
            if (SUCCEEDED(RoGetActivationFactory(
                    HStringReference(RuntimeClass_Windows_Foundation_Uri).Get(),
                    IID_PPV_ARGS(&uriFactory))) &&
                uriFactory) {
                HSTRING hUri = nullptr;
                if (SUCCEEDED(WindowsCreateString(wUrl.c_str(), static_cast<UINT32>(wUrl.size()), &hUri))) {
                    ComPtr<IUriRuntimeClass> uriObj;
                    if (SUCCEEDED(uriFactory->CreateUri(hUri, &uriObj)) && uriObj) {
                        ComPtr<IRandomAccessStreamReferenceStatics> streamStatics;
                        if (SUCCEEDED(RoGetActivationFactory(
                                HStringReference(RuntimeClass_Windows_Storage_Streams_RandomAccessStreamReference).Get(),
                                IID_PPV_ARGS(&streamStatics))) &&
                            streamStatics) {
                            ComPtr<IRandomAccessStreamReference> thumb;
                            if (SUCCEEDED(streamStatics->CreateFromUri(uriObj.Get(), &thumb)) && thumb) {
                                updater->put_Thumbnail(thumb.Get());
                            }
                        }
                    }
                    WindowsDeleteString(hUri);
                }
            }
        } else {
            updater->put_Thumbnail(nullptr);
        }
    }

    updater->Update();
}

void SmtcController::updatePlaybackStatus(bool playing, bool paused) {
    if (!isActive()) {
        return;
    }
    MediaPlaybackStatus status = MediaPlaybackStatus::MediaPlaybackStatus_Stopped;
    if (playing) {
        status = MediaPlaybackStatus::MediaPlaybackStatus_Playing;
    } else if (paused) {
        status = MediaPlaybackStatus::MediaPlaybackStatus_Paused;
    }
    impl_->smtc->put_PlaybackStatus(status);
}

void SmtcController::updateTimeline(double positionSec, double durationSec) {
    if (!isActive() || durationSec <= 0.0) {
        return;
    }
    ComPtr<ISystemMediaTransportControls2> smtc2;
    if (FAILED(impl_->smtc.As(&smtc2)) || !smtc2) {
        return;
    }
    ComPtr<ISystemMediaTransportControlsTimelineProperties> props;
    if (FAILED(RoActivateInstance(
            HStringReference(RuntimeClass_Windows_Media_SystemMediaTransportControlsTimelineProperties).Get(),
            reinterpret_cast<IInspectable**>(props.GetAddressOf()))) ||
        !props) {
        return;
    }

    constexpr int64_t kTicksPerSec = 10'000'000LL;
    const int64_t durTicks = static_cast<int64_t>(std::max(0.0, durationSec) * kTicksPerSec);
    const int64_t posTicks = std::clamp(
        static_cast<int64_t>(std::max(0.0, positionSec) * kTicksPerSec),
        int64_t{0},
        durTicks);

    props->put_StartTime(TimeSpan{0});
    props->put_MinSeekTime(TimeSpan{0});
    props->put_Position(TimeSpan{posTicks});
    props->put_EndTime(TimeSpan{durTicks});
    props->put_MaxSeekTime(TimeSpan{durTicks});
    smtc2->UpdateTimelineProperties(props.Get());
}

void SmtcController::clear() {
    if (!isActive()) {
        return;
    }
    impl_->lastArtworkUrl.clear();
    impl_->smtc->put_PlaybackStatus(MediaPlaybackStatus::MediaPlaybackStatus_Closed);
    ComPtr<ISystemMediaTransportControlsDisplayUpdater> updater;
    if (SUCCEEDED(impl_->smtc->get_DisplayUpdater(&updater)) && updater) {
        updater->ClearAll();
        updater->Update();
    }
}

}  // namespace our::platform
