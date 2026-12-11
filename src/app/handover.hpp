#pragma once

// Updates without interruption (livemotion): the scope's side of mxl-handover
// (third_party/mxl_handover, vendored from https://github.com/livemotionch/mxl-handover, which
// describes the contract).
// The state machine, the start-up check, the routes and the control guard are the header's. What
// is the scope's: the snapshot a frozen scope hands over (its settings, its route), loading it
// into a standby, and which output flow a standby takes over. The writer asks
// Handover::writes per output grain (src/mxlio/io.cpp).

#include "app/state.hpp"
#include "config/store.hpp"

#include <mxl_handover/mxl_handover.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace scopes
{
// What a frozen scope hands to the standby.
struct HandoverSnapshot
{
    // The version of the scope that handed over (for the log).
    std::string version;
    // The settings: the config file's layer and the live values of keys its environment sets
    // (ConfigStore::Layers).
    ConfigStore::Layers settings;
    // The receiver's IS-05 connection (the route).
    Route route;
    // The output flow it writes: a standby writes the same flow (the rate follows the input).
    std::string outputFlowId;
    Rate outputRate;
};

[[nodiscard]] std::string encodeSnapshot(HandoverSnapshot const& snapshot);
// nullopt and `error` set when the text is no snapshot.
[[nodiscard]] std::optional<HandoverSnapshot> decodeSnapshot(std::string const& text, std::string& error);

// The id of an output flow in `domainDir` another process writes (holds its writer lock), or
// empty: nobody. A standby takes over the flow whose rate follows the input, so it does not know
// the id at start; the output domain is the scope's own.
[[nodiscard]] std::string heldOutputFlow(std::string const& domainDir);

// The scope as an mxl-handover function. The hooks are main.cpp's (the media threads, NMOS).
class ScopesFunction final : public mxl_handover::Function
{
public:
    struct Hooks
    {
        // The output grain the writer is at, and its rate.
        std::function<std::uint64_t()> grainIndex;
        std::function<Rate()> grainRate;
        // The output flow a frozen scope writes (id, rate).
        std::function<std::pair<std::string, Rate>()> outputFlow;
        // A standby takes over a snapshot: write this flow (id, rate) with these output settings
        // once ready. Answers why it cannot (another format: another flow id), else empty.
        std::function<std::string(std::string const&, Rate, OutputSettings const&)> takeOutput;
        // The settings changed (Api::applied): the display and output settings, the log level.
        std::function<void(Config const&)> applied;
        std::function<void()> registerNmos;
    };

    ScopesFunction(ConfigStore& store, AppState& state, std::mutex& controlMu, Hooks hooks);

    [[nodiscard]] std::string version() const override;
    [[nodiscard]] std::uint64_t grain_index() const override;
    [[nodiscard]] std::pair<std::uint32_t, std::uint32_t> grain_rate() const override;
    // Nothing moves in a scope: a settings change or a route applies at once.
    [[nodiscard]] bool busy() const override
    {
        return false;
    }
    std::optional<std::string> snapshot(std::function<void()> const& freeze, mxl_handover::Busy& busy) override;
    mxl_handover::Loaded load(std::string const& snapshot) override;
    void register_nmos() override;

private:
    ConfigStore& store_;
    AppState& state_;
    std::mutex& controlMu_;
    Hooks hooks_;
};
} // namespace scopes
