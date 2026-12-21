// Real VST3 processing with a fixture. No audio device or editor required.
#include "LiveProcess.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <new>

namespace
{
    // Count ordinary C++ heap operations in the host on this thread only.
    // The plugin DLL and the driver have their own allocation paths.
    thread_local bool counting = false;
    thread_local size_t heapOperations = 0;

    void require(bool ok, const char* message)
    {
        if (! ok)
            throw std::runtime_error(message);
    }
} // namespace

void* operator new(std::size_t size)
{
    if (counting)
        ++heapOperations;
    if (auto* memory = std::malloc(std::max<size_t>(size, 1)))
        return memory;
    throw std::bad_alloc();
}

void operator delete(void* block) noexcept
{
    if (counting && block != nullptr)
        ++heapOperations;
    std::free(block);
}

void operator delete(void* block, std::size_t) noexcept
{
    ::operator delete(block);
}

int main(int argc, char** argv)
try
{
    using namespace soundor::vst3host;
    require(argc == 2, "expected the fixture bundle path");
    auto loop = EventLoop::create(false);
    PluginCallbacks callbacks;
    callbacks.emit = [](const std::string&, const Json&) {};
    Plugin plugin(*loop, false, std::move(callbacks));
    Setup setup;
    constexpr size_t capacity = 128;
    setup.blockSize = capacity;
    setup.inputs = { std::nullopt, BusRequest { .active = true } };
    plugin.load(argv[1], "Fixture Gain", "", setup);
    LiveProcess live(plugin);

    std::array<float, capacity> left {}, right {}, outLeft {}, outRight {};
    left.fill(0.5F);
    right.fill(-0.25F);
    const std::array<const float*, 2> inputs { left.data(), right.data() };
    const std::array outputs { outLeft.data(), outRight.data() };
    const std::scoped_lock processing(plugin.processing());
    require(! live.process(inputs, outputs, capacity + 1), "accepted oversized block");
    require(! live.process(inputs, outputs, 0), "accepted empty block");
    require(! live.process({}, outputs, capacity), "accepted mismatched input layout");
    require(! live.process(inputs, {}, capacity), "accepted mismatched output layout");

    for (size_t block = 0; block < 100; ++block)
    {
        const auto frames = block % 2 == 0 ? capacity : 17;
        // Fixture Gain multiplies by twice the last normalized edit and adds
        // the active sidechain (which the live host must supply as silence).
        if (block % 3 == 0)
        {
            for (int i = 0; i < 32; ++i)
                plugin.editParameter(1, 0.0);
            plugin.editParameter(1, block % 2 == 0 ? 0.25 : 0.75);
        }
        outLeft.fill(0);
        outRight.fill(0);
        counting = true;
        const bool ok = live.process(inputs, outputs, frames);
        counting = false;
        require(ok, "process failed");
        require(heapOperations == 0, "ordinary new/delete in live processing");
        const float scale = (block / 3) % 2 == 0 ? 0.5F : 1.5F;
        for (size_t i = 0; i < capacity; ++i)
        {
            require(outLeft[i] == (i < frames ? 0.5F * scale : 0.0F), "wrong left sample");
            require(outRight[i] == (i < frames ? -0.25F * scale : 0.0F), "wrong right sample");
        }
    }
    return 0;
}
catch (const std::exception& error)
{
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
}
