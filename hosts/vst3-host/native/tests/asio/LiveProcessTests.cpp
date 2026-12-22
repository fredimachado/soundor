// Real VST3 processing with a fixture. No audio device or editor required.
#include "LiveProcess.h"
#if defined(__linux__)
    #include "NativeAudio.h"

    #include <thread>
#endif

#include <algorithm>
#include <array>
#include <atomic>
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
    require(argc == 2 || argc == 3, "expected the fixture bundle path");
    auto loop = EventLoop::create(false);
    PluginCallbacks callbacks;
    callbacks.emit = [](const std::string&, const Json&) {};
    Plugin plugin(*loop, false, std::move(callbacks));
    Setup setup;
    constexpr size_t capacity = 128;
    setup.blockSize = capacity;
    setup.inputs = { std::nullopt, BusRequest { .arrangement = std::nullopt, .active = true } };
    plugin.load(argv[1], "Fixture Gain", "", setup);
#if defined(__linux__)
    if (argc == 3)
    {
        // CTest supplies both a packed stereo PCM and a multichannel USB-style PCM.
        const std::filesystem::path file(argv[2]);
        const auto devices = alsaDevices();
        require(devices.size() == 2, "virtual PCM discovery failed");
        for (const auto& device : devices)
        {
            const bool usb = device.name == "soundor_usb";
            require(usb || device.name == "soundor_test", "unexpected PCM");
            require(! usb || device.label == "USB Interface (soundor_usb)", "missing PCM label");
            std::atomic<unsigned> calls { 0 };
            const std::vector<int> expectedRates = usb ? std::vector<int> { 44100, 48000 } : std::vector<int> { 48000 };
            require(device.rates == expectedRates && device.resolveRate(0) == expectedRates.front(),
                    "wrong duplex sample rates");
            bool rejected = false;
            try
            {
                device.resolveRate(96000);
            }
            catch (const std::runtime_error&)
            {
                rejected = true;
            }
            require(rejected, "unsupported rate silently fell back to Auto");
            AlsaStream transport(device, 2, 2, 128, 3);
            require(transport.inputs == 2 && transport.outputs == (usb ? 6 : 2), "wrong hardware channel count");
            require(transport.rate == (usb ? 44100 : 48000) && transport.frames == 128 && transport.buffer == 384
                        && transport.captureBuffer == 384,
                    "ALSA did not negotiate the requested timing");
            transport.start(
                [&](const float* const* in, float** out, size_t frames)
                {
                    if (frames != 128 || in[0][0] != 0.25F || in[1][0] != -0.5F)
                        return false;
                    std::copy_n(in[0], frames, out[0]);
                    std::copy_n(in[1], frames, out[1]);
                    if (++calls == 40)
                        std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    return true;
                });
            for (int n = 0; n < 200 && calls < 64; ++n)
            {
                transport.check();
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            require(calls >= 64 && transport.inputErrors >= 1 && transport.outputErrors >= (usb ? 2U : 1U),
                    "ALSA did not resume after capture and playback xruns");
            require(transport.primedFrames == 384, "ALSA did not retain playback headroom after an underrun");
            require(transport.overBudget > 0 && transport.peakRenderMs >= 4.0F && transport.peakReadMs > 0,
                    "ALSA did not report the slow render block or capture timing");
        }
        {
            AudioSettings saved { .driver = "soundor_usb", .input = 2, .frames = 128, .alsaRate = 44100 };
            saveSettings(file, saved);
            NativeAudio audio(plugin, file);
            audio.initialize();
            // Leave a different saved route so any write by the test is visible.
            saved.frames = 256;
            saved.alsaRate = 48000;
            saveSettings(file, saved);
            require(setenv("SOUNDOR_TEST_EXPECT_SILENCE", "1", 1) == 0, "Failed to arm the test PCM");
            audio.testDevice();
            for (int n = 0; n < 200 && audio.processedBlocks() < 64; ++n)
            {
                audio.poll();
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            audio.stop();
            unsetenv("SOUNDOR_TEST_EXPECT_SILENCE");
            require(! audio.confirmed() && audio.processedBlocks() >= 64, "Silent test failed or confirmed a session");
            require(std::get<AudioSettings>(readSettings(file)) == saved, "Silent test changed the saved route");
        }
        // Recall an explicit 48 kHz override, Auto on dual-rate USB, then Auto on a 48 kHz-only PCM.
        for (int periods : { 2, 3, 4 })
        {
            const bool stereo = periods == 4;
            AudioSettings saved { .driver = stereo ? "soundor_test" : "soundor_usb",
                                  .input = stereo ? 1 : 2,
                                  .frames = stereo ? 256 : 128,
                                  .stereoInput = stereo,
                                  .alsaPeriods = periods,
                                  .alsaRate = periods == 2 ? 48000 : 0 };
            saveSettings(file, saved);
            NativeAudio audio(plugin, file);
            audio.initialize();
            for (int n = 0; n < 200 && audio.processedBlocks() < 64; ++n)
            {
                audio.poll();
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            audio.stop();
            require(audio.confirmed() && audio.processedBlocks() >= 64, "ALSA stream failed to sustain processing");
            require(plugin.setup().sampleRate == (periods == 3 ? 44100 : 48000), "wrong plugin sample rate");
            require(std::get<AudioSettings>(readSettings(file)) == saved, "ALSA routing changed");
        }
        return 0;
    }
#endif
    LiveProcess live(plugin);

    std::array<float, capacity> left {}, right {}, outLeft {}, outRight {};
    left.fill(0.5F);
    right.fill(-0.25F);
    const std::array<const float*, 2> inputs { left.data(), right.data() };
    const std::array outputs { outLeft.data(), outRight.data() };
    {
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
    }

    for (const int in : { 1, 2 })
    {
        for (const int out : { 1, 2 })
        {
            const LiveLayout layout { .inputs = in, .outputs = out };
            layout.configure(plugin, setup, false);
            require(plugin.mainInputChannels() == in && plugin.mainOutputChannels() == out, "wrong fixture layout");
            LiveProcess routed(plugin);
            const std::scoped_lock processing(plugin.processing());
            for (const size_t width : { 1U, 2U })
            {
                const auto selected = std::span(inputs).first(width);
                plugin.editParameter(1, 0.5);
                outLeft.fill(0);
                outRight.fill(0);
                counting = true;
                const bool ok = routed.process(selected, outputs, 17);
                counting = false;
                require(ok && heapOperations == 0, "routing failed or allocated on the processing thread");
                const bool stereo = width == 2 && in == 2 && out == 2;
                const float mono = width == 1 ? 0.5F : 0.125F;
                for (size_t i = 0; i < 17; ++i)
                {
                    require(outLeft[i] == (stereo ? 0.5F : mono), "wrong left routing");
                    require(outRight[i] == (stereo ? -0.25F : mono), "wrong right routing");
                }
                require(outLeft[17] == 0 && outRight[17] == 0, "wrote past a short block");
            }
        }
    }
    const LiveLayout guitar { .inputs = 1, .outputs = 2 };
    guitar.configure(plugin, setup, false);
    const auto original = LiveLayout::current(plugin);
    original.configure(plugin, setup, true);
    require(plugin.mainInputChannels() == 2 && plugin.mainOutputChannels() == 2,
            "stereo input did not select stereo buses");
    original.configure(plugin, setup, false);
    require(plugin.mainInputChannels() == 1 && plugin.mainOutputChannels() == 2,
            "mono input did not restore the original layout");
    require(! LiveLayout { .inputs = 0, .outputs = 2 }.supported()
                && ! LiveLayout { .inputs = 2, .outputs = 6 }.supported(),
            "unsupported layout accepted");
    return 0;
}
catch (const std::exception& error)
{
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
}
