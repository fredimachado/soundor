#pragma once

#include <functional>

struct ImGuiIO;

namespace soundor::vst3host
{
    // Observes only this window's host controls. Events still reach AppKit.
    class MacHostPointer
    {
    public:
        MacHostPointer(void* editor, ImGuiIO& io, std::function<void()> invalidate);
        ~MacHostPointer();
        MacHostPointer(const MacHostPointer&) = delete;
        MacHostPointer& operator=(const MacHostPointer&) = delete;
        bool installed() const { return monitor_ != nullptr; }

    private:
        void* monitor_ = nullptr;
        bool dragging_ = false;
    };
} // namespace soundor::vst3host
