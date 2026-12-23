export module Osmium.Core.EmbeddedClientSession;

import std;
import winrt_base;
import Osmium.Core.Engine;
import Osmium.Core.NativeEngineApi;
import Osmium.Core.OsmiumSettings;
import Osmium.Core.AuxTransferChannel;
import Osmium.Core.AuxTransferTypes;

export namespace Osmium::Core
{
    // The transport belongs to RemoteSessionCoordinator until WaitUntilFinished returns.
    // WinUI owns Start and Finish; the networking worker only requests cancellation.
    class EmbeddedClientSession final : public std::enable_shared_from_this<EmbeddedClientSession>
    {
    public:
        static constexpr std::int32_t LostReturnPath = 8;
        static constexpr std::int32_t StalledMedia = 16;
        struct Snapshot
        {
            OsmiumClientStats stats{};
            std::string hostStatus;
            std::string systemDisplay;
            std::string endReason;
            std::optional<AuxTransferProgress> transferProgress;
            std::optional<AuxTransferProgress> clipboardOutgoing, clipboardIncoming;
            std::uint64_t clipboardRevision{};
            std::uint64_t transferRevision{};
            // Signaling relay quota is per session; the client window reads it with the rest of this snapshot.
            // 中继码率上限属于单个会话，和该会话的统计快照一起交给窗口读取。
            int relayBitrateLimitKbps{16000};
            bool firstFrame{};
            int cursorShape{ -1 };
            int cursorImageShape{ -1 }, cursorImageWidth{}, cursorImageHeight{}, cursorImageHotX{}, cursorImageHotY{};
            bool cursorImageHasColor{};
            std::uint64_t cursorImageRevision{};
            std::shared_ptr<std::vector<std::uint8_t> const> cursorImage;
        };

        EmbeddedClientSession(Engine& engine, std::wstring id, std::wstring deviceId,
                              Engine::Transport transport, Engine::ClientProfile profile, OsmiumSettings preferences, bool viewOnly,
                              std::shared_ptr<std::atomic_bool> automaticFallback = {}, std::wstring hostName = {})
            : engine_(engine), id_(std::move(id)), deviceId_(std::move(deviceId)), hostName_(std::move(hostName)),
            transport_(std::move(transport)),
            profile_(std::move(profile)), preferences_(std::move(preferences)), viewOnly_(viewOnly),
            automaticFallback_(automaticFallback ? std::move(automaticFallback) :
                               std::make_shared<std::atomic_bool>(preferences_.AutomaticRelayFallback))
        {
        }

        EmbeddedClientSession(EmbeddedClientSession const&) = delete;
        EmbeddedClientSession& operator=(EmbeddedClientSession const&) = delete;

        bool Register()
        {
            std::scoped_lock lock(registryMutex_);
            auto& entry = sessions_[id_];
            if (entry.lock()) return false;
            entry = shared_from_this();
            return true;
        }

        static std::shared_ptr<EmbeddedClientSession> Find(std::wstring_view id)
        {
            std::scoped_lock lock(registryMutex_);
            const auto found = sessions_.find(id);
            if (found == sessions_.end()) return nullptr;
            auto session = found->second.lock();
            if (!session) sessions_.erase(found);
            return session;
        }

        void Unregister() noexcept
        {
            std::scoped_lock lock(registryMutex_);
            const auto found = sessions_.find(id_);
            if (found != sessions_.end() && found->second.lock().get() == this) sessions_.erase(found);
        }

        std::wstring const& Id() const noexcept
        {
            return id_;
        }
        std::wstring const& DeviceId() const noexcept
        {
            return deviceId_;
        }
        std::wstring const& HostName() const noexcept
        {
            return hostName_.empty() ? deviceId_ : hostName_;
        }
        bool IsLan() const noexcept
        {
            return deviceId_.starts_with(L"lan:");
        }
        Engine::ClientProfile const& Profile() const noexcept
        {
            return profile_;
        }
        OsmiumSettings const& Preferences() const noexcept
        {
            return preferences_;
        }
        bool ViewOnly() const noexcept
        {
            return viewOnly_;
        }
        bool StopRequested() const noexcept
        {
            return stopRequested_.load(std::memory_order_acquire);
        }

        std::int32_t PollRecovery(bool visible)
        {
            std::scoped_lock lock(handleMutex_);
            if (!handle_ || phase_ != Phase::Running || StopRequested()) return 0;
            return engine_.CallEmbedded<decltype(&Osmium_ClientPollRecovery)>(
                "Osmium_ClientPollRecovery", handle_, visible ? 1 : 0);
        }

