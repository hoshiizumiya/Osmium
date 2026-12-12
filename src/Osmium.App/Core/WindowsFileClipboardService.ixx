export module Osmium.Core.WindowsFileClipboardService;

import std;
import Osmium.Core.AuxTransferChannel;

export namespace Osmium::Core
{
    class WindowsFileClipboardService final
    {
    public:
        WindowsFileClipboardService(std::weak_ptr<AuxTransferChannel> channel, bool isController, bool outgoingAllowed = true, bool images = true);
        ~WindowsFileClipboardService();
        WindowsFileClipboardService(WindowsFileClipboardService const&) = delete;
        WindowsFileClipboardService& operator=(WindowsFileClipboardService const&) = delete;

        void SetSessionWindowHandle(std::uintptr_t window);
        void RememberClipboardOnDeactivation();
        void RememberClipboardWrite(std::uint32_t sequence);
        void SetImageSync(bool enabled);
        std::optional<std::uint32_t> IncomingClipboardSequence();
        bool PublishSelection();
        bool HandleMessage(std::span<std::byte const> message, std::optional<std::uint32_t> expectedSequence);
        void Stop() noexcept;

    private:
        struct Impl;
        std::shared_ptr<Impl> impl_;
    };
}
