#include <doctest/doctest.h>

#include "app/handover.hpp"
#include "config/store.hpp"
#include "util/jsonutil.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

using namespace scopes;

namespace
{
std::string tempDir()
{
    auto dir = std::filesystem::temp_directory_path() / ("scopes-handover-" + std::to_string(::getpid()) + "-" + std::to_string(std::rand()));
    std::filesystem::create_directories(dir);
    return dir.string();
}

std::map<std::string, std::string> env(std::string const& dir)
{
    return {{"HOST_ID", "test-host"}, {"NMOS_HOST_ADDRESS", "192.0.2.10"}, {"SCOPES_STATE_DIR", dir}, {"SCOPES_INTENSITY", "100"}};
}

Route someRoute()
{
    return Route{true, "5b0bd0c4-6a3c-4a0c-9a8a-1f1b9b1b0a01", "5b0bd0c4-6a3c-4a0c-9a8a-1f1b9b1b0a02", "5b0bd0c4-6a3c-4a0c-9a8a-1f1b9b1b0a03"};
}

// One scope: its settings, its state and the handover (the HTTP handler's first steps).
struct Side
{
    ConfigStore store;
    AppState state;
    std::mutex controlMu;
    mxl_handover::Handover handover;
    std::string flowSeen;
    Rate rateSeen;
    std::string refuseOutput;
    bool registered = false;
    ScopesFunction function;

    Side(std::map<std::string, std::string> environment, std::string const& file, mxl_handover::Start start)
        : store(std::move(environment))
        , state(DisplaySettings{})
        , handover(start)
        , function(store, state, controlMu,
              ScopesFunction::Hooks{
                  .grainIndex = [] { return std::uint64_t{1000}; },
                  .grainRate = [] { return Rate{50, 1}; },
                  .outputFlow = [] { return std::make_pair(std::string("5b0bd0c4-6a3c-4a0c-9a8a-1f1b9b1b0aff"), Rate{50, 1}); },
                  .takeOutput =
                      [this](std::string const& flowId, Rate rate, OutputSettings const&) {
                          flowSeen = flowId;
                          rateSeen = rate;
                          return refuseOutput;
                      },
                  .applied =
                      [this](Config const& config) {
                          state.setSettings(config.display);
                          state.setOutputSettings(outputSettingsOf(config));
                      },
                  .registerNmos = [this] { registered = true; },
              })
    {
        store.useFile(file);
        state.setSettings(store.effectiveConfig().display);
    }

    mxl_handover::Response call(std::string_view method, std::string_view path, std::string_view body = "{}")
    {
        if (auto r = mxl_handover::guard(handover, method, path); r.handled)
        {
            return r;
        }
        if (auto r = mxl_handover::handle(handover, function, method, path, body); r.handled)
        {
            return r;
        }
        return mxl_handover::Response{true, 200, "{\"ok\":true}", false};
    }
};

std::string snapshotOf(mxl_handover::Response const& frozen)
{
    std::string error;
    auto const root = json::parse(frozen.body, error);
    REQUIRE(error.empty());
    return root.get<picojson::object>().at("snapshot").serialize();
}
} // namespace

TEST_CASE("handover: the snapshot as JSON and back")
{
    HandoverSnapshot in;
    in.version = "1.4.0-lm.2";
    in.settings.file = {{"SCOPES_MODE", "vectorscope"}, {"SCOPES_AFTERGLOW_MS", "300"}};
    in.settings.live = {{"SCOPES_INTENSITY", "250"}};
    in.settings.liveEnv = {{"SCOPES_INTENSITY", "100"}};
    in.route = someRoute();
    in.outputFlowId = "5b0bd0c4-6a3c-4a0c-9a8a-1f1b9b1b0aff";
    in.outputRate = Rate{60000, 1001};
    std::string error;
    auto const out = decodeSnapshot(encodeSnapshot(in), error);
    REQUIRE(out);
    CHECK(error.empty());
    CHECK(out->version == in.version);
    CHECK(out->settings.file == in.settings.file);
    CHECK(out->settings.live == in.settings.live);
    CHECK(out->settings.liveEnv == in.settings.liveEnv);
    CHECK(out->route == in.route);
    CHECK(out->outputFlowId == in.outputFlowId);
    CHECK(out->outputRate == in.outputRate);

    HandoverSnapshot off;
    auto const none = decodeSnapshot(encodeSnapshot(off), error);
    REQUIRE(none);
    CHECK_FALSE(none->route.enable);
    CHECK(none->route.flowId.empty());

    CHECK_FALSE(decodeSnapshot("nope", error));
    CHECK_FALSE(decodeSnapshot("{\"route\":{}}", error));
    CHECK(error == "settings: required");
    CHECK_FALSE(decodeSnapshot("{\"settings\":{},\"route\":{\"flow_id\":\"x\"}}", error));
    CHECK(error == "route.flow_id must be a UUID");
    CHECK_FALSE(decodeSnapshot("{\"settings\":{\"file\":{\"SCOPES_MODE\":3}},\"route\":{}}", error));
}

