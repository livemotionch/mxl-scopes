#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "config/config.hpp"
#include "preview/plan.hpp"
#include "scope/measure.hpp"
#include "scope/settings.hpp"
#include "scope/webtrace.hpp"

namespace scopes
{
// The one input route (SPECIFICATION §6), from IS-05 or routes.json.
struct Route
{
    bool enable = false;
    std::string domainId;
    std::string flowId;
    std::string senderId;
    [[nodiscard]] bool operator==(Route const&) const = default;
};

struct InputView
{
    // not_routed, waiting, running, holding, no_signal, format_mismatch (§10).
    std::string state = "not_routed";
    std::string reason;
    Route route;
    std::string label;
    std::string mediaType;
    int width = 0;
    int height = 0;
    int rateNum = 0;
    int rateDen = 1;
    bool interlaced = false;
    std::string colorimetry;
    bool colorimetryWarning = false;
    std::uint64_t grains = 0;
    std::uint64_t resyncs = 0;
    double latencyMs = 0;
};

struct OutputView
{
    std::string flowId;
    std::string domainId;
    int width = 0;
    int height = 0;
    int rateNum = 0;
    int rateDen = 1;
    bool key = false;
    bool writing = false;
    std::uint64_t frames = 0;
    std::uint64_t late = 0;
    std::uint64_t missed = 0;
    // The mode of the picture on the output (a change shows at the next update).
    std::string mode;
};

struct RendererView
{
    std::uint64_t updates = 0;
    std::uint64_t skipped = 0;
    std::uint64_t torn = 0;
    double updateHz = 0;
    double analyseMs = 0;
    // Thread CPU time of the same analyse step: far below analyseMs means the thread waited for
    // the core (another thread on it), equal means the core itself was slow.
    double analyseCpuMs = 0;
    double renderMs = 0;
    std::uint64_t lastIndex = 0;
    // The line step in use (SCOPES_LINE_STEP).
    int lineStep = 1;
};

// The latest scope picture for GET /api/v1/snapshot.png (packed v210).
struct Snapshot
{
    int width = 0;
    int height = 0;
    std::uint64_t update = 0;
    std::vector<std::uint8_t> v210;
    // The key plane of a video/v210a output, else empty.
    std::vector<std::uint8_t> key;
};

// State shared by the media threads, the API and the NMOS node. Each thread writes its own part.
class AppState
{
public:
    explicit AppState(DisplaySettings settings);

    [[nodiscard]] std::shared_ptr<DisplaySettings const> settings() const;
    void setSettings(DisplaySettings settings);
    // The output flow settings (SCOPES_OUTPUT_FORMAT, _RATE, _KEY), live with a new flow id.
    [[nodiscard]] OutputSettings outputSettings() const;
    void setOutputSettings(OutputSettings output);

    [[nodiscard]] Route route() const;
    // Applies and persists the route (IS-05 or the restored routes.json).
    void setRoute(Route route);

    [[nodiscard]] InputView input() const;
    void setInput(InputView view);
    [[nodiscard]] OutputView output() const;
    void setOutput(OutputView view);
    [[nodiscard]] RendererView renderer() const;
    void setRenderer(RendererView view);

    // The WebRTC preview's publish state (§2.5).
    void setPreview(PreviewStatus preview);
    [[nodiscard]] PreviewStatus preview() const;
    // The measurements of the latest update (§4.7).
    void setMeasurements(Measurements measurements);
    [[nodiscard]] Measurements measurements() const;
    void setSnapshot(std::shared_ptr<Snapshot const> snapshot);
    [[nodiscard]] std::shared_ptr<Snapshot const> snapshot() const;

    // The web trace (livemotion): the renderer captures it for the profiles (kWebProfiles) that
    // WS /api/v1/traces has subscribers of; the web thread waits for the next ones, encodes and
    // sends them.
    void setWebSubscribers(std::size_t profile, int n)
    {
        if (profile < webSubscribers_.size())
        {
            webSubscribers_[profile].store(n);
        }
    }
    [[nodiscard]] std::vector<WebProfile> webProfiles() const
    {
        std::vector<WebProfile> out;
        for (std::size_t i = 0; i < kWebProfiles.size(); ++i)
        {
            if (webSubscribers_[i].load() > 0)
            {
                out.push_back(kWebProfiles[i]);
            }
        }
        return out;
    }
    // Every trace of one update (the same `update`, one per profile).
    void setWebTraces(std::uint64_t update, std::vector<std::shared_ptr<WebTrace const>> traces);
    // The traces of the newest update after `after` (and that update), or none after `timeout`.
    [[nodiscard]] std::pair<std::uint64_t, std::vector<std::shared_ptr<WebTrace const>>> waitWebTraces(std::uint64_t after, std::chrono::milliseconds timeout) const;

    void beatRenderer(std::uint64_t taiNs);
    void beatWriter(std::uint64_t taiNs);
    [[nodiscard]] std::uint64_t rendererBeat() const;
    [[nodiscard]] std::uint64_t writerBeat() const;
    void setNmosUp(bool up);
    [[nodiscard]] bool nmosUp() const;

private:
    mutable std::mutex mutex_;
    std::shared_ptr<DisplaySettings const> settings_;
    OutputSettings outputSettings_;
    Route route_;
    InputView input_;
    OutputView output_;
    RendererView renderer_;
    std::shared_ptr<Snapshot const> snapshot_;
    std::array<std::atomic<int>, kWebProfiles.size()> webSubscribers_{};
    std::uint64_t webUpdate_ = 0;
    std::vector<std::shared_ptr<WebTrace const>> webTraces_;
    mutable std::condition_variable webCv_;
    Measurements measurements_;
    PreviewStatus preview_;
    std::uint64_t rendererBeat_ = 0;
    std::uint64_t writerBeat_ = 0;
    bool nmosUp_ = false;
};

// routes.json in the state directory (§6): {"routes":[{"input":1,"video":true,...}]}.
std::optional<Route> loadRoute(std::string const& stateDir);
bool saveRoute(std::string const& stateDir, Route const& route);
std::string routeJson(Route const& route);
} // namespace scopes
