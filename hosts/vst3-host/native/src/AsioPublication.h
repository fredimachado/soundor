// Shared lock-free final driver output publication gate used by both the
// generated private PortAudio ASIO backend and hardware-free unit tests.
#pragma once

namespace soundor::vst3host
{
    /** Final output-handoff gate executed on the fully converted actual driver
        output buffer immediately before optional ASIOOutputReady(). On a
        generation mismatch it clears every output channel via `clearOutputs`
        (even when PortAudio's buffer processor emitted previously queued
        samples without invoking the plugin callback, and regardless of
        `postOutput`). Returns true when the generation matched. */
    template <class CurrentGeneration, class ClearOutputs, class OutputReady>
    bool finalizeDriverOutputPublication(unsigned long expectedGeneration, CurrentGeneration&& currentGeneration,
                                         bool postOutput, ClearOutputs&& clearOutputs,
                                         OutputReady&& outputReady) noexcept
    {
        const bool current = (currentGeneration() == expectedGeneration);
        if (! current)
            clearOutputs();
        if (postOutput)
            outputReady();
        return current;
    }
} // namespace soundor::vst3host
