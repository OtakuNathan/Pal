#include "mounted_review.hpp"
#include <lease/lease.hpp>
#include "resident_bootstrap.hpp"
#include "native_tool_execution.hpp"
#include "../history/memory_recall.hpp"
#include "python_human_queue.hpp"
#include "memory_swap_generation_background.hpp"
#include "runtime_root_lease.hpp"
#include <uv.h>
#include <Python.h>
#include <cstdio>
#include <chrono>
#include <cstdlib>
#include <thread>

namespace b = pal::native_v1::bootstrap;
namespace c = pal::native_v1::channel;
namespace {
bool output(b::presentation::Json value) {
    auto text = value.dump(-1, ' ', false, b::presentation::Json::error_handler_t::replace);
    return std::fputs(text.c_str(), stdout) >= 0 && std::fputc('\n', stdout) != EOF &&
           std::fflush(stdout) == 0;
}
int swap_worker(std::string root, std::string id, std::string mode) {
    namespace n = pal::native_v1;
    namespace l3 = n::memory::l3_inventory;
    namespace w = b::swap_work;
    namespace r = n::memory::swap_runner;
    auto acquired = b::RuntimeRootLease::acquire(root);
    auto* guard = std::get_if<b::RuntimeRootLease>(&acquired);
    if (!guard)
        return 2;
    auto observed = l3::providers(root, guard->directory());
    auto* selected = std::get_if<l3::ProviderSnapshot>(&observed);
    if (!selected)
        return 2;
    auto config = n::config::load_runtime_config(root + "/config.toml");
    if (config.code != n::config::LoadCode::loaded)
        return 2;
    auto const& cfg = config.value;
    auto ports = b::make_python_language_ports({});
    auto factory = b::mounted_review::mount(
        {root,
         "sqlite_vec_l3",
         selected->generation,
         {cfg.embedding_ollama_model_name, cfg.embedding_model_revision,
          cfg.embedding_text_processing_version, cfg.embedding_ollama_keep_alive,
          cfg.embedding_ollama_local_base_url, cfg.embedding_ollama_remote_base_urls,
          cfg.embedding_ollama_local_timeout_seconds, cfg.embedding_ollama_remote_timeout_seconds,
          cfg.embedding_ollama_fallback_cooldown_seconds}},
        true, ports->archive_tokenizer());
    if (!factory)
        return 2;
    if (mode == "recall") {
        namespace recall = n::memory::recall;
        auto operation = factory->make_recall();
        if (!operation)
            return 2;
        recall::Input input{};
        input.active_provider = "sqlite_vec_l3";
        input.mem_ref = std::move(id);
        input.kind = "fact";
        auto* state = PyEval_SaveThread();
        struct Capture final : recall::Reply {
            lease::access::exclusive_access<std::optional<recall::FacetReply>> output;
            explicit Capture(decltype(output) value) : output(std::move(value)) {}
            void finish(recall::FacetReply result) noexcept override {
                output->emplace(std::move(result));
            }
        };
        auto result = recall::run(std::move(input), [&operation](recall::Query q) {
            uv_loop_t loop{};
            if (uv_loop_init(&loop))
                return recall::FacetReply{};
            std::optional<recall::FacetReply> value;
            operation->start(&loop, std::move(q),
                             std::make_unique<Capture>(lease::access::make_rw(value)));
            uv_run(&loop, UV_RUN_DEFAULT);
            if (uv_loop_close(&loop) || !value)
                return recall::FacetReply{};
            return std::move(*value);
        });
        PyEval_RestoreThread(state);
        return output({{"code", static_cast<int>(result.code)},
                       {"text", result.text},
                       {"structured", result.structured},
                       {"diagnostic", result.diagnostic}})
                   ? 0
                   : 2;
    }
    uv_loop_t loop{};
    if (uv_loop_init(&loop))
        return 2;
    std::optional<w::Receipt> joined;
    w::Lane lane(&loop);
    auto step = [&](w::Command command) -> bool {
        joined.reset();
        if (w::submit(lane.port(), std::move(command), [&joined](w::Receipt receipt) {
                joined.emplace(std::move(receipt));
            }) != n::Enqueue::queued)
            return false;
        while (!joined)
            if (!uv_run(&loop, UV_RUN_ONCE) && !joined)
                return false;
        return true;
    };
    auto* thread = PyEval_SaveThread();
    if (mode.starts_with("generation-")) {
        auto reviewed = [&]() {
            auto receipt = b::presentation::Json::parse(id, nullptr, false);
            if (!receipt.is_object() || !receipt.contains("cursor") ||
                !receipt["cursor"].is_number_unsigned())
                return false;
            for (auto key : {"candidate", "run", "report", "before", "after"})
                if (!receipt.contains(key) || !receipt[key].is_string())
                    return false;
            using Owner = w::GenerationBackground;
            Owner::Candidate candidate{
                receipt["candidate"].get<std::string>(),
                {receipt["run"].get<std::string>(), receipt["report"].get<std::string>(),
                 receipt["before"].get<std::string>(), receipt["after"].get<std::string>(),
                 receipt["cursor"].get<std::uint64_t>()}};
            auto facet =
                factory->make_swap_generation({root, "sqlite_vec_l3", selected->generation});
            if (mode == "generation-reviewed")
                return step(n::memory::swap_generation::Reviewed{
                    root, selected->generation, std::move(candidate.generation),
                    std::move(candidate.evidence), std::move(facet)});
            unsigned claims = 0, releases = 0, mounts = 0, terminal = 0;
            bool held = false, broken = false;
            std::uint64_t ticket = 0;
            std::optional<Owner::ReviewResult> result;
            std::vector<std::pair<std::string, bool>> sleep;
            Owner owner(
                &loop, root,
                [&](n::ReceiptSink<n::ControlClaimReceipt> sink) {
                    if (++claims == 1)
                        return n::Enqueue::full;
                    held = true;
                    if (sink(n::ControlClaimed{{71, n::ControlWorkKind::memory_maintenance}}) !=
                        n::ReceiptDelivery::delivered)
                        broken = true;
                    return n::Enqueue::queued;
                },
                [&](n::ControlLease hold, n::ReceiptSink<n::ControlReleaseDisposition> sink) {
                    if (!held || hold.reference != 71)
                        broken = true;
                    if (++releases == 1)
                        return n::Enqueue::full;
                    held = false;
                    if (sink(n::ControlReleaseDisposition::released) !=
                        n::ReceiptDelivery::delivered)
                        broken = true;
                    return n::Enqueue::queued;
                },
                [] { return true; }, [] { return false; },
                [&](auto, auto) {
                    broken = true;
                    return false;
                },
                [&](auto const&) {
                    ++mounts;
                    return held;
                },
                [&](auto...) { broken = true; }, [] {}, [&] { broken = true; },
                [&](std::string component, bool active) {
                    if (held != active)
                        broken = true;
                    sleep.emplace_back(std::move(component), active);
                });
            auto run = candidate.evidence.run;
            if (owner.schedule_review({run, selected->generation, std::move(facet),
                                       [&](std::uint64_t key) {
                                           if (!held || ticket)
                                               broken = true;
                                           ticket = key;
                                           return mode == "generation-bg-refuse"
                                                      ? n::Enqueue::full
                                                      : n::Enqueue::queued;
                                       },
                                       [&](Owner::ReviewResult receipt) {
                                           ++terminal;
                                           result.emplace(std::move(receipt));
                                       }}) != n::Enqueue::queued)
                return false;
            if (owner.schedule_review({}) != n::Enqueue::full)
                broken = true;
            if (mode == "generation-bg-stop-wait")
                owner.stop();
            while (!ticket && !result)
                uv_run(&loop, UV_RUN_ONCE);
            if (ticket && mode != "generation-bg-refuse") {
                if (owner.reviewed(ticket + 1, Owner::Unchanged{}) != n::Enqueue::invalid)
                    broken = true;
                if (mode == "generation-bg-stop")
                    owner.stop();
                if (mode == "generation-bg-wrong")
                    candidate.evidence.run += "wrong";
                Owner::ReviewReply reply = std::move(candidate);
                if (mode == "generation-bg-keep")
                    reply = Owner::Unchanged{};
                if (owner.reviewed(ticket, std::move(reply)) != n::Enqueue::queued ||
                    owner.reviewed(ticket, Owner::Unchanged{}) != n::Enqueue::invalid)
                    broken = true;
            }
            while (!result)
                uv_run(&loop, UV_RUN_ONCE);
            owner.stop();
            uv_run(&loop, UV_RUN_DEFAULT);
            const bool started = mode != "generation-bg-stop-wait";
            if (started
                    ? sleep != std::vector<std::pair<std::string, bool>>{{"dreaming:" + run, true},
                                                                         {"dreaming:" + run, false}}
                    : !sleep.empty())
                broken = true;
            if (broken || held || owner.busy() || terminal != 1 || claims != (started ? 2u : 0u) ||
                releases != claims || result->claimed != started || result->released != started ||
                result->work_error)
                return false;
            if (mode != "generation-bg-publish") {
                auto* failure = std::get_if<Owner::ReviewFailure>(&result->outcome);
                return !mounts && !result->mounted &&
                       (failure || std::holds_alternative<Owner::Unchanged>(result->outcome)) &&
                       output({{"claimed", result->claimed},
                               {"released", result->released},
                               {"error", failure ? failure->diagnostic : ""}});
            }
            if (mounts != 1 || !result->mounted ||
                !std::holds_alternative<n::memory::swap_generation::Result>(result->outcome))
                return false;
            joined.emplace();
            joined->generation =
                std::move(std::get<n::memory::swap_generation::Result>(result->outcome));
            return true;
        };
        const bool is_review = mode == "generation-reviewed" || mode.starts_with("generation-bg-");
        bool ok =
            is_review ? reviewed()
            : mode == "generation-new"
                ? step(w::CreateGeneration{
                      root, selected->generation, "sqlite_vec_l3", "sqlite_vec_l3",
                      factory->make_swap_generation({root, "sqlite_vec_l3", selected->generation})})
                : step(w::PrepareGeneration{root, id,
                                            factory->make_swap_generation(
                                                {root, "sqlite_vec_l3", selected->generation})});
        auto present = [&](char const* event) {
            if (!joined || !joined->generation)
                return false;
            auto const& r = *joined->generation;
            return output(
                {{"event", event},
                 {"stage", static_cast<int>(r.stage)},
                 {"job", r.job},
                 {"diagnostic", r.diagnostic},
                 {"creation", r.creation
                                  ? b::presentation::Json(static_cast<int>(r.creation->extent))
                                  : b::presentation::Json(nullptr)},
                 {"data", r.data ? b::presentation::Json(static_cast<int>(r.data->stage))
                                 : b::presentation::Json(nullptr)},
                 {"physical", r.physical ? b::presentation::Json(static_cast<int>(r.physical->code))
                                         : b::presentation::Json(nullptr)},
                 {"publication", r.publication ? b::presentation::Json(static_cast<int>(
                                                     r.publication->settlement.extent))
                                               : b::presentation::Json(nullptr)},
                 {"released",
                  r.release && r.release->stage == n::memory::active_fence::Stage::complete},
                 {"work_error", joined->work_error}});
        };
        if (ok && (!is_review || joined))
            ok = present(is_review ? "final" : "prepared");
        if (ok && joined && joined->generation->next && mode != "generation-pause") {
            if (mode == "generation-wait") {
                char buffer[32]{};
                ok = std::fgets(buffer, sizeof(buffer), stdin) != nullptr;
            }
            if (ok) {
                auto work = std::move(*joined->generation->next);
                ok = step(w::FinishGeneration{std::move(work), w::NoticeAuthority::no_route}) &&
                     present("final");
            }
        }
        if (ok && mode == "generation-pause" && joined->generation->next) {
            joined->generation->next.reset();
            ok = step(w::Pause{root, id});
            if (ok && joined->status) {
                auto* value = std::get_if<l3::SwapStatusSnapshot>(&*joined->status);
                ok = value && value->pause_committed;
                if (value)
                    output({{"event", "paused"}, {"job", value->job}});
            } else
                ok = false;
        }
        joined.reset();
        auto loop_code = uv_loop_close(&loop);
        factory.reset();
        auto retired = ports->retire(ok && !loop_code);
        ports.reset();
        auto closed = guard->close();
        PyEval_RestoreThread(thread);
        return ok && retired && closed.ok() && !loop_code ? 0 : 1;
    }
    bool ok = step(w::Start{root, id, factory->make_swap_index()});
    unsigned batches = 0;
    if (ok) {
        auto result = std::move(joined->result);
        output({{"event", "launch"},
                {"code", static_cast<int>(result.code)},
                {"job", result.job},
                {"diagnostic", result.diagnostic},
                {"work_error", joined->work_error}});
        if (mode == "pause" && result.next) {
            result.next.reset(); // exact launch receipt joined, no batch in flight
            ok = step(w::Pause{root, id});
            if (ok && joined->status) {
                auto* value = std::get_if<l3::SwapStatusSnapshot>(&*joined->status);
                ok = value && value->pause_committed;
                if (value)
                    output({{"event", "paused"}, {"job", value->job}});
            } else
                ok = false;
        } else if (mode == "interrupt" && result.next) {
            ok = step(w::Interrupt{std::move(*result.next)});
            if (ok)
                result = std::move(joined->result);
        } else {
            while (result.next && ok) {
                ++batches;
                ok = step(w::Next{std::move(*result.next)});
                if (ok)
                    result = std::move(joined->result);
            }
        }
        if (ok)
            output({{"event", "joined"},
                    {"code", static_cast<int>(result.code)},
                    {"job", result.job},
                    {"diagnostic", result.diagnostic},
                    {"batches", batches},
                    {"physical", static_cast<int>(result.physical)},
                    {"storage_extent", static_cast<int>(result.storage.extent)},
                    {"work_error", joined->work_error}});
    }
    joined.reset();
    auto loop_code = uv_loop_close(&loop);
    factory.reset();
    auto retired = ports->retire(ok && !loop_code);
    ports.reset();
    auto closed = guard->close();
    PyEval_RestoreThread(thread);
    return ok && retired && closed.ok() && !loop_code ? 0 : 1;
}

void require(bool condition) {
    if (!condition)
        std::abort();
}
// Drive the real Portal adapter under one isolated CPython interpreter. The
// fixture retains a callback after completion and calls it again on close.
int queue_receipts(std::string root) {
    namespace transfer = pal::native_v1::transfer;
    struct Facts {
        unsigned completions{}, destructions{};
        std::string text;
    };
    struct Control final : b::FacetReplyPort<std::string> {
        lease::access::exclusive_access<Facts> facts;
        explicit Control(decltype(facts) slot) : facts(transfer::move(slot)) {}
        void finish(std::string value) noexcept override {
            ++facts->completions;
            facts->text.assign(transfer::move(value));
        }
        ~Control() override {
            ++facts->destructions;
        }
    };
    require(
        PyRun_SimpleString(
            "from tests.isolated_demo.developer import python_queue_receipt_fixture as fixture\nfixture.install()") ==
        0);
    auto ports = b::make_python_language_ports({});
    require(bool(ports));
    auto detached = ports->create("fixture", "detached");
    require(detached && std::get<b::QueueRead>(detached->take_input()) == b::QueueRead::failed &&
            std::get<b::QueueRead>(detached->take_receipt()) == b::QueueRead::failed &&
            detached->submit({}) == b::LocalDeliveryCode::io && detached->close());
    b::ToolFacetMount mount;
    mount.services.candidates.push_back({"base", "1.0.0"});
    mount.services.candidates.push_back({"extension", "2.0.0", true, {"base"}, true, false, true});
    Facts first, malformed, later;
    auto scope = ports->create_tool_facet(root, transfer::move(mount));
    require(scope.facet && scope.retirement && !scope.events && !scope.observations);
    scope.facet->start_control(7, "twice",
                               std::make_unique<Control>(lease::access::make_rw(first)));
    require(first.completions == 1 && first.destructions == 1 && first.text == "original");
    scope.facet->start_control(7, "malformed",
                               std::make_unique<Control>(lease::access::make_rw(malformed)));
    require(malformed.completions == 0 && malformed.destructions == 1);
    scope.facet->start_control(7, "later",
                               std::make_unique<Control>(lease::access::make_rw(later)));
    require(scope.facet->lifecycle(b::ToolFacetLifecycleKind::begin_turn, "turn", {},
                                   {{{"endpoint", "channel", "reply", "scope"}}}));
    scope.facet.reset();
    require(scope.retirement->close());
    require(later.completions == 1 && later.destructions == 1 && later.text == "settled");
    require(PyRun_SimpleString("fixture.verify()") == 0);
    return 0;
}
int tool_bindings(std::string root) {
    namespace n = pal::native_v1;
    auto ports = b::make_python_language_ports({});
    uv_loop_t loop{};
    require(ports && uv_loop_init(&loop) == 0);
    auto* thread = PyEval_SaveThread();
    b::ToolFacetMount mount;
    mount.services.candidates.push_back({"checklist", "1.0.0"});
    auto scope = ports->create_tool_facet(root, std::move(mount));
    require(scope.facet && scope.retirement);
    b::NativeToolHostOptions options;
    options.facet = std::move(scope.facet);
    options.installed_tool_plugins = {"checklist"};
    auto created = b::NativeToolExecutionHost::create(&loop, std::move(options));
    require(std::holds_alternative<std::unique_ptr<b::NativeToolExecutionHost>>(created));
    auto host = std::get<std::unique_ptr<b::NativeToolExecutionHost>>(std::move(created));
    auto frozen = host->frozen_tools();
    auto identity = n::ir::tool_definitions(&frozen).data();
    require(identity && host->begin_turn("turn"));
    auto call = [&](std::string name, n::ir::Json args) {
        std::optional<b::ToolCallOutcome> result;
        require(host->submit_call(
                    {"turn", "call", std::move(name), std::move(args), 0, {0, 1, 0}, true},
                    [&](b::ToolCallOutcome value) { result.emplace(std::move(value)); }) ==
                n::Enqueue::queued);
        uv_run(&loop, UV_RUN_DEFAULT);
        require(result && std::holds_alternative<b::ToolCallResult>(*result));
        return std::get<b::ToolCallResult>(std::move(*result));
    };
    auto binding = [&](b::ToolBindingWork work) {
        std::optional<b::ToolBindingOutcome> result;
        require(host->submit_binding(std::move(work), [&](b::ToolBindingOutcome value) {
            result.emplace(std::move(value));
        }) == n::Enqueue::queued);
        uv_run(&loop, UV_RUN_DEFAULT);
        require(bool(result));
        if (auto* error = std::get_if<std::string>(&*result))
            std::fprintf(stderr, "%s\n", error->c_str());
        return std::move(*result);
    };
    auto change = [&](std::uint64_t id, bool attach) {
        auto candidate = binding(
            b::ToolBindingChange{id - 1, id, "pal.plugins_builtin.checklist.native_tools", attach});
        require(std::holds_alternative<b::ToolFacetManifest>(candidate));
        std::uint64_t retire = 0;
        auto err =
            host->publish_routes(id - 1, std::get<b::ToolFacetManifest>(std::move(candidate)),
                                 [&](std::uint64_t old) { retire = old; });
        if (err)
            std::fprintf(stderr, "%s\n", err->diagnostic.c_str());
        require(!err && retire == id - 1);
        auto receipt = binding(b::ToolBindingRelease{retire});
        require(std::holds_alternative<b::ToolBindingReleased>(receipt));
        auto current = host->frozen_tools();
        require(n::ir::tool_definitions(&current).data() == identity);
    };
    auto read = [&] { return call("call_tool", {{"alias", "read_checklist"}}); };
    require(call("upsert_checklist", {{"plan", n::ir::Json::array({{{"step", "temporary"}}})}})
                .result.value.ok);
    require(read().result.value.content.find("temporary") != std::string::npos);
    change(2, false);
    require(!read().result.value.ok &&
            !call("close_checklist", n::ir::Json::object()).result.value.ok);
    change(3, true);
    require(read().result.value.content == "No active checklist.");
    using Action = b::ToolPluginAction;
    auto manage = [&](Action action, bool changed, bool unloaded, bool attached,
                      std::uint64_t generation) {
        std::optional<b::ToolPluginReceipt> result;
        auto done = [&](b::ToolPluginReceipt value) {
            require(!result);
            result.emplace(std::move(value));
        };
        require(host->manage_plugin("checklist", action, done) == n::Enqueue::queued);
        if (!result)
            require(host->manage_plugin("checklist", Action::attach, done) == n::Enqueue::full);
        uv_run(&loop, UV_RUN_DEFAULT);
        if (result && !result->ok)
            std::fprintf(stderr, "%s\n", result->diagnostic.c_str());
        require(result && result->ok && result->diagnostic.empty() &&
                result->attached == attached && result->changed == changed &&
                result->logical_unload_committed == unloaded && result->generation == generation &&
                host->generation() == generation);
        auto surface = host->frozen_tools();
        require(n::ir::tool_definitions(&surface).data() == identity);
    };
    require(host->manage_plugin("memory", Action::detach, [](auto) { std::abort(); }) ==
            n::Enqueue::invalid);
    require(call("upsert_checklist", {{"plan", n::ir::Json::array({{{"step", "keep me"}}})}})
                .result.value.ok);
    manage(Action::attach, false, false, true, 3);
    require(read().result.value.content.find("keep me") != std::string::npos);
    manage(Action::reload, true, true, true, 5);
    require(read().result.value.content == "No active checklist.");
    manage(Action::detach, true, true, false, 6);
    require(!read().result.value.ok &&
            !call("close_checklist", n::ir::Json::object()).result.value.ok);
    manage(Action::detach, false, false, false, 6);
    manage(Action::attach, true, false, true, 7);
    require(read().result.value.content == "No active checklist.");
    host->end_turn("turn");
    bool closed = false;
    host->quiesce([&] { closed = true; });
    require(closed);
    host.reset();
    require(scope.retirement->close());
    scope.retirement.reset();
    require(uv_loop_close(&loop) == 0 && ports->retire(true));
    ports.reset();
    PyEval_RestoreThread(thread);
    return output({{"generation", 7}, {"fresh", true}}) ? 0 : 1;
}
int channel_generations(std::string root) {
    using Result = b::ChannelRelease;
    auto ports = b::make_python_language_ports({});
    require(bool(ports));
    auto factory = b::make_registered_channel_factory({{"fixture-provider",
                                                        "1.0.0",
                                                        "pal.channel.native_installed_provider",
                                                        {"fixture_provider"}}},
                                                      lease::access::make_rw(*ports), {});
    require(bool(factory));
    uv_loop_t loop{};
    require(uv_loop_init(&loop) == 0);
    auto* thread = PyEval_SaveThread();
    auto mount = [&](std::string endpoint, std::uint64_t slot) {
        auto transport = factory->create(
            &loop, {std::move(endpoint), "fixture_provider", "fixture-provider", "1.0.0"},
            slot << b::human_scope_bits);
        require(transport && transport->start(root, {}));
        return transport;
    };
    std::string id = "fixture-provider";
    auto first = mount("first", 1);
    auto old = factory->generation(id);
    require(old.has_value());
    auto second = mount("second", 2);
    require(first->close());
    first.reset();
    require(factory->release(id, *old) == Result::busy);
    require(second->close());
    second.reset();
    auto reconnect = mount("first", 1);
    require(factory->generation(id) == old && reconnect->close());
    reconnect.reset();
    require(factory->release(id, *old) == Result::released);
    auto next = mount("first", 3);
    auto current = factory->generation(id);
    require(current && current != old && factory->release(id, *old) == Result::stale);
    require(factory->generation(id) == current && next->close());
    next.reset();
    require(factory->retire(true));
    factory.reset();
    require(uv_loop_close(&loop) == 0 && ports->retire(true));
    ports.reset();
    PyEval_RestoreThread(thread);
    return output({{"changed", true}}) ? 0 : 1;
}
int cache_notice_port(std::string root, std::string module) {
    auto ports = b::make_python_language_ports({});
    require(bool(ports));
    uv_loop_t loop{};
    require(uv_loop_init(&loop) == 0);
    auto transport = b::make_queued_human_transport(
        &loop, {"fixture-external", "fixture_provider", "fixture-provider", "1.0.0"},
        std::uint64_t{1} << b::human_scope_bits, ports->create(std::move(module), "physical-1"));
    require(bool(transport));
    auto* thread = PyEval_SaveThread();
    require(transport->start(root, {}) && transport->cache_notice_capable());
    auto wait = [&](auto condition) {
        const auto expiry = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!condition() && std::chrono::steady_clock::now() < expiry) {
            (void)uv_run(&loop, UV_RUN_NOWAIT);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        require(condition());
    };
    auto acquire = [&]() {
        wait([&] { return transport->ready(); });
        auto input = std::get<b::LocalSocketMessage>(transport->take());
        auto route = input.envelope.route;
        auto snapshot = transport->route_facts(route, "fixture-external", input.request_id,
                                               "fixture-session", true);
        require(bool(snapshot));
        auto authority =
            c::UserRoute{"fixture-external", "fixture_provider", std::move(snapshot->reply_target),
                         std::move(snapshot->scope), input.request_id};
        require(transport
                    ->deliver(route, std::move(input.request_id),
                              {c::TextDelta{"answer"},
                               c::Completed{c::CompletionKind::generation, c::FinishReason::stop}})
                    .accepted());
        std::optional<b::LocalDeliveryReceipt> received;
        wait([&] {
            if (!received)
                received = transport->take_delivery();
            return received.has_value();
        });
        require(received->code == b::LocalDeliveryCode::ok);
        return authority;
    };
    auto first = acquire();
    const b::CacheNoticeCard card{"cache_warm_fixture", "compact-token", "dismiss-token",
                                  "disable-token",      50000,           60};
    std::optional<b::LocalDeliveryCode> done;
    require(transport->cache_notice(first, card, [&](b::LocalDeliveryCode code) { done = code; }) ==
            b::LocalDeliveryCode::ok);
    require(transport->cache_notice(first, card, [](b::LocalDeliveryCode) {}) ==
            b::LocalDeliveryCode::wrong_route);
    wait([&] { return done.has_value(); });
    require(done == b::LocalDeliveryCode::ok);
    b::CacheHotResult result{"cache_warm_result", b::CacheHotOutcome::compacted, {}};
    done.reset();
    require(
        transport->cache_notice(
            first,
            b::CacheHotResult{"cache_warm_invalid", b::CacheHotOutcome::failed, std::string("{}")},
            [](b::LocalDeliveryCode) {}) == b::LocalDeliveryCode::invalid_frame);
    require(transport->cache_notice(first, result, [&](b::LocalDeliveryCode code) {
        done = code;
    }) == b::LocalDeliveryCode::ok);
    require(transport->cache_notice(first, result, [](b::LocalDeliveryCode) {}) ==
            b::LocalDeliveryCode::wrong_route);
    wait([&] { return done.has_value(); });
    require(done == b::LocalDeliveryCode::ok);
    auto second = acquire();
    require(transport->cache_notice(first, result, [](b::LocalDeliveryCode) {}) ==
            b::LocalDeliveryCode::wrong_route);
    auto stale = card;
    stale.identity = "cache_warm_stale";
    require(transport->cache_notice(first, stale, [](b::LocalDeliveryCode) {}) ==
            b::LocalDeliveryCode::wrong_route);
    require(transport->cache_notice(second, b::CacheNoticeWithdraw{card.identity},
                                    [](b::LocalDeliveryCode) {}) ==
            b::LocalDeliveryCode::wrong_route);
    done.reset();
    require(transport->cache_notice(first, b::CacheNoticeWithdraw{card.identity},
                                    [&](b::LocalDeliveryCode code) { done = code; }) ==
            b::LocalDeliveryCode::ok);
    wait([&] { return done.has_value(); });
    require(done == b::LocalDeliveryCode::ok);
    require(transport->cache_notice(first, b::CacheNoticeWithdraw{card.identity},
                                    [](b::LocalDeliveryCode) {}) ==
            b::LocalDeliveryCode::wrong_route);
    require(transport->close());
    transport.reset();
    require(uv_loop_close(&loop) == 0 && ports->retire(true));
    ports.reset();
    PyEval_RestoreThread(thread);
    return 0;
}
}
int main(int argc, char** argv) {
    const bool swap = argc == 5 && std::string_view(argv[1]) == "--swap-worker";
    const bool cache = argc == 4 && std::string_view(argv[1]) == "--cache-notice";
    if (argc != 3 && !swap && !cache)
        return 2;
    PyConfig config;
    PyConfig_InitPythonConfig(&config);
    config.install_signal_handlers = 0;
    config.write_bytecode = 0;
    auto status =
        PyConfig_SetBytesString(&config, &config.program_name, PAL_NATIVE_PYTHON_EXECUTABLE);
    if (!PyStatus_Exception(status))
        status = Py_InitializeFromConfig(&config);
    PyConfig_Clear(&config);
    if (PyStatus_Exception(status))
        return 2;
    if (argc == 3 && std::string_view(argv[1]) == "--channel-generations") {
        auto code = channel_generations(argv[2]);
        auto final = Py_FinalizeEx();
        return code || final ? 1 : 0;
    }
    if (argc == 3 && std::string_view(argv[1]) == "--queue-receipts") {
        int code = 0;
        for (unsigned i = 0; i < 32 && !code; ++i)
            code = queue_receipts(argv[2]);
        auto final = Py_FinalizeEx();
        return code || final ? 1 : 0;
    }
    if (argc == 3 && std::string_view(argv[1]) == "--tool-bindings") {
        auto code = tool_bindings(argv[2]);
        auto final = Py_FinalizeEx();
        return code || final ? 1 : 0;
    }
    if (cache) {
        auto code = cache_notice_port(argv[2], argv[3]);
        auto final = Py_FinalizeEx();
        return code || final ? 1 : 0;
    }
    if (swap) {
        auto code = swap_worker(argv[2], argv[3], argv[4]);
        auto final = Py_FinalizeEx();
        return code || final ? 1 : 0;
    }
    if (std::string_view(argv[1]) == "--import-only") {
        auto* module = PyImport_ImportModule(argv[2]);
        if (!module)
            PyErr_Print();
        const bool loaded = module != nullptr;
        Py_XDECREF(module);
        auto final = Py_FinalizeEx();
        return loaded && final == 0 ? 0 : 1;
    }
    auto factory = b::make_registered_language_factory(
        {{"fixture-provider", "1.0.0", argv[2], {"fixture_provider"}}},
        b::make_python_language_ports({}));
    if (auto* failure = std::get_if<b::LanguageRegistryCode>(&factory)) {
        output({{"event", "error"},
                {"stage", "language_registry"},
                {"code", static_cast<int>(*failure)}});
        (void)Py_FinalizeEx();
        return 1;
    }
    auto* thread = PyEval_SaveThread();
    auto code = b::run_common_resident(argv[1], {}, output, c::LocalMountMode::configured, {},
                                       std::get<b::LanguageComposition>(std::move(factory)));
    PyEval_RestoreThread(thread);
    auto final = Py_FinalizeEx();
    return code == b::ResidentBootstrapCode::clean && final == 0 ? 0 : 1;
}
