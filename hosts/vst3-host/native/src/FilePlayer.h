#pragma once

#include <string>

namespace soundor::vst3host
{
    /** Run the Windows development host without a protocol client.
        The packaging check only loads the default VST3 setup. */
    int runFilePlayer(const std::string& bundle, bool check);
} // namespace soundor::vst3host
