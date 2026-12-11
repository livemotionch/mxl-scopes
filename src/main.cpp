#include "app/handover.hpp"
#include "app/state.hpp"
#include "config/store.hpp"
#include "mxlio/io.hpp"
#include "nmos/node.hpp"
#include "ops/api.hpp"
#include "ops/httpserver.hpp"
#include "ops/metrics.hpp"
#include "preview/child.hpp"
#include "preview/plan.hpp"
#include "preview/publisher.hpp"
#include "scope/scheduler.hpp"
#include "scope/cpu/dispatch.hpp"
#include "util/logging.hpp"
#include "version.hpp"

#include "ops/webui_generated.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <iostream>
#include <map>
#include <mutex>
#include <thread>
#include <unistd.h>

extern char** environ;

namespace
{
std::atomic<bool> gStop{false};

void onSignal(int)
{
    gStop.store(true);
}

std::map<std::string, std::string> environmentMap()
{
    std::map<std::string, std::string> env;
    for (char** cursor = environ; cursor != nullptr && *cursor != nullptr; ++cursor)
    {
        std::string const entry(*cursor);
        auto const eq = entry.find('=');
        if (eq != std::string::npos)
        {
            env.emplace(entry.substr(0, eq), entry.substr(eq + 1));
        }
    }
    return env;
}

constexpr bool kNmosCompiled =
#if defined(SCOPES_WITH_NMOS)
    true;
#else
    false;
#endif
} // namespace