TEST_CASE("handover: a standby takes over the settings without writing the file")
{
    auto const dir = tempDir();
    auto const file = dir + "/config.json";
    ConfigStore running(env(dir));
    running.useFile(file);
    REQUIRE(std::holds_alternative<ConfigStore::UpdateResult>(running.applyLive({{"SCOPES_MODE", "vectorscope"}, {"SCOPES_INTENSITY", "250"}})));
    auto const layers = running.layers();
    CHECK(layers.file.at("SCOPES_MODE") == "vectorscope");
    CHECK(layers.live.at("SCOPES_INTENSITY") == "250");
    CHECK(layers.liveEnv.at("SCOPES_INTENSITY") == "100");

    // Same environment: everything taken over; the other one's file is not written.
    auto const otherFile = dir + "/other.json";
    ConfigStore standby(env(dir));
    standby.useFile(otherFile);
    std::vector<std::string> dropped;
    auto const result = standby.adopt(layers, &dropped);
    REQUIRE(std::holds_alternative<ConfigStore::UpdateResult>(result));
    CHECK(dropped.empty());
    CHECK(std::get<ConfigStore::UpdateResult>(result).config.display.mode == "vectorscope");
    CHECK(std::get<ConfigStore::UpdateResult>(result).config.display.intensity == 250);
    CHECK(standby.effectiveValue("SCOPES_INTENSITY") == "250");
    CHECK(standby.sourceOf("SCOPES_INTENSITY") == SettingSource::Live);
    CHECK_FALSE(std::filesystem::exists(otherFile));

    // The new environment sets the key otherwise: the environment wins.
    auto changed = env(dir);
    changed["SCOPES_INTENSITY"] = "150";
    ConfigStore other(changed);
    dropped.clear();
    auto const second = other.adopt(layers, &dropped);
    REQUIRE(std::holds_alternative<ConfigStore::UpdateResult>(second));
    CHECK(dropped == std::vector<std::string>{"SCOPES_INTENSITY"});
    CHECK(std::get<ConfigStore::UpdateResult>(second).config.display.intensity == 150);
    CHECK(std::get<ConfigStore::UpdateResult>(second).config.display.mode == "vectorscope");

    // An invalid layer is refused and changes nothing.
    ConfigStore::Layers bad;
    bad.file = {{"SCOPES_MODE", "nope"}};
    CHECK(std::holds_alternative<std::string>(other.adopt(bad)));
    CHECK(other.effectiveValue("SCOPES_MODE") == "vectorscope");
    std::filesystem::remove_all(dir);
}

TEST_CASE("handover: freeze the running scope, load the standby, switch, register")
{
    auto const dir = tempDir();
    Side a(env(dir), dir + "/config.json", mxl_handover::Start::active);
    Side b(env(dir), dir + "/config.json", mxl_handover::Start::standby);
    REQUIRE(std::holds_alternative<ConfigStore::UpdateResult>(a.store.applyLive({{"SCOPES_MODE", "rgb-parade"}, {"SCOPES_INTENSITY", "300"}})));
    a.state.setSettings(a.store.effectiveConfig().display);
    a.state.setRoute(someRoute());

    // A standby refuses control and has nothing to hand over.
    CHECK(b.call("PATCH", "/api/v1/scope").status == 503);
    CHECK(b.call("POST", "/api/v1/handover/freeze").status == 409);
    CHECK(a.call("PATCH", "/api/v1/scope").status == 200);

    auto const frozen = a.call("POST", "/api/v1/handover/freeze", "{\"timeout_ms\":20000}");
    REQUIRE(frozen.status == 200);
    auto const refused = a.call("PATCH", "/api/v1/scope");
    CHECK(refused.status == 503);
    CHECK(refused.retry_after);
    CHECK(a.call("GET", "/api/v1/scope").status == 200);

    auto const loaded = b.call("POST", "/api/v1/handover/load", snapshotOf(frozen));
    REQUIRE(loaded.status == 200);
    CHECK(loaded.body == "{\"warnings\":[]}");
    CHECK(b.state.route() == someRoute());
    CHECK(b.state.settings()->mode == "rgb-parade");
    CHECK(b.state.settings()->intensity == 300);
    CHECK(b.flowSeen == "5b0bd0c4-6a3c-4a0c-9a8a-1f1b9b1b0aff");
    CHECK(b.rateSeen == Rate{50, 1});
    CHECK(b.handover.is_loaded());
    CHECK(b.handover.warms());

    CHECK(a.call("POST", "/api/v1/handover/release", "{\"at\":1050}").status == 200);
    CHECK(b.call("POST", "/api/v1/handover/activate", "{\"at\":1050}").status == 200);
    CHECK(a.handover.writes(1049));
    CHECK_FALSE(a.handover.writes(1050));
    CHECK_FALSE(b.handover.writes(1049));
    CHECK(b.handover.writes(1050));
    CHECK_FALSE(a.handover.owns_state());
    CHECK(b.handover.owns_state());
    CHECK(b.call("POST", "/api/v1/handover/register").status == 200);
    CHECK(b.registered);
    CHECK(b.call("PATCH", "/api/v1/scope").status == 200);
    CHECK(a.call("PATCH", "/api/v1/scope").status == 503);
    std::filesystem::remove_all(dir);
}