        std::int32_t LocalMicState()
        {
            std::scoped_lock lock(handleMutex_);
            if (viewOnly_ || !handle_ || phase_ != Phase::Running || StopRequested()) return 0;
            return engine_.CallEmbedded<decltype(&Osmium_ClientGetMicState)>("Osmium_ClientGetMicState", handle_);
        }

        bool DesktopPairDisplayed()
        {
            std::scoped_lock lock(handleMutex_);
            return handle_ && phase_ == Phase::Running && !StopRequested() &&
                engine_.CallEmbedded<decltype(&Osmium_ClientIsDesktopPairDisplayed)>(
                    "Osmium_ClientIsDesktopPairDisplayed", handle_) != 0;
        }

        void SetAutomaticRelayFallback(bool enabled)
        {
            automaticFallback_->store(enabled, std::memory_order_release);
            engine_.SetAutomaticRelayFallback(transport_, enabled);
        }

        void AttachAux(std::shared_ptr<AuxTransferChannel> const& channel)
        {
            {
                std::scoped_lock lock(auxMutex_);
                aux_ = channel;
            }
            channel->SetProgressHandler([weak = weak_from_this()](AuxTransferProgress const& progress)
                                        {
                                            const bool clipboard = progress.TransferType == AuxTransferType::ClipboardRaw ||
                                                (progress.TransferType == AuxTransferType::FileClipboard && progress.IsClipboardOperation);
                                            if (!clipboard && progress.TransferType != AuxTransferType::FileBatch &&
                                                progress.TransferType != AuxTransferType::FileWorkspaceData) return;
                                            if (auto self = weak.lock())
                                            {
                                                try
                                                {
                                                    std::scoped_lock lock(self->snapshotMutex_);
                                                    if (clipboard)
                                                    {
                                                        auto& state = progress.IsOutgoing ? self->snapshot_.clipboardOutgoing : self->snapshot_.clipboardIncoming;
                                                        state = progress;
                                                        ++self->snapshot_.clipboardRevision;
                                                    }
                                                    else
                                                    {
                                                        self->snapshot_.transferProgress = progress;
                                                        ++self->snapshot_.transferRevision;
                                                    }
                                                }
                                                catch (...)
                                                {
                                                }
                                            }
                                        });
        }

        std::optional<AuxFeatureState> ReadAuxFeatures() const
        {
            std::shared_ptr<AuxTransferChannel> channel;
            {
                std::scoped_lock lock(auxMutex_); channel = aux_.lock();
            }
            return channel ? std::optional{ channel->ReadFeatures() } : std::nullopt;
        }

        void SetAuxFeatures(bool clipboard, bool files)
        {
            std::shared_ptr<AuxTransferChannel> channel;
            {
                std::scoped_lock lock(auxMutex_); channel = aux_.lock();
            }
            if (!channel || StopRequested()) return;
            auto config = channel->ReadFeatures().Local;
            config.SharedClipboardEnabled = clipboard;
            config.FileTransferEnabled = files;
            channel->SendFeatureConfig(config);
        }

        Snapshot ReadSnapshot() const
        {
            std::scoped_lock lock(snapshotMutex_);
            return snapshot_;
        }

        void SetInitialTransportRoute(int route)
        {
            std::scoped_lock lock(snapshotMutex_);
            snapshot_.stats.transportRoute = route;
        }

