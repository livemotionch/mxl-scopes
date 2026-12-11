#include "app/handover.hpp"

#include "util/jsonutil.hpp"
#include "util/logging.hpp"
#include "util/uuid.hpp"
#include "version.hpp"

#include <filesystem>

namespace scopes
{
namespace
{
picojson::value stringMap(std::map<std::string, std::string> const& values)
{
    picojson::object obj;
    for (auto const& [key, value] : values)
    {
        obj[key] = picojson::value(value);
    }
    return picojson::value(obj);
}

bool readStringMap(picojson::object const& from, char const* key, std::map<std::string, std::string>& out, std::string& error)
{
    auto const it = from.find(key);
    if (it == from.end() || it->second.is<picojson::null>())
    {
        return true;
    }
    if (!it->second.is<picojson::object>())
    {
        error = std::string(key) + " must be an object of strings";
        return false;
    }
    for (auto const& [name, value] : it->second.get<picojson::object>())
    {
        if (!value.is<std::string>())
        {
            error = std::string(key) + "." + name + " must be a string";
            return false;
        }
        out[name] = value.get<std::string>();
    }
    return true;
}

picojson::value text(std::string const& value)
{
    return value.empty() ? picojson::value() : picojson::value(value);
}
} // namespace

std::string encodeSnapshot(HandoverSnapshot const& snapshot)
{
    picojson::object settings;
    settings["file"] = stringMap(snapshot.settings.file);
    settings["live"] = stringMap(snapshot.settings.live);
    settings["live_env"] = stringMap(snapshot.settings.liveEnv);
    picojson::object route;
    route["enable"] = picojson::value(snapshot.route.enable);
    route["domain_id"] = text(snapshot.route.domainId);
    route["flow_id"] = text(snapshot.route.flowId);
    route["sender_id"] = text(snapshot.route.senderId);
    picojson::object rate;
    rate["numerator"] = picojson::value(static_cast<double>(snapshot.outputRate.num));
    rate["denominator"] = picojson::value(static_cast<double>(snapshot.outputRate.den));
    picojson::object output;
    output["flow_id"] = text(snapshot.outputFlowId);
    output["grain_rate"] = picojson::value(rate);
    picojson::object root;
    root["version"] = picojson::value(snapshot.version);
    root["settings"] = picojson::value(settings);
    root["route"] = picojson::value(route);
    root["output"] = picojson::value(output);
    return picojson::value(root).serialize();
}

std::optional<HandoverSnapshot> decodeSnapshot(std::string const& body, std::string& error)
{
    auto const root = json::parse(body, error);
    if (!error.empty() || !root.is<picojson::object>())
    {
        error = error.empty() ? "the snapshot must be a JSON object" : "the snapshot is no JSON: " + error;
        return std::nullopt;
    }
    auto const& obj = root.get<picojson::object>();
    HandoverSnapshot out;
    out.version = json::fieldString(root, "version").value_or("");
    if (auto const settings = obj.find("settings"); settings != obj.end())
    {
        if (!settings->second.is<picojson::object>())
        {
            error = "settings must be an object";
            return std::nullopt;
        }
        auto const& s = settings->second.get<picojson::object>();
        if (!readStringMap(s, "file", out.settings.file, error) || !readStringMap(s, "live", out.settings.live, error) ||
            !readStringMap(s, "live_env", out.settings.liveEnv, error))
        {
            return std::nullopt;
        }
    }
    else
    {
        error = "settings: required";
        return std::nullopt;
    }
    auto const route = obj.find("route");
    if (route == obj.end() || !route->second.is<picojson::object>())
    {
        error = "route: required";
        return std::nullopt;
    }
    auto const& r = route->second.get<picojson::object>();
    if (auto const enable = r.find("enable"); enable != r.end() && enable->second.is<bool>())
    {
        out.route.enable = enable->second.get<bool>();
    }
    for (auto const& [key, target] : {std::pair<char const*, std::string*>{"domain_id", &out.route.domainId}, {"flow_id", &out.route.flowId}, {"sender_id", &out.route.senderId}})
    {
        auto const value = json::fieldString(route->second, key).value_or("");
        if (!value.empty() && !isUuid(value))
        {
            error = std::string("route.") + key + " must be a UUID";
            return std::nullopt;
        }
        *target = value;
    }
    if (auto const output = obj.find("output"); output != obj.end() && output->second.is<picojson::object>())
    {
        out.outputFlowId = json::fieldString(output->second, "flow_id").value_or("");
        auto const& o = output->second.get<picojson::object>();
        if (auto const rate = o.find("grain_rate"); rate != o.end() && rate->second.is<picojson::object>())
        {
            auto const& g = rate->second.get<picojson::object>();
            auto const num = g.find("numerator");
            auto const den = g.find("denominator");
            if (num != g.end() && den != g.end() && num->second.is<double>() && den->second.is<double>() && num->second.get<double>() > 0 &&
                den->second.get<double>() > 0)
            {
                out.outputRate = Rate{static_cast<int>(num->second.get<double>()), static_cast<int>(den->second.get<double>())};
            }
        }
    }
    return out;
}

std::string heldOutputFlow(std::string const& domainDir)
{
    std::error_code ec;
    std::filesystem::directory_iterator it(domainDir, ec);
    if (ec)
    {
        return {};
    }
    for (auto const& entry : it)
    {
        auto const name = entry.path().filename().string();
        auto const suffix = std::string(".mxl-flow");
        if (name.size() <= suffix.size() || name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0)
        {
            continue;
        }
        auto const id = name.substr(0, name.size() - suffix.size());
        if (mxl_handover::other_writer(domainDir, id))
        {
            return id;
        }
    }
    return {};
}

ScopesFunction::ScopesFunction(ConfigStore& store, AppState& state, std::mutex& controlMu, Hooks hooks)
    : store_(store)
    , state_(state)
    , controlMu_(controlMu)
    , hooks_(std::move(hooks))
{
}

std::string ScopesFunction::version() const
{
    return SCOPES_VERSION;
}

std::uint64_t ScopesFunction::grain_index() const
{
    return hooks_.grainIndex ? hooks_.grainIndex() : 0;
}

std::pair<std::uint32_t, std::uint32_t> ScopesFunction::grain_rate() const
{
    auto const rate = hooks_.grainRate ? hooks_.grainRate() : Rate{};
    return {static_cast<std::uint32_t>(rate.num), static_cast<std::uint32_t>(rate.den)};
}

std::optional<std::string> ScopesFunction::snapshot(std::function<void()> const& freeze, mxl_handover::Busy&)
{
    HandoverSnapshot snapshot;
    {
        // Frozen while the lock guarding control is held: no IS-05 activation gets between the
        // state taken and the freeze (the REST API runs on the thread that asks for the freeze).
        std::lock_guard lock{controlMu_};
        freeze();
        snapshot.settings = store_.layers();
        snapshot.route = state_.route();
    }
    snapshot.version = SCOPES_VERSION;
    if (hooks_.outputFlow)
    {
        std::tie(snapshot.outputFlowId, snapshot.outputRate) = hooks_.outputFlow();
    }
    return encodeSnapshot(snapshot);
}

mxl_handover::Loaded ScopesFunction::load(std::string const& body)
{
    mxl_handover::Loaded loaded;
    std::string error;
    auto const snapshot = decodeSnapshot(body, error);
    if (!snapshot)
    {
        loaded.error = error;
        return loaded;
    }
    std::vector<std::string> dropped;
    auto const before = store_.layers();
    auto const result = store_.adopt(snapshot->settings, &dropped);
    if (auto const* problem = std::get_if<std::string>(&result))
    {
        loaded.error = "settings: " + *problem;
        return loaded;
    }
    auto const& config = std::get<ConfigStore::UpdateResult>(result).config;
    if (hooks_.takeOutput)
    {
        if (auto const problem = hooks_.takeOutput(snapshot->outputFlowId, snapshot->outputRate, outputSettingsOf(config)); !problem.empty())
        {
            // Back to what this standby had: nothing of the snapshot stays.
            store_.adopt(before);
            loaded.error = problem;
            return loaded;
        }
    }
    for (auto const& key : dropped)
    {
        loaded.warnings.push_back("live value of " + key + " not taken over: this environment sets it otherwise");
    }
    {
        std::lock_guard lock{controlMu_};
        if (hooks_.applied)
        {
            hooks_.applied(config);
        }
        state_.setRoute(snapshot->route);
    }
    logInfo("handover_loaded", {{"from", snapshot->version.empty() ? std::string("the running scope") : snapshot->version},
                                   {"route", snapshot->route.enable ? snapshot->route.flowId : std::string("off")}, {"output_flow", snapshot->outputFlowId}});
    return loaded;
}

void ScopesFunction::register_nmos()
{
    if (hooks_.registerNmos)
    {
        hooks_.registerNmos();
    }
}
} // namespace scopes