TEST_CASE("handover: a standby that would write another flow refuses the state")
{
    auto const dir = tempDir();
    Side a(env(dir), dir + "/config.json", mxl_handover::Start::active);
    Side b(env(dir), dir + "/config.json", mxl_handover::Start::standby);
    a.state.setRoute(someRoute());
    b.refuseOutput = "another output format";
    auto const frozen = a.call("POST", "/api/v1/handover/freeze");
    REQUIRE(frozen.status == 200);
    auto const loaded = b.call("POST", "/api/v1/handover/load", snapshotOf(frozen));
    CHECK(loaded.status == 422);
    CHECK(loaded.body.find("another output format") != std::string::npos);
    CHECK_FALSE(b.handover.is_loaded());
    CHECK_FALSE(b.state.route().enable);
    CHECK(b.call("POST", "/api/v1/handover/activate", "{\"at\":1050}").status == 409);
    // Abort: the running one takes control again.
    CHECK(a.call("POST", "/api/v1/handover/abort").status == 200);
    CHECK(a.call("PATCH", "/api/v1/scope").status == 200);
    std::filesystem::remove_all(dir);
}

// What a scope starts as (main.cpp): Handover::start with its state directory and output domain.
TEST_CASE("handover: start by the presence lock in the state directory or a written output flow")
{
    auto const dir = tempDir();
    auto const state = dir + "/config";
    auto const domain = dir + "/domain";
    std::filesystem::create_directories(domain);
    auto const startAs = [&](char const* asked, mxl_handover::Presence& presence) {
        if (asked != nullptr)
        {
            ::setenv(mxl_handover::env, asked, 1);
        }
        else
        {
            ::unsetenv(mxl_handover::env);
        }
        auto const start = mxl_handover::Handover::start(state, domain, presence);
        ::unsetenv(mxl_handover::env);
        return start;
    };

    // Alone (after a reboot, or the old one gone): active, also when standby was asked.
    {
        mxl_handover::Presence running;
        CHECK(startAs(nullptr, running) == mxl_handover::Start::active);
        CHECK(running.held());
        CHECK(std::filesystem::exists(state + "/" + mxl_handover::presence_file));
        // A running scope that writes no output flow yet (nothing routed, the writer not
        // started): the next one, started with LM_HANDOVER=standby, is a standby.
        mxl_handover::Presence next;
        CHECK(startAs("standby", next) == mxl_handover::Start::standby);
        CHECK(next.held());
        // Without LM_HANDOVER=standby: active (the orchestrator asks for a standby).
        mxl_handover::Presence plain;
        CHECK(startAs(nullptr, plain) == mxl_handover::Start::active);
    }
    // Both gone: their locks with them.
    {
        mxl_handover::Presence alone;
        CHECK(startAs("standby", alone) == mxl_handover::Start::active);
    }

    // A running version without the presence lock (1.4.0-lm.2): a standby while it writes any
    // flow of the output domain, whatever its id.
    auto const id = std::string("5b0bd0c4-6a3c-4a0c-9a8a-1f1b9b1b0aff");
    std::filesystem::create_directories(domain + "/" + id + ".mxl-flow");
    std::filesystem::create_directories(domain + "/other.mxl-flow");
    {
        std::ofstream(domain + "/" + id + ".mxl-flow/data") << "x";
        std::ofstream(domain + "/other.mxl-flow/data") << "x";
    }
    CHECK_FALSE(mxl_handover::any_writer(domain));
    CHECK_FALSE(mxl_handover::any_writer(domain + "/missing"));
    // A writer holds a shared lock on the flow's data file (libmxl).
    int const fd = ::open((domain + "/" + id + ".mxl-flow/data").c_str(), O_RDONLY);
    REQUIRE(fd >= 0);
    REQUIRE(::flock(fd, LOCK_SH) == 0);
    CHECK(mxl_handover::any_writer(domain));
    {
        mxl_handover::Presence next;
        CHECK(startAs("standby", next) == mxl_handover::Start::standby);
    }
    ::close(fd);
    CHECK_FALSE(mxl_handover::any_writer(domain));
    {
        mxl_handover::Presence next;
        CHECK(startAs("standby", next) == mxl_handover::Start::active);
    }
    std::filesystem::remove_all(dir);
}