        void SetRelayBitrateLimitKbps(int value)
        {
            if (value < 1 || value > 100'000) return;
            std::scoped_lock lock(snapshotMutex_);
            snapshot_.relayBitrateLimitKbps = value;
        }

        bool Start(void* panel, int width, int height, float scale)
        {
            std::unique_lock lock(handleMutex_);
            if (phase_ != Phase::Pending || StopRequested()) return false;
            phase_ = Phase::Starting;
            try
            {
                OsmiumClientContextCallbacks callbacks{};
                callbacks.context = this;
                callbacks.onStarted = &OnStarted;
                callbacks.onStatsUpdated = &OnStats;
                callbacks.onEnded = &OnEnded;
                callbacks.onStatusJson = &OnStatus;
                if (!viewOnly_) callbacks.onAuxData = &OnAuxData;
                callbacks.onCursorShape = &OnCursor;
                callbacks.onCursorImage = &OnCursorImage;
                auto config = profile_;
                config.showPerformanceOverlay = false;
                handle_ = engine_.StartClientEmbedded(transport_, panel, width, height, scale, config, callbacks, viewOnly_);
                if (handle_)
                {
                    phase_ = Phase::Running;
                    return true;
                }
            }
            catch (...)
            {
                if (handle_)
                {
                    phase_ = Phase::Running;
                    lock.unlock();
                    Finish();
                    return false;
                }
            }
            phase_ = Phase::Finished;
            stopRequested_.store(true, std::memory_order_release);
            lock.unlock();
            finished_.notify_all();
            firstFrameChanged_.notify_all();
            return false;
        }

        // Never call StopClientEmbedded on a native callback thread: it joins those threads.
        void RequestStop() noexcept
        {
            stopRequested_.store(true, std::memory_order_release);
            firstFrameChanged_.notify_all();
            std::scoped_lock lock(handleMutex_);
            if (phase_ == Phase::Pending)
            {
                phase_ = Phase::Finished;
                finished_.notify_all();
            }
        }

        // Must run on the window dispatcher because native shutdown detaches the SwapChainPanel.
        void Finish() noexcept
        {
            stopRequested_.store(true, std::memory_order_release);
            firstFrameChanged_.notify_all();
            void* handle{};
            {
                std::scoped_lock lock(handleMutex_);
                if (phase_ == Phase::Finished || phase_ == Phase::Stopping) return;
                phase_ = Phase::Stopping;
                handle = std::exchange(handle_, nullptr);
            }
            if (handle)
            {
                try
                {
                    engine_.CallEmbedded<decltype(&Osmium_StopClientEmbedded)>("Osmium_StopClientEmbedded", handle);
                }
                catch (...)
                {
                }
            }
            {
                std::scoped_lock lock(handleMutex_);
                phase_ = Phase::Finished;
            }
            finished_.notify_all();
        }

        bool WaitUntilFinished(std::stop_token stop = {})
        {
            std::unique_lock lock(handleMutex_);
            return finished_.wait(lock, stop, [this]
                                  {
                                      return phase_ == Phase::Finished;
                                  });
        }

        bool WaitForFirstFrame(std::stop_token stop, std::chrono::steady_clock::time_point deadline)
        {
            std::unique_lock lock(snapshotMutex_);
            firstFrameChanged_.wait_until(lock, stop, deadline,
                                          [this]
                                          {
                                              return snapshot_.firstFrame || StopRequested();
                                          });
            return snapshot_.firstFrame;
        }

        template <typename Function, typename... Args>
        void Invoke(char const* name, Args&&... args)
        {
            std::scoped_lock lock(handleMutex_);
            if (handle_ && phase_ == Phase::Running && !StopRequested())
                engine_.CallEmbedded<Function>(name, handle_, std::forward<Args>(args)...);
        }

        bool SendAux(std::span<std::uint8_t const> data)
        {
            if (viewOnly_ || data.empty() || data.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) return false;
            std::scoped_lock lock(handleMutex_);
            return handle_ && phase_ == Phase::Running && !StopRequested() &&
                engine_.CallEmbedded<decltype(&Osmium_ClientSendAuxData)>("Osmium_ClientSendAuxData",
                                                                          handle_, data.data(), static_cast<int>(data.size())) != 0;
        }

    private:
        enum class Phase
        {
            Pending, Starting, Running, Stopping, Finished
        };

        static void OnStarted(void* context, std::int32_t width, std::int32_t height, char const*, char const*) noexcept
        {
            if (auto* self = static_cast<EmbeddedClientSession*>(context))
            {
                {
                    std::scoped_lock lock(self->snapshotMutex_);
                    self->snapshot_.stats.videoWidth = width;
                    self->snapshot_.stats.videoHeight = height;
                    self->snapshot_.firstFrame = true;
                }
                self->firstFrameChanged_.notify_all();
            }
        }

        static void OnStats(void* context, OsmiumClientStats const* stats) noexcept
        {
            if (!stats) return;
            if (auto* self = static_cast<EmbeddedClientSession*>(context))
            {
                bool firstFrame{};
                {
                    std::scoped_lock lock(self->snapshotMutex_);
                    self->snapshot_.stats = *stats;
                    firstFrame = stats->renderedFrames > 0 && !self->snapshot_.firstFrame;
                    if (firstFrame) self->snapshot_.firstFrame = true;
                }
                if (firstFrame) self->firstFrameChanged_.notify_all();
            }
        }

        static void OnEnded(void* context, std::int32_t, char const* message) noexcept
        {
            if (auto* self = static_cast<EmbeddedClientSession*>(context))
            {
                try
                {
                    std::scoped_lock lock(self->snapshotMutex_);
                    self->snapshot_.endReason = message ? message : "Remote session ended";
                }
                catch (...)
                {
                }
                // Native shutdown can be waiting for this callback to return.
                self->stopRequested_.store(true, std::memory_order_release);
                self->firstFrameChanged_.notify_all();
            }
        }

        static void OnStatus(void* context, char const* json) noexcept
        {
            if (!json) return;
            if (auto* self = static_cast<EmbeddedClientSession*>(context))
            {
                try
                {
                    std::scoped_lock lock(self->snapshotMutex_);
                    if (std::string_view(json).starts_with("{\"systemDisplay\":")) self->snapshot_.systemDisplay = json;
                    else self->snapshot_.hostStatus = json;
                }
                catch (...)
                {
                }
            }
        }

        static void OnCursor(void* context, std::int32_t shape) noexcept
        {
            if (auto* self = static_cast<EmbeddedClientSession*>(context))
            {
                std::scoped_lock lock(self->snapshotMutex_);
                self->snapshot_.cursorShape = shape;
            }
        }

        static void OnCursorImage(void* context, std::int32_t shape, std::int32_t width, std::int32_t height,
                                  std::int32_t hotX, std::int32_t hotY, std::int32_t hasColor,
                                  std::uint8_t const* pixels, std::int32_t length) noexcept
        {
            if (length < 0 || length > 2 * 1024 * 1024 ||
                (length > 0 && (!pixels || width <= 0 || width > 512 || height <= 0 || height > 512 ||
                                hotX < 0 || hotX >= width || hotY < 0 || hotY >= height))) return;
            if (auto* self = static_cast<EmbeddedClientSession*>(context))
            {
                try
                {
                    std::shared_ptr<std::vector<std::uint8_t> const> image;
                    if (length > 0)
                        image = std::make_shared<std::vector<std::uint8_t> const>(pixels, pixels + length);
                    std::scoped_lock lock(self->snapshotMutex_);
                    self->snapshot_.cursorImageShape = shape;
                    self->snapshot_.cursorImageWidth = width;
                    self->snapshot_.cursorImageHeight = height;
                    self->snapshot_.cursorImageHotX = hotX;
                    self->snapshot_.cursorImageHotY = hotY;
                    self->snapshot_.cursorImageHasColor = hasColor != 0;
                    self->snapshot_.cursorImage = std::move(image);
                    ++self->snapshot_.cursorImageRevision;
                }
                catch (...)
                {
                }
            }
        }

        static void OnAuxData(void* context, std::uint8_t const* data, std::int32_t length) noexcept
        {
            if (!data || length <= 0) return;
            auto* self = static_cast<EmbeddedClientSession*>(context);
            if (!self) return;
            std::shared_ptr<AuxTransferChannel> channel;
            {
                std::scoped_lock lock(self->auxMutex_);
                channel = self->aux_.lock();
            }
            if (!channel) return;
            try
            {
                channel->HandleIncomingPacket(std::span<std::byte const>(
                    reinterpret_cast<std::byte const*>(data), static_cast<std::size_t>(length)));
            }
            catch (...)
            {
            }
        }

        Engine& engine_;
        std::wstring id_;
        std::wstring deviceId_;
        std::wstring hostName_;
        Engine::Transport transport_; // borrowed native handle
        Engine::ClientProfile profile_;
        OsmiumSettings preferences_;
        bool viewOnly_{};
        std::shared_ptr<std::atomic_bool> automaticFallback_;
        std::atomic_bool stopRequested_{};
        std::mutex handleMutex_;
        std::condition_variable_any finished_;
        Phase phase_{ Phase::Pending };
        void* handle_{};
        mutable std::mutex auxMutex_;
        std::weak_ptr<AuxTransferChannel> aux_;
        mutable std::mutex snapshotMutex_;
        std::condition_variable_any firstFrameChanged_;
        Snapshot snapshot_;
        inline static std::mutex registryMutex_;
        inline static std::map<std::wstring, std::weak_ptr<EmbeddedClientSession>, std::less<>> sessions_;
    };
}
