#pragma once

#include "platform/Hotkeys.hpp"
#include "platform/SmtcController.hpp"
#include "ui/AppController.hpp"

#include <Windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <unknwn.h>
#include <WebView2.h>
#include <wrl/client.h>

#include <atomic>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>

namespace our::ui {

class WebViewHost {
public:
    explicit WebViewHost(AppController& controller);
    ~WebViewHost();

    WebViewHost(const WebViewHost&) = delete;
    WebViewHost& operator=(const WebViewHost&) = delete;

    bool createAndShow(HINSTANCE hInstance, int nCmdShow);
    int runMessageLoop();

    void postEnvelopeToUi(std::string&& envelopeJson);
    void openAuthModal(std::string_view url = "https://soundcloud.com/signin");
    void clearSoundCloudCookies();
    void updateAuthCookies(std::string_view token, std::string_view refreshToken);
    void setGlobalMediaKeysEnabled(bool enabled);
    void setCustomHotkeys(const platform::CustomHotkeyBindings& bindings);

    void updateSmtcTrack(const SmtcTrackInfo& info);
    void updateSmtcState(bool playing, bool paused, double posSec, double durSec);
    void handleWindowCommand(std::string_view cmd);
    void copyTextToClipboard(std::string_view utf8Text);
    using BrowserApiDoneFn = std::function<void(
        int statusCode,
        const std::string& error,
        const std::string& challengeUrl,
        const std::string& responseBody)>;

    void performBrowserApiRequest(
        const std::string& url,
        const std::string& method,
        const std::string& oauthToken,
        const std::string& body,
        BrowserApiDoneFn done);

private:
    struct PendingApiReq {
        uint64_t id = 0;
        std::string url;
        std::string method;
        std::string oauthToken;
        std::string body;
        BrowserApiDoneFn done;
    };

    static LRESULT CALLBACK mainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK authWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    LRESULT handleMainMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT handleAuthMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void initMainWebView(bool fallbackIsoDir = false);
    void initAuthWebView();
    void initApiBridgeWebView();
    void dispatchPendingApiRequests();
    void openOAuthPopup(ICoreWebView2NewWindowRequestedEventArgs* args);
    void closeOAuthPopup();
    void handleAuthNavigationStarting(
        ICoreWebView2* sender,
        ICoreWebView2NavigationStartingEventArgs* args,
        bool fromPopup);
    void handleAuthNavigationCompleted(
        ICoreWebView2* sender,
        ICoreWebView2NavigationCompletedEventArgs* args,
        bool fromPopup);
    void scheduleAuthRedirect(std::wstring url, bool fromPopup);
    void flushPendingEvents();
    void checkAuthCookies();
    void completeAuthOnMainLoop();
    void readProfileAuthCookies();
    void applyPendingAuthCookies();
    void applyAuthCookies(const std::string& token, const std::string& refreshToken);
    void destroyAuthWindows();
    void resizeMainWebView();
    void resizeAuthWebView();
    void syncMainWindowVisibility(bool visible);
    void initTrayIcon();
    void updateTrayTooltip(const std::wstring& tip);
    void removeTrayIcon();
    void showTrayContextMenu();
    void toggleWindowVisibilityFromTray();
    void toggleMiniMode();

    AppController& controller_;
    platform::WindowIntegration winIntegration_;
    platform::SmtcController smtc_;

    HINSTANCE hInstance_ = nullptr;
    HWND mainHwnd_ = nullptr;
    HWND authHwnd_ = nullptr;

    NOTIFYICONDATAW trayIcon_{};
    bool trayAdded_ = false;
    bool forceExit_ = false;
    bool isMiniMode_ = false;
    bool lastWebViewVisible_ = true;
    RECT savedNormalRect_{};
    bool hasSavedNormalRect_ = false;
    bool wasZoomedBeforeMini_ = false;
    RECT savedMiniRect_{};
    bool hasSavedMiniPos_ = false;

    Microsoft::WRL::ComPtr<ICoreWebView2Environment> environment_;
    Microsoft::WRL::ComPtr<ICoreWebView2Controller> mainController_;
    Microsoft::WRL::ComPtr<ICoreWebView2> mainWebView_;

    Microsoft::WRL::ComPtr<ICoreWebView2Controller> authController_;
    Microsoft::WRL::ComPtr<ICoreWebView2> authWebView_;
    EventRegistrationToken authNavStartToken_{};
    EventRegistrationToken authNavToken_{};
    EventRegistrationToken authNewWinToken_{};
    EventRegistrationToken authMsgToken_{};

    Microsoft::WRL::ComPtr<ICoreWebView2Controller> popupController_;
    Microsoft::WRL::ComPtr<ICoreWebView2> popupWebView_;
    EventRegistrationToken popupCloseToken_{};
    EventRegistrationToken popupNavStartToken_{};
    EventRegistrationToken popupNavToken_{};

    // Hidden same-origin SoundCloud WebView2 bridge for DataDome-protected write calls (Like/Unlike)
    Microsoft::WRL::ComPtr<ICoreWebView2Controller> apiBridgeController_;
    Microsoft::WRL::ComPtr<ICoreWebView2> apiBridgeWebView_;
    bool apiBridgeInitStarted_ = false;
    bool apiBridgeReady_ = false;
    std::atomic<uint64_t> nextApiReqId_{1};
    std::mutex apiMutex_;
    std::deque<PendingApiReq> apiQueue_;
    std::map<uint64_t, BrowserApiDoneFn> apiInFlight_;

    std::atomic<bool> authCompleted_{false};
    std::atomic<bool> authClosing_{false};
    std::atomic<bool> authCheckOnly_{false};
    bool authSawChallenge_ = false;
    bool authVerifyDone_ = false;
    std::mutex authResultMutex_;
    std::string pendingAuthToken_;
    std::string pendingAuthRefreshToken_;
    std::string pendingAuthUrl_ = "https://soundcloud.com/signin";
    std::mutex pendingCookieMutex_;
    std::string pendingCookieToken_;
    std::string pendingCookieRefreshToken_;
    std::wstring pendingRedirectUrl_;
    int authRedirectCount_ = 0;

    std::mutex smtcMutex_;
    SmtcTrackInfo pendingSmtcTrack_;
    bool pendingSmtcPlaying_ = false;
    bool pendingSmtcPaused_ = false;
    double pendingSmtcPos_ = 0.0;
    double pendingSmtcDur_ = 0.0;

    std::mutex hotkeysMutex_;
    platform::CustomHotkeyBindings pendingCustomHotkeys_;

    std::mutex eventMutex_;
    std::deque<std::string> pendingEvents_;
    bool mainReady_ = false;
};

}  // namespace our::ui
