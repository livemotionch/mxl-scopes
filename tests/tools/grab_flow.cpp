// mxl-scopes-grab: reads every grain of a flow for a while and prints one line per grain index,
// `index hash flags` (FNV-1a 64 of the payload, hex; flags 0 is a complete valid grain), or
// `index missing` when the grain never came (or another grain is in its slot). For the handover
// test (tests/integration/handover.py): no output grain may be missing across the switch.
#include <mxl/flow.h>
#include <mxl/mxl.h>
#include <mxl/time.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>

int main(int argc, char** argv)
{
    std::string domain;
    std::string flow;
    double seconds = 5;
    for (int i = 1; i + 1 < argc; i += 2)
    {
        std::string const name = argv[i];
        if (name == "--domain")
        {
            domain = argv[i + 1];
        }
        else if (name == "--flow")
        {
            flow = argv[i + 1];
        }
        else if (name == "--seconds")
        {
            seconds = std::stod(argv[i + 1]);
        }
    }
    if (domain.empty() || flow.empty())
    {
        std::cerr << "usage: mxl-scopes-grab --domain DIR --flow UUID [--seconds 5]\n";
        return 2;
    }
    auto* instance = mxlCreateInstance(domain.c_str(), nullptr);
    mxlFlowReader reader = nullptr;
    if (instance == nullptr || mxlCreateFlowReader(instance, flow.c_str(), nullptr, &reader) != MXL_STATUS_OK)
    {
        std::cerr << "cannot read flow " << flow << " of " << domain << "\n";
        return 1;
    }
    mxlFlowInfo info{};
    mxlFlowReaderGetInfo(reader, &info);
    mxlRational const rate = info.config.common.grainRate;
    std::uint64_t index = info.runtime.headIndex;
    auto const grains = static_cast<std::uint64_t>(seconds * rate.numerator / rate.denominator);
    for (std::uint64_t n = 0; n < grains; ++n, ++index)
    {
        mxlGrainInfo grain{};
        std::uint8_t* payload = nullptr;
        // Wait up to two grain times past the grain's time for it to be complete.
        auto const deadline = mxlIndexToTimestamp(&rate, index + 2);
        mxlStatus status = MXL_ERR_TIMEOUT;
        while (true)
        {
            auto const now = mxlGetTime();
            auto const timeout = deadline > now ? deadline - now : 0;
            status = mxlFlowReaderGetGrain(reader, index, timeout, &grain, &payload);
            if (status == MXL_STATUS_OK && grain.validSlices < grain.totalSlices && mxlGetTime() < deadline)
            {
                continue;
            }
            if ((status == MXL_ERR_OUT_OF_RANGE_TOO_EARLY || status == MXL_ERR_TIMEOUT) && mxlGetTime() < deadline)
            {
                continue;
            }
            break;
        }
        if (status != MXL_STATUS_OK || payload == nullptr || grain.index != index)
        {
            std::printf("%llu missing %d\n", static_cast<unsigned long long>(index), static_cast<int>(status));
            std::fflush(stdout);
            continue;
        }
        std::uint64_t hash = 1469598103934665603ull;
        for (std::uint32_t i = 0; i < grain.grainSize; ++i)
        {
            hash = (hash ^ payload[i]) * 1099511628211ull;
        }
        unsigned const flags = grain.flags | (grain.validSlices < grain.totalSlices ? 0x100u : 0u);
        std::printf("%llu %016llx %u\n", static_cast<unsigned long long>(index), static_cast<unsigned long long>(hash), flags);
        std::fflush(stdout);
    }
    mxlReleaseFlowReader(instance, reader);
    mxlDestroyInstance(instance);
    return 0;
}
