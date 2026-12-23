#pragma once

import std;
import winrt_base;
import winrt.Windows.Foundation;
import winrt.Microsoft.UI.Dispatching;
import winrt.Microsoft.UI.Xaml;
import winrt.Microsoft.UI.Xaml.Controls;
import winrt.Microsoft.UI.Xaml.Controls.Primitives;
import winrt.Microsoft.UI.Xaml.Input;
import winrt.Microsoft.UI.Xaml.Shapes;
import winrt.Microsoft.UI.Xaml.Media;
import winrt.Osmium.ViewModels;
import winrt.Osmium.UI.Xaml.Control;
import Osmium.Core.BossKeyController;
import Osmium.Core.EmbeddedClientSession;
import Osmium.Core.AuxTransferTypes;
import Osmium.Core.OsmiumSettings;
import Osmium.Core.NativeEngineApi;
import winrt.Microsoft.UI.Windowing;
import Osmium.Core.HostSessionStatus;
import Osmium.Core.SessionMouseCapture;
import winrt.Microsoft.UI.Input;
#include "UI/Xaml/View/Windows/RemoteSessionWindow.g.h"

namespace winrt::Osmium::UI::Xaml::View::Windows::implementation
{
    struct RemoteSessionWindow : RemoteSessionWindowT<RemoteSessionWindow>
    {
        RemoteSessionWindow();
        ~RemoteSessionWindow() noexcept;
        bool AttachSession(hstring const& sessionId);
        void BeginConnection(hstring const& targetName);
        void ReportConnectionStage(hstring const& stage);
        void ShowConnectionFailure(hstring const& message);
        void RefreshLocalizedLabels();
        void CancelConnection_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void SetBossKeyHidden(bool hidden);
        void SetOsdPositionLocked(bool locked);
        winrt::event_token OsdPositionLockRequested(::winrt::Windows::Foundation::EventHandler<::winrt::Windows::Foundation::IInspectable> const& handler);
        void OsdPositionLockRequested(winrt::event_token const& token) noexcept;
        winrt::event_token OsdLayoutSaved(::winrt::Windows::Foundation::EventHandler<::winrt::Windows::Foundation::IInspectable> const& handler);
        void OsdLayoutSaved(winrt::event_token const& token) noexcept;
        void OsdPositionLock_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OsdPositionReset_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void Osd_PointerEntered(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
        void Osd_PointerExited(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
        void Osd_PointerPressed(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
        void Osd_PointerMoved(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
        void Osd_PointerReleased(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
        void Osd_PointerCanceled(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
        void Osd_SizeChanged(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::SizeChangedEventArgs const&);
        void SetBossKeyController(::Osmium::Core::BossKeyController* controller) noexcept;
        void SetConfirmRemoteWindowClose(bool value) noexcept { m_confirmRemoteWindowClose = value; }
        void SetShowConnectionWarnings(bool value);
        void DismissNetworkWarning_Click(::winrt::Windows::Foundation::IInspectable const&, ::winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
        winrt::event_token RemoteTerminalRequested(
            ::winrt::Windows::Foundation::EventHandler<::winrt::Windows::Foundation::IInspectable> const& handler);
        void RemoteTerminalRequested(winrt::event_token const& token);
        winrt::event_token PerformanceHudPreferenceChanged(
            ::winrt::Windows::Foundation::EventHandler<::winrt::Windows::Foundation::IInspectable> const& handler);
        void PerformanceHudPreferenceChanged(winrt::event_token const& token);
        void PerformanceHudToggle_Click(::winrt::Windows::Foundation::IInspectable const& sender,
            Microsoft::UI::Xaml::RoutedEventArgs const& args);
        winrt::Osmium::ViewModels::RemoteSessionViewModel ViewModel() const
        {
            return m_viewModel;
        }

        void Root_Loaded(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void Video_SizeChanged(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::SizeChangedEventArgs const&);
        void SessionMenu_Opening(::winrt::Windows::Foundation::IInspectable const&, ::winrt::Windows::Foundation::IInspectable const&);
        void SessionMenu_Closed(::winrt::Windows::Foundation::IInspectable const&, ::winrt::Windows::Foundation::IInspectable const&);
        void AuxFeatures_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void ClipboardStatusVisibility_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void MouseMode_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void ToggleCapture_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void Input_PointerEntered(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
        void HostHdr_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        winrt::fire_and_forget ConfigureVirtualDisplay_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void SessionVirtualDisplayDialog_PrimaryButtonClick(
            Microsoft::UI::Xaml::Controls::ContentDialog const&,
            Microsoft::UI::Xaml::Controls::ContentDialogButtonClickEventArgs const&);
        void RemoveVirtualDisplay_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void PrivacyScreen_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void DisplayMode_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void Rotate_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void Vsync_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void VideoOptions_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void Fps_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void Mute_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void VirtualAudio_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void KeyboardMapping_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void VirtualKeyboard_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OpenRemoteTerminal_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void SystemAction_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void AutomaticRelayFallback_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void NetworkOsdToggle_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void NetworkOsdSize_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void PerformanceHudDetail_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void CopyStats_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void Fullscreen_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void ImmersiveFullscreen_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void FullscreenReveal_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void FullscreenCollapse_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void FullscreenCorner_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void FullscreenBar_PointerEntered(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
        void FullscreenBar_PointerExited(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
        void Disconnect_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        winrt::fire_and_forget SendText_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void Volume_Changed(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::Primitives::RangeBaseValueChangedEventArgs const&);
        void Input_PointerPressed(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
        void Input_PointerReleased(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
        void Input_PointerMoved(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
        void Input_PointerWheelChanged(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
        void Input_PointerCaptureLost(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
        void Input_KeyDown(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const&);
        void Input_KeyUp(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const&);
        void Input_LostFocus(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void DisplayTab_Click(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void DisplayTab_PointerEntered(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
        void DisplayTab_PointerExited(::winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);

    private:
        void OnWindowClosing(Microsoft::UI::Windowing::AppWindow const& sender,
            Microsoft::UI::Windowing::AppWindowClosingEventArgs const& args);
        winrt::fire_and_forget ConfirmWindowClose();
        struct SessionKeyboardHook;
        struct SessionKeyboardHookDeleter
        {
            void operator()(SessionKeyboardHook* hook) const noexcept;
        };
        struct DesktopPairLayout
        {
            int X{}, Y{}, Width{}, Height{};
            OsmiumDesktopPairView First{}, Second{};
            bool operator==(DesktopPairLayout const&) const = default;
        };
        void Start();
        void Stop() noexcept;
        void Tick();
        void InitializeNetworkOsd();
        void UpdateNetworkOsdMenu();
        void UpdatePerformanceHudMenu();
        void SetPerformanceHudVisible(bool visible);
        void UpdateWindowTitle();
        void RefreshPerformanceHudResources();
        void UpdateMouseStatus();
        void RefreshSecureDesktopText();
        void ShowLocalizedHostNotice(std::wstring_view key, std::span<const std::wstring> arguments = {});
        void RefreshHostNotice();
        void RefreshTransferProgressText();
        void UpdatePerformanceHud(::OsmiumClientStats const& stats, std::int64_t elapsedSeconds);
        void LayoutNetworkOsd();
        void InitializeOsdPositions();
        void LayoutOsdPositions();
        void UpdateOsdInteraction();
        void FinishOsdDrag(bool releaseCapture);
        void SaveOsdLayout();
        void UpdateNetworkWarning(::OsmiumClientStats const& stats, std::chrono::steady_clock::time_point now);
        void RefreshNetworkWarningText();
        enum class NetworkWarningKind { None, Weak, Bandwidth };
        void SetNetworkWarning(NetworkWarningKind kind);
        struct NetworkWarningState
        {
            std::deque<std::chrono::steady_clock::time_point> PoorSamples;
            std::chrono::steady_clock::time_point LastSample{}, LastPoor{}, BandwidthUntil{};
            double BaselineRtt{};
            int Route{};
            bool Weak{}, Dismissed{}, BandwidthSeen{};
            NetworkWarningKind Kind{NetworkWarningKind::None};
        };
        struct OsdDrag
        {
            Microsoft::UI::Xaml::FrameworkElement Panel{nullptr};
            Microsoft::UI::Xaml::Input::Pointer PointerRef{nullptr};
            ::winrt::Windows::Foundation::Point Press{}, Grab{};
            bool Performance{}, Moved{};
        };
        void SampleNetworkOsd(::OsmiumClientStats const& stats);
        void SaveNetworkOsd() noexcept;
        void DrawNetworkOsd();
        void ClearNetworkOsd();
        struct NetworkOsdRun
        {
            ::winrt::Microsoft::UI::Xaml::Media::PathFigure Line{nullptr}, Area{nullptr};
            ::winrt::Microsoft::UI::Xaml::Media::LineSegment Start{nullptr}, End{nullptr};
            std::vector<std::pair<::winrt::Microsoft::UI::Xaml::Media::BezierSegment,
                ::winrt::Microsoft::UI::Xaml::Media::BezierSegment>> Curves;
            void Resize(std::size_t count);
        };
        void DrawNetworkOsdRun(std::size_t index, std::span<const ::winrt::Windows::Foundation::Point> points, float height, bool filled);
        void Resize();
        bool RestoreWindowPlacement(::Osmium::Core::RemoteSessionWindowSize const& placement, bool recenter);
        void CaptureWindowPlacement();
        void RefreshDisplayTabs();
        void UpdateDisplayTabSelection();
        void UpdateTitleNetworkStats(::OsmiumClientStats const& stats, bool ended);
        void CollapseFullscreenBar();
        void UpdateDesktopPair(bool displaysChanged = false);
        std::optional<DesktopPairLayout> GetDesktopPairLayout() const;
        bool DesktopPairDisplayed();
        void StopDesktopPair(bool keepFullscreen);
        bool TryMapDesktopPairPoint(double x, double y, float& remoteX, float& remoteY) noexcept;
        void RequestDesktopPair(bool enabled);
        void UpdateFullscreenBarCorner();
        void ScheduleFullscreenBarHide();
        void ApplyVolume();
        void ApplyVirtualAudio();
        void RefreshLocalMicMenu();
        void SaveOutputVolumePreference() noexcept;
        void ApplyVideoOptions();
        static ::Osmium::Core::HostSessionVirtualDisplayStatus const* GetViewedSessionVirtualDisplay(
            ::Osmium::Core::HostSessionStatus const& status) noexcept;
        void RefreshFrameRateMenu();
        void RefreshResolutionMenu();
        void UpdateNativeResolution(int width, int height);
        void UpdateEffectiveFps();
        void ReleaseInput();
        void UpdateMouseCapture();
        bool CanUseClipboard() const noexcept;
        void UpdateClipboardVisibility();
        void UpdateClipboardStatus(::Osmium::Core::EmbeddedClientSession::Snapshot const&);
        void UpdateAuxFeatures(::Osmium::Core::EmbeddedClientSession::Snapshot const& snapshot);
        void ReleaseMouseCapture(bool pause = false);
        void ApplyRemoteCursor();
        void RestoreSmartCursor();
        void ApplyMouseMode();
        bool HandleShortcut(std::uint16_t key, std::uint16_t keyId, bool down);
        bool HasInputFocus();
        void ForwardPointer(Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
        void ForwardKey(Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const&, bool down);
        void SaveProfile(bool rememberLocalMic = false, bool rememberScale = false) noexcept;
        void ApplyHostStatus(::Osmium::Core::HostSessionStatus status);
        void RefreshHostMenus();
        bool CanUseSessionVirtualDisplay() const noexcept;
        void SyncSessionVirtualDisplayMenu();
        void SendSessionVirtualDisplayRequest(int width, int height, int refresh);
        void ObserveSessionVirtualDisplayStatus(::Osmium::Core::HostSessionStatus& status);
        void CheckSessionVirtualDisplayRequestTimeout();
        void UpdateHostControlState();
        bool CanChangeHostDisplay() const noexcept;
        void SwitchDisplay(int index);
        void SetHostDisplaySetting(int setting, int value, std::uint32_t token, int index);
        void SyncHostDisplaySettingsMenu();
        void RefreshHostDisplaySettingMenus();
        bool ApplyNativeViewRotation(int quarterTurns);
        ::winrt::Windows::Foundation::Rect VideoViewport();
        bool BeginPan(::winrt::Windows::Foundation::Point point);
        bool ContinuePan(::winrt::Windows::Foundation::Point point);
        void ResetPan();
        bool CanInput() const noexcept;
        bool CanUseLocalKeyboardShortcuts();
        void SyncKeyboardCapture();
        void StopKeyboardCapture() noexcept;
        void RecoverKeyboardCapture();
        bool WasInjectedKeyboardEdge(std::uint16_t vk, bool down, std::uint32_t time) const noexcept;
        bool IsControlDown() const noexcept;
        void ReleaseSessionKeyboard();
        bool ForwardKeyboardEdge(std::uint16_t scan, std::uint16_t vk, bool down);
        void RunKeyboardShortcut(std::uint16_t vk);
        static std::uint16_t NormalizeKeyboardScan(std::uint16_t vk, std::uint16_t scan) noexcept;
        static std::uint16_t KeyboardKeyId(std::uint16_t scan, std::uint16_t vk) noexcept;
        static std::uint32_t ReadWindowShortcutModifiers() noexcept;
        static bool IsLocalSessionShortcut(std::uint16_t vk, std::uint32_t modifiers) noexcept;
        bool CanForwardKeyboardInput() const noexcept;

        winrt::Osmium::ViewModels::RemoteSessionViewModel m_viewModel;
        std::vector<::Osmium::Core::HostDisplayStatus> m_renderedDisplayTabs;
        int m_hoveredDisplayIndex{ -1 };
        std::unique_ptr<SessionKeyboardHook, SessionKeyboardHookDeleter> m_keyboardHook;
        // App owns the controller; Stop joins the hook thread before clearing this borrowed pointer.
        ::Osmium::Core::BossKeyController* m_bossKeyController{};
        winrt::event<::winrt::Windows::Foundation::EventHandler<::winrt::Windows::Foundation::IInspectable>> m_remoteTerminalRequested;
        winrt::event<::winrt::Windows::Foundation::EventHandler<::winrt::Windows::Foundation::IInspectable>> m_performanceHudPreferenceChanged;
        std::shared_ptr<::Osmium::Core::EmbeddedClientSession> m_session;
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_timer{ nullptr };
        ::Osmium::Core::Engine::ClientProfile m_profile;
        std::chrono::steady_clock::time_point m_startTime;
        std::map<uint16_t, std::pair<uint16_t, uint16_t>> m_pressedKeys;
        ::Osmium::Core::SessionMouseCapture m_mouseCapture;
        std::chrono::steady_clock::time_point m_smartMouseReceived{};
        std::uint64_t m_smartMouseSequence{};
        std::uint64_t m_transferRevision{};
        std::uint64_t m_clipboardStatusRevision{};
        bool m_clipboardStatusEnabled{};
        bool m_clipboardStatusShown{};
        struct TransferPresentation
        {
            std::wstring Name;
            ::Osmium::Core::AuxTransferState State;
            double Percent;
            bool Outgoing;
        };
        std::optional<TransferPresentation> m_lastTransferProgress;
        std::chrono::steady_clock::time_point m_transferExpires{};
        std::map<int, winrt::Microsoft::UI::Input::InputCursor> m_cursorCache;
        winrt::Microsoft::UI::Input::InputCursor m_remoteCursorImage{ nullptr };
        void* m_remoteCursorImageHandle{};
        int m_remoteCursorImageShape{ -1 };
        std::uint64_t m_cursorImageRevision{};
        winrt::Microsoft::UI::Input::InputCursor m_blankCursor{ nullptr };
        std::set<std::uint16_t> m_shortcutKeys;
        int m_cursorShape{ -1 }, m_appliedCursorShape{ -2 };
        bool m_capturePaused{}, m_captureVisualActive{}, m_firstFrame{}, m_linkInterrupted{};
        std::chrono::steady_clock::time_point m_nextRecoveryPoll{};
        std::int32_t m_recoveryActions{};
        bool m_bossKeyHidden{};
        std::uint64_t m_nextKeyboardHookAttempt{};
        std::string m_lastHostStatus, m_lastSystemDisplay;
        ::Osmium::Core::HostSessionStatus m_hostStatus;
        std::optional<::Osmium::Core::HostSystemDisplayStatus> m_systemDisplay;
        std::chrono::steady_clock::time_point m_displaySwitchStarted{}, m_noticeExpires{};
        std::wstring m_hostNoticeKey;
        std::array<std::wstring, 3> m_hostNoticeArguments;
        std::size_t m_hostNoticeArgumentCount{};
        int m_pendingDisplayIndex{ -1 }, m_savedDisplayIndex{ -1 };
        std::uint32_t m_nextVirtualDisplayRequest{}, m_pendingVirtualDisplayRequest{};
        std::chrono::steady_clock::time_point m_virtualDisplayRequestAt{};
        bool m_virtualDisplayDialogOpen{};
        struct NetworkSample
        {
            std::chrono::steady_clock::time_point Time;
            std::uint32_t Rtt;
            int Route;
        };
        std::deque<NetworkSample> m_networkSamples;
        std::vector<::winrt::Windows::Foundation::Point> m_networkPoints;
        std::vector<NetworkOsdRun> m_networkRuns;
        ::winrt::Microsoft::UI::Xaml::Media::PathGeometry m_networkGrid{nullptr}, m_networkTrace{nullptr}, m_networkArea{nullptr};
        float m_networkGridWidth{}, m_networkGridHeight{};
        ::Osmium::Core::RemoteOsdLayout m_osdLayout;
        std::optional<OsdDrag> m_osdDrag;
        Microsoft::UI::Xaml::FrameworkElement m_osdHovered{nullptr};
        bool m_osdPositionLocked{}, m_showConnectionWarnings{true};
        NetworkWarningState m_networkWarning;
        winrt::event<::winrt::Windows::Foundation::EventHandler<::winrt::Windows::Foundation::IInspectable>> m_osdPositionLockRequested, m_osdLayoutSaved;
        bool m_showNetworkOsd{}, m_automaticRelayFallback{ true };
        ::Osmium::Core::NetworkOsdSize m_networkOsdSize{ ::Osmium::Core::NetworkOsdSize::Medium };
        ::Osmium::Core::OsdDetailLevel m_osdDetailLevel{ ::Osmium::Core::OsdDetailLevel::Standard };
        struct PerformanceHudResources
        {
            std::array<std::wstring, 5> m_routes;
            std::wstring m_connection, m_latency, m_nativeResolution, m_streamResolution, m_fps, m_bitrate;
            std::wstring m_loss, m_detailedLoss, m_decode, m_codec, m_duration;
        };
        PerformanceHudResources m_hudStrings;
        std::array<::winrt::hstring, 5> m_mouseStatusStrings;
        float m_panX{}, m_panY{};
        ::winrt::Windows::Foundation::Point m_panLast{};
        bool m_panning{}, m_menuOpen{}, m_restoredDisplay{};
        bool m_immersiveFullscreen{}, m_wasFullscreenBeforeImmersive{};
        bool m_desktopPairRequested{}, m_desktopPairRestoring{};
        std::uint32_t m_desktopPairRequestId{};
        std::chrono::steady_clock::time_point m_desktopPairRequestAt{}, m_desktopPairSentAt{};
        std::optional<DesktopPairLayout> m_desktopPairLayout;
        winrt::Microsoft::UI::Windowing::OverlappedPresenter m_desktopPairPresenter{ nullptr };
        std::optional<std::array<int, 4>> m_preImmersiveWindowBounds;
        bool m_hostStatusReceived{};
        int m_displayMode{};
        int m_quarterTurns{};
        int m_keyboardMapping{};
        int m_videoWidth{};
        int m_videoHeight{};
        int m_previousVolume{ 100 };
        int m_fpsPreference{ 60 };
        int m_scalePercent{ 100 };
        int m_nativeWidth{ 1920 };
        int m_nativeHeight{ 1080 };
        bool m_nativeResolutionKnown{};
        bool m_hasFpsOverride{};
        bool m_autoAdjustBitrate{};
        bool m_videoParamsUsesRelay{};
        int m_preferredBitrateKbps{};
        int m_relayBitrateLimitKbps{ 16000 };
        int m_localRefreshRate{};
        std::chrono::steady_clock::time_point m_localRefreshUntil{};
        float m_lastScale{};
        int m_lastWidth{};
        int m_lastHeight{};
        bool m_connectionPending{}, m_connectionFailed{};
        bool m_loaded{};
        bool m_started{};
        bool m_closed{};
        bool m_confirmRemoteWindowClose{true};
        bool m_closeConfirmationOpen{};
        bool m_closeConfirmed{};
        bool m_isLan{};
        bool m_focused{ true };
        bool m_fullscreen{};
        bool m_trackingWindowPlacement{};
        bool m_fullscreenBarOnLeft{};
        bool m_pointerInFullscreenBar{};
        std::optional<std::chrono::steady_clock::time_point> m_fullscreenBarHideAt;
        std::optional<::Osmium::Core::RemoteSessionWindowSize> m_lastWindowPlacement;
        bool m_physicalKeyboard{};
        bool m_keyboardTouched{};
        bool m_keyboardTextDialogOpen{};
        bool m_preferVirtualKeyboard{};
    };
}

namespace winrt::Osmium::UI::Xaml::View::Windows::factory_implementation
{
    struct RemoteSessionWindow : RemoteSessionWindowT<RemoteSessionWindow, implementation::RemoteSessionWindow>
    {
    };
}