int main(int argc, char** argv)
{
    auto env = environmentMap();
    for (int i = 1; i < argc; ++i)
    {
        if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0)
        {
            std::cout << "mxl-scopes " << SCOPES_VERSION << " (MXL " << SCOPES_MXL_REVISION << ")\n"
                      << "Usage: mxl-scopes [--config FILE] [--version]\n"
                      << "Configuration: environment > SCOPES_CONFIG_FILE (else <SCOPES_STATE_DIR>/config.json) > defaults.\n"
                      << "See README.md and SPECIFICATION.md for the settings, ports and exit codes.\n";
            return 0;
        }
        if (std::strcmp(argv[i], "--version") == 0)
        {
            std::cout << SCOPES_VERSION << "\n";
            return 0;
        }
        if (std::strcmp(argv[i], "--config") == 0 && i + 1 < argc)
        {
            env["SCOPES_CONFIG_FILE"] = argv[++i];
        }
    }
    scopes::setLogFormatJson(true);
    try
    {
        scopes::ConfigStore store(env);
        auto config = store.effectiveConfig();
        std::error_code ec;
        std::filesystem::create_directories(config.stateDir, ec);
        if (ec || access(config.stateDir.c_str(), W_OK) != 0)
        {
            scopes::logError("state_dir", {{"path", config.stateDir}, {"error", ec ? ec.message() : "not writable"}});
            return 75;
        }
        store.useFile(config.stateDir + "/config.json");
        config = store.effectiveConfig();
        scopes::setLogLevel(scopes::parseLogLevel(config.logLevel));
        scopes::setLogFormatJson(config.logFormat != "text");
        // Updates without interruption (src/app/handover.hpp), first thing once the configuration
        // is known (before any flow is opened): this process's presence, a shared lock in the
        // state directory (the instance's volume), held for the whole run. A standby only while
        // another process of this instance runs: it holds the presence lock, or (a version
        // without it) writes any flow of the output domain.
        mxl_handover::logger() = [](bool warning, std::string const& message) {
            if (warning)
            {
                scopes::logWarn("handover", {{"message", message}});
            }
            else
            {
                scopes::logInfo("handover", {{"message", message}});
            }
        };
        mxl_handover::Presence presence;
        mxl_handover::Handover handover{mxl_handover::Handover::start(config.stateDir, config.outputDomainDir, presence)};
        if (config.nmosEnable && !kNmosCompiled)
        {
            scopes::logError("config", {{"error", "NMOS_ENABLE=true but this binary was built without nmos-cpp"}});
            return 78;
        }
        auto const simd = scopes::chooseSimd(config.simd);
        if (simd.fellBack)
        {
            scopes::logWarn("simd_fallback", {{"requested", config.simd}, {"level", scopes::simdName(simd.level)}});
        }
        scopes::logInfo("start", {{"version", SCOPES_VERSION}, {"mxl", SCOPES_MXL_REVISION}, {"simd", scopes::simdName(simd.level)},
                                     {"cpu", simd.cpu + (simd.family.empty() ? "" : " (" + simd.family + ")")}, {"state_dir", config.stateDir}, {"output_domain", config.outputDomainDir}});

        scopes::Metrics metrics;
        metrics.set("info", {{"version", SCOPES_VERSION}, {"mxl_revision", SCOPES_MXL_REVISION}, {"backend", "cpu"}, {"simd", scopes::simdName(simd.level)}}, 1);
        metrics.set("simd_level", {{"level", scopes::simdName(simd.level)}}, 1);
        metrics.set("nmos_registry_up", {}, 0);
        metrics.inc("nmos_activations_total", {}, 0);
        for (char const* name : {"updates_skipped_total", "updates_torn_total", "output_frames_total", "output_frames_late_total", "output_frames_missed_total",
                 "input_grains_total", "input_grains_skipped_total", "input_resyncs_total", "accumulate_dropped_total", "output_flow_restored_total"})
        {
            metrics.inc(name, {}, 0);
        }
        metrics.inc("updates_total", {{"mode", config.display.mode}}, 0);

        bool const standby = handover.is_standby();
        // Taken by an IS-05 activation and by the freeze: no route gets between the snapshot and it.
        std::mutex controlMu;

        scopes::AppState state(config.display);
        state.setOutputSettings(scopes::outputSettingsOf(config));
        if (auto const restored = scopes::loadRoute(config.stateDir))
        {
            state.setRoute(*restored);
            scopes::logInfo("route_restored", {{"enable", restored->enable ? "true" : "false"}, {"flow", restored->flowId}});
        }
        scopes::MediaIo io(config, state, metrics, simd.level);
        scopes::NmosNode node(config, [&](scopes::Route const& route) {
            std::lock_guard lock{controlMu};
            state.setRoute(route);
            // The routes file of a standby or of a scope that handed over is the other one's.
            if (handover.owns_state() && !scopes::saveRoute(config.stateDir, route))
            {
                scopes::logError("routes_save_failed", {{"path", config.stateDir}});
            }
            metrics.inc("nmos_activations_total", {});
        });
        io.setFlowCallback([&](scopes::OutputFlow const& flow) { node.setOutputFlow(flow, io.domainId()); });
        io.setHandover(&handover);
        node.setControlGuard([&] {
            char const* why = handover.refuses_control();
            return why != nullptr ? std::string(why) : std::string();
        });
        // A standby registers in NMOS (starts its node) when told to, after the running scope
        // deregistered: the ids are the same. Off the HTTP thread: the node takes a moment.
        std::thread nmosStarter;
        scopes::ScopesFunction function(store, state, controlMu,
            scopes::ScopesFunction::Hooks{
                .grainIndex = [&] { return io.grainIndex(); },
                .grainRate = [&] { return io.grainRate(); },
                .outputFlow = [&] { return io.outputFlow(); },
                .takeOutput = [&](std::string const& flowId, scopes::Rate rate, scopes::OutputSettings const& output) { return io.takeOutput(flowId, rate, output); },
                .applied =
                    [&](scopes::Config const& applied) {
                        // As Api::applied.
                        state.setSettings(applied.display);
                        state.setOutputSettings(scopes::outputSettingsOf(applied));
                        scopes::setLogLevel(scopes::parseLogLevel(applied.logLevel));
                    },
                .registerNmos =
                    [&] {
                        nmosStarter = std::thread([&] {
                            try
                            {
                                node.start();
                                node.restoreRoute(state.route());
                            }
                            catch (std::exception const& ex)
                            {
                                scopes::logError("nmos_start_failed", {{"error", ex.what()}});
                            }
                        });
                    },
            });
        scopes::Api api(config, store, state, metrics, scopes::BuildInfo{simd, kNmosCompiled});
        api.setIndexPage(std::string(scopes::webui::indexHtml()));
        scopes::HttpServer http;
        try
        {
            io.start();
            if (!standby)
            {
                node.start();
                node.restoreRoute(state.route());
            }
            http.start(config.webPort, [&](scopes::HttpRequest const& request) {
                // The handover first: its routes, and control refused while handing over.
                auto const reply = [](mxl_handover::Response const& r) {
                    scopes::HttpResponse response;
                    response.status = r.status;
                    response.contentType = "application/json";
                    response.body = r.body;
                    if (r.retry_after)
                    {
                        response.headers.emplace_back("Retry-After", "1");
                    }
                    return response;
                };
                if (auto const r = mxl_handover::guard(handover, request.method, request.path); r.handled)
                {
                    return reply(r);
                }
                if (auto const r = mxl_handover::handle(handover, function, request.method, request.path, request.body); r.handled)
                {
                    return reply(r);
                }
                return api.handle(request);
            });
        }
        catch (scopes::ConfigError const& ex)
        {
            scopes::logError("startup", {{"error", ex.what()}});
            return 78;
        }
        catch (std::exception const& ex)
        {
            scopes::logError("startup", {{"error", ex.what()}});
            return 75;
        }
        // The WebRTC preview (§2.5): own mode runs a MediaMTX child with a config in the state
        // directory; the publisher sends the scope picture to it (or to the shared MediaMTX).
        auto const plan = scopes::previewPlan(config);
        std::unique_ptr<scopes::ChildProcess> mediamtx;
        std::unique_ptr<scopes::PreviewPublisher> publisher;
        std::uint64_t previewFrames = 0;
        std::string previewEncoder;
        // Only the scope on air publishes its preview (the path is the same for both while
        // handing over): a standby from when it writes, one that handed over no more.
        auto startPreview = [&]() -> bool {
            if (!plan.webrtc || publisher)
            {
                return true;
            }
            if (plan.ownMediamtx)
            {
                auto const yml = (std::filesystem::path(config.stateDir) / "mediamtx.yml").string();
                std::ofstream file(yml, std::ios::trunc);
                file << scopes::renderMediamtxConfig(config);
                file.close();
                if (!file)
                {
                    scopes::logError("mediamtx_config", {{"path", yml}, {"error", "cannot write"}});
                    return false;
                }
                mediamtx = std::make_unique<scopes::ChildProcess>("mediamtx");
                mediamtx->start({"mediamtx", yml});
            }
            publisher = std::make_unique<scopes::PreviewPublisher>(
                plan.publishUrl, config.previewHeight, [&] { return state.snapshot(); },
                [&] {
                    // SCOPES_PREVIEW_FPS, never more than the update rate (§2.5).
                    auto const s = state.settings();
                    auto const in = state.input();
                    double const inputHz = in.rateNum > 0 && in.rateDen > 0 ? static_cast<double>(in.rateNum) / in.rateDen / (in.interlaced ? 2 : 1) : 0;
                    double const rate = scopes::modeUpdateRate(s->mode, s->updateRate, inputHz);
                    double const updates = rate > 0 ? rate : (inputHz > 0 ? inputHz : 50.0);
                    return std::min<double>(s->previewFps, updates);
                });
            publisher->start([&](double seconds) { metrics.observe("preview_encode_seconds", {}, seconds); });
            metrics.set("preview_publish_mode", {{"mode", plan.ownMediamtx ? "own" : "shared"}}, 1);
            metrics.inc("preview_frames_total", {}, 0);
            return true;
        };
        auto stopPreview = [&] {
            if (publisher)
            {
                publisher->stop();
                publisher.reset();
            }
            if (mediamtx)
            {
                mediamtx->stop();
                mediamtx.reset();
            }
        };
        auto const onAir = [&] { return !handover.is_standby() && !handover.is_releasing(); };
        if (onAir() && !startPreview())
        {
            return 75;
        }
        std::signal(SIGINT, onSignal);
        std::signal(SIGTERM, onSignal);
        std::signal(SIGPIPE, SIG_IGN);
        scopes::logInfo("ready", {{"web", std::to_string(config.webPort)}, {"nmos", std::to_string(config.nmosPort)}});

        // The web trace (livemotion): each new one compressed and sent to WS /api/v1/traces.
        std::atomic<bool> webRun{true};
        std::thread webThread([&] {
            std::uint64_t sent = 0;
            while (webRun.load())
            {
                auto [update, traces] = state.waitWebTraces(sent, std::chrono::milliseconds(200));
                sent = update;
                for (auto const& trace : traces)
                {
                    auto const t0 = std::chrono::steady_clock::now();
                    auto const message = scopes::encodeWebTrace(*trace);
                    metrics.observe("web_trace_encode_seconds", {}, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
                    metrics.inc("web_trace_bytes_total", {{"profile", trace->profile}}, static_cast<double>(message.size()));
                    http.broadcastBinary(message, "traces:" + trace->profile);
                }
            }
        });
        auto nextEvents = std::chrono::steady_clock::now();
        auto nextRegistry = std::chrono::steady_clock::now();
        while (!gStop.load())
        {
            auto const now = std::chrono::steady_clock::now();
            if (now >= nextRegistry)
            {
                // A Query API lookup; at most once a second (readiness, §9.4).
                bool const up = node.registered();
                state.setNmosUp(up);
                metrics.set("nmos_registry_up", {}, up ? 1 : 0);
                nextRegistry = now + std::chrono::seconds(1);
            }
            if (onAir() != static_cast<bool>(publisher) && plan.webrtc)
            {
                if (onAir())
                {
                    startPreview();
                }
                else
                {
                    stopPreview();
                }
            }
            if (now >= nextEvents)
            {
                if (publisher)
                {
                    auto status = publisher->status();
                    if (mediamtx)
                    {
                        status.mediamtxRunning = mediamtx->running();
                        status.mediamtxRestarts = mediamtx->restarts();
                    }
                    for (char const* name : {"connecting", "publishing", "error"})
                    {
                        metrics.set("preview_publish_state", {{"state", name}}, status.state == name ? 1 : 0);
                    }
                    if (status.encoder != previewEncoder)
                    {
                        // One encoder label at 1; the one before (after a fallback) goes to 0.
                        if (!previewEncoder.empty())
                        {
                            metrics.set("preview_encoder", {{"encoder", previewEncoder}}, 0);
                        }
                        if (!status.encoder.empty())
                        {
                            metrics.set("preview_encoder", {{"encoder", status.encoder}}, 1);
                        }
                        previewEncoder = status.encoder;
                    }
                    metrics.inc("preview_frames_total", {}, static_cast<double>(status.frames - previewFrames));
                    previewFrames = status.frames;
                    state.setPreview(std::move(status));
                }
                http.broadcast(api.eventsJson());
                for (std::size_t i = 0; i < scopes::kWebProfiles.size(); ++i)
                {
                    state.setWebSubscribers(i, http.subscribers(std::string("traces:") + scopes::kWebProfiles[i].name));
                }
                nextEvents = now + std::chrono::milliseconds(200);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        scopes::logInfo("shutdown", {});
        std::atomic<bool> finished{false};
        std::thread watchdog([&] {
            for (int i = 0; i < config.shutdownTimeoutS * 10 && !finished.load(); ++i)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            if (!finished.load())
            {
                _exit(143);
            }
        });
        webRun.store(false);
        webThread.join();
        http.stop();
        stopPreview();
        io.stop();
        if (nmosStarter.joinable())
        {
            nmosStarter.join();
        }
        // A standby never started its node (the ids are the running scope's); one that handed
        // over deregisters as usual, before the new one registers.
        node.stop();
        // The output domain and the state of a standby, or of a scope that handed over, are the
        // other one's: kept as they are.
        if (!handover.owns_state())
        {
            scopes::logInfo("handover", {{"message", "leaving the state and the output domain to the other scope"}});
        }
        else if (config.cleanupOnExit)
        {
            io.removeOwnDomain();
        }
        finished.store(true);
        watchdog.join();
        return 143;
    }
    catch (scopes::ConfigError const& ex)
    {
        scopes::logError("config", {{"error", ex.what()}});
        return 78;
    }
    catch (std::exception const& ex)
    {
        scopes::logError("fatal", {{"error", ex.what()}});
        return 75;
    }
}
