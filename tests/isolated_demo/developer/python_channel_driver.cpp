#include <pal_native/transfer.hpp>
#include <utility>
#include "loop_receipt.hpp"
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
namespace transfer = pal::native_v1::transfer;

namespace b = pal::native_v1::bootstrap;
namespace c = pal::native_v1::channel;
namespace {
namespace n = pal::native_v1;
namespace w = b::swap_work;
using Owner = w::GenerationBackground;

bool output(b::presentation::Json value) {
    auto text = value.dump(-1, ' ', false, b::presentation::Json::error_handler_t::replace);
    return std::fputs(text.c_str(), stdout) >= 0 && std::fputc('\n', stdout) != EOF &&
           std::fflush(stdout) == 0;
}

struct ReviewProbe {
    unsigned claims = 0, releases = 0, mounts = 0, terminal = 0;
    bool held = false, broken = false;
    std::uint64_t ticket = 0;
    std::optional<Owner::ReviewResult> result;
    std::vector<std::pair<std::string, bool>> sleep;

    n::LoopCommands<ReviewProbe> commands{lease::access::make_rw(*this)};
    bool refuse;
    explicit ReviewProbe(bool deny) : refuse(deny) {}
    template <auto Method> auto bind() const noexcept {
        return [p = commands.port()](auto... args) noexcept {
            return p->template call<Method>(transfer::move(args)...);
        };
    }
    n::Enqueue claim(n::ReceiptSink<n::ControlClaimReceipt> sink) noexcept {
        if (++claims == 1)
            return n::Enqueue::full;
        held = true;
        if (sink(n::ControlClaimed{{71, n::ControlWorkKind::memory_maintenance}}) !=
            n::ReceiptDelivery::delivered)
            broken = true;
        return n::Enqueue::queued;
    }
    n::Enqueue release(n::ControlLease hold,
                       n::ReceiptSink<n::ControlReleaseDisposition> sink) noexcept {
        if (!held || hold.reference != 71)
            broken = true;
        if (++releases == 1)
            return n::Enqueue::full;
        held = false;
        if (sink(n::ControlReleaseDisposition::released) != n::ReceiptDelivery::delivered)
            broken = true;
        return n::Enqueue::queued;
    }
    bool unexpected_notice(c::UserRoute, Owner::Notice) noexcept {
        broken = true;
        return false;
    }
    bool mount(Owner::Published) noexcept {
        ++mounts;
        return held;
    }
    void unexpected_final(std::string, std::optional<n::memory::swap_generation::Result>, bool,
                          bool, bool) noexcept {
        broken = true;
    }
    void fatal() noexcept {
        broken = true;
    }
    void sleeping(std::string component, bool active) noexcept {
        if (held != active)
            broken = true;
        sleep.emplace_back(transfer::move(component), active);
    }
    n::Enqueue begin(std::uint64_t key) noexcept {
        if (!held || ticket)
            broken = true;
        ticket = key;
        return refuse ? n::Enqueue::full : n::Enqueue::queued;
    }
    void finish(Owner::ReviewResult value) noexcept {
        ++terminal;
        result.emplace(transfer::move(value));
    }
    bool run(uv_loop_t* loop, std::string root, std::string mode, std::string generation,
             Owner::Candidate candidate, n::port::Owner<n::memory::swap_facet::Operation> facet,
             std::optional<w::Receipt>* joined) {
        Owner owner(
            loop, root,
            Owner::Control{bind<&ReviewProbe::claim>(), bind<&ReviewProbe::release>(),
                           [] { return true; }, [] { return false; }},
            Owner::Publication{bind<&ReviewProbe::unexpected_notice>(), bind<&ReviewProbe::mount>(),
                               bind<&ReviewProbe::unexpected_final>()},
            Owner::Lifecycle{[] {}, bind<&ReviewProbe::fatal>(), bind<&ReviewProbe::sleeping>()});
        auto run = candidate.evidence.run;
        if (owner.schedule_review({run, generation, transfer::move(facet),
                                   bind<&ReviewProbe::begin>(), bind<&ReviewProbe::finish>()}) !=
            n::Enqueue::queued)
            return false;
        if (owner.schedule_review({}) != n::Enqueue::full)
            broken = true;
        if (mode == "generation-bg-stop-wait")
            owner.stop();
        while (!ticket && !result)
            uv_run(loop, UV_RUN_ONCE);
        if (ticket && mode != "generation-bg-refuse") {
            if (owner.reviewed(ticket + 1, Owner::Unchanged{}) != n::Enqueue::invalid)
                broken = true;
            if (mode == "generation-bg-stop")
                owner.stop();
            if (mode == "generation-bg-wrong")
                candidate.evidence.run += "wrong";
            Owner::ReviewReply reply = transfer::move(candidate);
            if (mode == "generation-bg-keep")
                reply.emplace<Owner::Unchanged>();
            if (owner.reviewed(ticket, transfer::move(reply)) != n::Enqueue::queued ||
                owner.reviewed(ticket, Owner::Unchanged{}) != n::Enqueue::invalid)
                broken = true;
        }
        while (!result)
            uv_run(loop, UV_RUN_ONCE);
        owner.stop();
        uv_run(loop, UV_RUN_DEFAULT);
        const bool started = mode != "generation-bg-stop-wait";
        if (started ? sleep != std::vector<std::pair<std::string, bool>>{{"dreaming:" + run, true},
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
        joined->emplace();
        joined->value().generation.emplace(std::get<n::memory::swap_generation::Result>(
            std::exchange(result, {}).value().outcome));
        return true;
    }
};
struct SwapDriver {
    uv_loop_t* loop;
    w::Lane lane;
    std::optional<w::Receipt> joined;
    explicit SwapDriver(uv_loop_t* value) : loop(value), lane(value) {}
    bool step(w::Command command) {
        joined.reset();
        fixture::LoopReceipt<w::Receipt> done;
        if (w::submit(lane.port(), transfer::move(command), done.callback()) != n::Enqueue::queued)
            return false;
        joined.emplace(done.join(loop));
        return true;
    }
    bool reviewed(std::string id, std::string mode, std::string root, std::string generation,
                  b::ReviewProviderFactory* factory) {
        auto receipt = b::presentation::Json::parse(id, nullptr, false);
        if (!receipt.is_object() || !receipt.contains("cursor") ||
            !receipt["cursor"].is_number_unsigned())
            return false;
        for (auto key : {"candidate", "run", "report", "before", "after"})
            if (!receipt.contains(key) || !receipt[key].is_string())
                return false;

        Owner::Candidate candidate{
            receipt["candidate"].get<std::string>(),
            {receipt["run"].get<std::string>(), receipt["report"].get<std::string>(),
             receipt["before"].get<std::string>(), receipt["after"].get<std::string>(),
             receipt["cursor"].get<std::uint64_t>()}};
        auto facet = factory->make_swap_generation({root, "sqlite_vec_l3", generation});
        if (mode == "generation-reviewed")
            return step(n::memory::swap_generation::Reviewed{
                root, generation, std::exchange(candidate.generation, {}),
                std::exchange(candidate.evidence, {}), transfer::move(facet)});

        ReviewProbe probe(mode == "generation-bg-refuse");
        return probe.run(loop, transfer::move(root), transfer::move(mode),
                         transfer::move(generation), transfer::move(candidate),
                         transfer::move(facet), &joined);
    }
    bool present(char const* event) {
        if (!joined || !joined->generation)
            return false;
        auto const* r = &*joined->generation;
        return output(
            {{"event", event},
             {"stage", static_cast<int>(r->stage)},
             {"job", r->job},
             {"diagnostic", r->diagnostic},
             {"creation", r->creation ? b::presentation::Json(static_cast<int>(r->creation->extent))
                                      : b::presentation::Json(nullptr)},
             {"data", r->data ? b::presentation::Json(static_cast<int>(r->data->stage))
                              : b::presentation::Json(nullptr)},
             {"physical", r->physical ? b::presentation::Json(static_cast<int>(r->physical->code))
                                      : b::presentation::Json(nullptr)},
             {"publication", r->publication ? b::presentation::Json(static_cast<int>(
                                                  r->publication->settlement.extent))
                                            : b::presentation::Json(nullptr)},
             {"released",
              r->release && r->release->stage == n::memory::active_fence::Stage::complete},
             {"work_error", joined->work_error}});
    }
};

int swap_worker(std::string root, std::string id, std::string mode) {

    namespace l3 = n::memory::l3_inventory;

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
    auto cfg = transfer::move(config).value;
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
        input.active_provider.assign("sqlite_vec_l3");
        input.mem_ref.assign(transfer::move(id));
        input.kind.emplace("fact");
        auto* state = PyEval_SaveThread();
        struct Capture final {
            lease::access::exclusive_access<std::optional<recall::FacetReply>> output;
            explicit Capture(decltype(output) value) : output(transfer::move(value)) {}
            void finish(recall::FacetReply result) noexcept {
                output->emplace(transfer::move(result));
            }
        };
        auto result = recall::run(
            transfer::move(input), [operation = transfer::move(operation)](recall::Query q) {
                uv_loop_t loop{};
                if (uv_loop_init(&loop))
                    return recall::FacetReply{};
                std::optional<recall::FacetReply> value;
                operation->start(&loop, transfer::move(q),
                                 pal::native_v1::port::make<recall::Reply, Capture>(
                                     lease::access::make_rw(value)));
                uv_run(&loop, UV_RUN_DEFAULT);
                if (uv_loop_close(&loop) || !value)
                    return recall::FacetReply{};
                return transfer::move(value).value();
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
    SwapDriver driver{&loop};
    auto* thread = PyEval_SaveThread();
    if (mode.starts_with("generation-")) {
        const bool is_review = mode == "generation-reviewed" || mode.starts_with("generation-bg-");
        bool ok =
            is_review ? driver.reviewed(id, mode, root, selected->generation, factory.get())
            : mode == "generation-new"
                ? driver.step(w::CreateGeneration{
                      root, selected->generation, "sqlite_vec_l3", "sqlite_vec_l3",
                      factory->make_swap_generation({root, "sqlite_vec_l3", selected->generation})})
                : driver.step(
                      w::PrepareGeneration{root, id,
                                           factory->make_swap_generation(
                                               {root, "sqlite_vec_l3", selected->generation})});
        if (ok && (!is_review || driver.joined))
            ok = driver.present(is_review ? "final" : "prepared");
        if (ok && driver.joined && driver.joined->generation->next && mode != "generation-pause") {
            if (mode == "generation-wait") {
                char buffer[32]{};
                ok = std::fgets(buffer, sizeof(buffer), stdin) != nullptr;
            }
            if (ok) {
                auto work = *std::exchange(driver.joined->generation->next, {});
                ok = driver.step(
                         w::FinishGeneration{transfer::move(work), w::NoticeAuthority::no_route}) &&
                     driver.present("final");
            }
        }
        if (ok && mode == "generation-pause" && driver.joined->generation->next) {
            driver.joined->generation->next.reset();
            ok = driver.step(w::Pause{root, id});
            if (ok && driver.joined->status) {
                auto* value = std::get_if<l3::SwapStatusSnapshot>(&*driver.joined->status);
                ok = value && value->pause_committed;
                if (value)
                    output({{"event", "paused"}, {"job", value->job}});
            } else
                ok = false;
        }
        driver.joined.reset();
        auto loop_code = uv_loop_close(&loop);
        factory.reset();
        auto retired = ports->retire(ok && !loop_code);
        ports.reset();
        auto closed = guard->close();
        PyEval_RestoreThread(thread);
        return ok && retired && closed.ok() && !loop_code ? 0 : 1;
    }
    bool ok = driver.step(w::Start{root, id, factory->make_swap_index()});
    unsigned batches = 0;
    if (ok) {
        auto result = std::exchange(driver.joined->result, {});
        output({{"event", "launch"},
                {"code", static_cast<int>(result.code)},
                {"job", result.job},
                {"diagnostic", result.diagnostic},
                {"work_error", driver.joined->work_error}});
        if (mode == "pause" && result.next) {
            result.next.reset(); // exact launch receipt driver.joined, no batch in flight
            ok = driver.step(w::Pause{root, id});
            if (ok && driver.joined->status) {
                auto* value = std::get_if<l3::SwapStatusSnapshot>(&*driver.joined->status);
                ok = value && value->pause_committed;
                if (value)
                    output({{"event", "paused"}, {"job", value->job}});
            } else
                ok = false;
        } else if (mode == "interrupt" && result.next) {
            ok = driver.step(w::Interrupt{*std::exchange(result.next, {})});
            if (ok)
                lease::access::make_rw(result).assign(std::exchange(driver.joined->result, {}));
        } else {
            while (result.next && ok) {
                ++batches;
                ok = driver.step(w::Next{*std::exchange(result.next, {})});
                if (ok)
                    lease::access::make_rw(result).assign(std::exchange(driver.joined->result, {}));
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
                    {"work_error", driver.joined->work_error}});
    }
    driver.joined.reset();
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

    struct Facts {
        unsigned completions{}, destructions{};
        std::string text;
    };
    struct Control final {
        lease::access::exclusive_access<Facts> facts;
        explicit Control(decltype(facts) slot) : facts(transfer::move(slot)) {}
        void finish(std::string value) noexcept {
            ++facts->completions;
            facts->text.assign(transfer::move(value));
        }
        ~Control() {
            ++facts->destructions;
        }
    };
    require(
        PyRun_SimpleString(
            "from tests.isolated_demo.developer import python_queue_receipt_fixture as fixture\nfixture.install()") ==
        0);
    auto ports = b::make_python_language_ports({});
    require(bool(ports));
    auto detached = ports->create("fixture", "detached", {}, {});
    require(detached && std::get<b::QueueRead>(detached->take_input()) == b::QueueRead::failed &&
            std::get<b::QueueRead>(detached->take_receipt()) == b::QueueRead::failed &&
            detached->submit({}) == b::LocalDeliveryCode::io && detached->close());
    b::ToolFacetMount mount;
    mount.services.candidates.push_back({"base", "1.0.0"});
    mount.services.candidates.push_back({"extension", "2.0.0", true, {"base"}, true, false, true});
    Facts first, malformed, later;
    auto scope = ports->create_tool_facet(root, transfer::move(mount));
    require(scope.facet && scope.retirement && !scope.events && !scope.observations);
    scope.facet->start_control(
        7, "twice",
        pal::native_v1::port::make<pal::native_v1::port::Completion<std::string>, Control>(
            lease::access::make_rw(first)));
    require(first.completions == 1 && first.destructions == 1 && first.text == "original");
    scope.facet->start_control(
        7, "malformed",
        pal::native_v1::port::make<pal::native_v1::port::Completion<std::string>, Control>(
            lease::access::make_rw(malformed)));
    require(malformed.completions == 0 && malformed.destructions == 1);
    scope.facet->start_control(
        7, "later",
        pal::native_v1::port::make<pal::native_v1::port::Completion<std::string>, Control>(
            lease::access::make_rw(later)));
    require(scope.facet->lifecycle(b::ToolFacetLifecycleKind::begin_turn, "turn", {},
                                   {{{"endpoint", "channel", "reply", "scope", {}}}}));
    scope.facet.reset();
    require(scope.retirement->close());
    require(later.completions == 1 && later.destructions == 1 && later.text == "settled");
    require(PyRun_SimpleString("fixture.verify()") == 0);
    return 0;
}
void diagnose(std::string text) {
    std::fputs(text.c_str(), stderr);
    std::fputc('\n', stderr);
}
struct BindingProbe {
    b::NativeToolExecutionHost* host;
    uv_loop_t* loop;
    auto call(std::string name, n::ir::Json args) {
        fixture::LoopReceipt<b::ToolCallOutcome> receipt;
        require(
            host->submit_call(
                {"turn", "call", transfer::move(name), transfer::move(args), 0, {0, 1, 0}, true},
                receipt.callback()) == n::Enqueue::queued);
        uv_run(loop, UV_RUN_DEFAULT);
        require(receipt.ready());
        auto result = receipt.join(loop);
        require(std::holds_alternative<b::ToolCallResult>(result));
        return std::get<b::ToolCallResult>(transfer::move(result));
    }
    auto binding(b::ToolBindingWork work) {
        fixture::LoopReceipt<b::ToolBindingOutcome> receipt;
        require(host->submit_binding(transfer::move(work), receipt.callback()) ==
                n::Enqueue::queued);
        uv_run(loop, UV_RUN_DEFAULT);
        require(receipt.ready());
        auto result = receipt.join(loop);

        if (auto* error = std::get_if<std::string>(&result))
            diagnose(*error);
        return result;
    }
    void change(std::uint64_t id, bool attach, auto identity) {
        auto candidate = binding(
            b::ToolBindingChange{id - 1, id, "pal.plugins_builtin.checklist.native_tools", attach});
        require(std::holds_alternative<b::ToolFacetManifest>(candidate));
        fixture::LoopReceipt<std::uint64_t> retired;
        auto err = host->publish_routes(
            id - 1, std::get<b::ToolFacetManifest>(transfer::move(candidate)), retired.callback());
        if (err)
            diagnose(err->diagnostic);
        require(!err && retired.ready());
        auto retire = retired.join(loop);
        require(retire == id - 1);
        auto receipt = binding(b::ToolBindingRelease{retire});
        require(std::holds_alternative<b::ToolBindingReleased>(receipt));
        auto current = host->frozen_tools();
        require(n::ir::tool_definitions(&current).data() == identity);
    }
    auto read() {
        return call("call_tool", {{"alias", "read_checklist"}});
    };
    using Action = b::ToolPluginAction;
    void manage(Action action, bool changed, bool unloaded, bool attached, std::uint64_t generation,
                auto identity) {
        fixture::LoopReceipt<b::ToolPluginReceipt> receipt;
        auto done = receipt.callback();
        require(host->manage_plugin("checklist", action, done) == n::Enqueue::queued);
        if (!receipt.ready())
            require(host->manage_plugin("checklist", Action::attach, done) == n::Enqueue::full);
        uv_run(loop, UV_RUN_DEFAULT);
        require(receipt.ready());
        auto result = receipt.join(loop);
        if (!result.ok)
            diagnose(result.diagnostic);
        require(result.ok && result.diagnostic.empty() && result.attached == attached &&
                result.changed == changed && result.logical_unload_committed == unloaded &&
                result.generation == generation && host->generation() == generation);
        auto surface = host->frozen_tools();
        require(n::ir::tool_definitions(&surface).data() == identity);
    }

    void verify(auto identity) {
        require(call("upsert_checklist", {{"plan", n::ir::Json::array({{{"step", "temporary"}}})}})
                    .result.value.ok);
        require(read().result.value.content.find("temporary") != std::string::npos);
        change(2, false, identity);
        require(!read().result.value.ok &&
                !call("close_checklist", n::ir::Json::object()).result.value.ok);
        change(3, true, identity);
        require(read().result.value.content == "No active checklist.");
        require(host->manage_plugin("memory", Action::detach, [](auto) { std::abort(); }) ==
                n::Enqueue::invalid);
        require(call("upsert_checklist", {{"plan", n::ir::Json::array({{{"step", "keep me"}}})}})
                    .result.value.ok);
        manage(Action::attach, false, false, true, 3, identity);
        require(read().result.value.content.find("keep me") != std::string::npos);
        manage(Action::reload, true, true, true, 5, identity);
        require(read().result.value.content == "No active checklist.");
        manage(Action::detach, true, true, false, 6, identity);
        require(!read().result.value.ok &&
                !call("close_checklist", n::ir::Json::object()).result.value.ok);
        manage(Action::detach, false, false, false, 6, identity);
        manage(Action::attach, true, false, true, 7, identity);
        require(read().result.value.content == "No active checklist.");
        host->end_turn("turn");
        fixture::LoopReceipt<bool> closed;
        host->quiesce([notify = closed.callback()] { notify(true); });
        require(closed.ready());
    }
};
int tool_bindings(std::string root) {

    auto ports = b::make_python_language_ports({});
    uv_loop_t loop{};
    require(ports && uv_loop_init(&loop) == 0);
    auto* thread = PyEval_SaveThread();
    b::ToolFacetMount mount;
    mount.services.candidates.push_back({"checklist", "1.0.0"});
    auto scope = ports->create_tool_facet(root, transfer::move(mount));
    require(scope.facet && scope.retirement);
    b::NativeToolHostOptions options;
    lease::access::make_rw(options.facet).assign(std::exchange(scope.facet, {}));
    options.installed_tool_plugins.assign({"checklist"});
    auto created = b::NativeToolExecutionHost::create(&loop, transfer::move(options));
    require(std::holds_alternative<std::unique_ptr<b::NativeToolExecutionHost>>(created));
    auto host = std::get<std::unique_ptr<b::NativeToolExecutionHost>>(transfer::move(created));
    auto frozen = host->frozen_tools();
    auto identity = n::ir::tool_definitions(&frozen).data();
    require(identity && host->begin_turn("turn", {}, {}));
    BindingProbe{host.get(), &loop}.verify(identity);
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
    auto mount = [](b::ExternalChannelFactoryPort* factory, uv_loop_t* loop, std::string root,
                    std::string endpoint, std::uint64_t slot) {
        auto transport = factory->create(
            loop, {transfer::move(endpoint), "fixture_provider", "fixture-provider", "1.0.0"},
            slot << b::human_scope_bits);
        require(transport && transport->start(root, {}));
        return transport;
    };
    std::string id = "fixture-provider";
    auto first = mount(factory.get(), &loop, root, "first", 1);
    auto old = factory->generation(id);
    require(old.has_value());
    auto second = mount(factory.get(), &loop, root, "second", 2);
    require(first->close());
    first.reset();
    require(factory->release(id, *old) == Result::busy);
    require(second->close());
    second.reset();
    auto reconnect = mount(factory.get(), &loop, root, "first", 1);
    require(factory->generation(id) == old && reconnect->close());
    reconnect.reset();
    require(factory->release(id, *old) == Result::released);
    auto next = mount(factory.get(), &loop, root, "first", 3);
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
struct NoticeProbe {
    b::HumanPhysicalTransport* transport;
    uv_loop_t* loop;
    template <class F, class... Args> void wait(F condition, Args... args) {
        const auto expiry = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!condition(args...) && std::chrono::steady_clock::now() < expiry) {
            (void)uv_run(loop, UV_RUN_NOWAIT);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        require(condition(args...));
    }
    c::UserRoute acquire() {
        wait([](auto* port) { return port->ready(); }, transport);
        auto input = std::get<b::LocalSocketMessage>(transport->take());
        auto route = input.envelope.route;
        auto snapshot = transport->route_facts(route, "fixture-external", input.request_id,
                                               "fixture-session", true);
        require(bool(snapshot));
        auto authority = c::UserRoute{"fixture-external", "fixture_provider",
                                      std::exchange(snapshot->reply_target, {}),
                                      std::exchange(snapshot->scope, {}), input.request_id};
        require(transport
                    ->deliver(route, std::exchange(input.request_id, {}),
                              {c::TextDelta{"answer"},
                               c::Completed{c::CompletionKind::generation, c::FinishReason::stop}})
                    .accepted());
        std::optional<b::LocalDeliveryReceipt> received;
        wait(
            [](auto* port, auto* received) {
                if (auto receipt = port->take_delivery())
                    received->emplace(transfer::move(receipt).value());
                return received->has_value();
            },
            transport, &received);
        require(received->code == b::LocalDeliveryCode::ok);
        return authority;
    }
    void verify() {
        auto first = acquire();
        const b::CacheNoticeCard card{"cache_warm_fixture", "compact-token", "dismiss-token",
                                      "disable-token",      50000,           60};
        fixture::LoopReceipt<b::LocalDeliveryCode> done;
        require(transport->cache_notice(first, card, done.callback()) == b::LocalDeliveryCode::ok);
        require(transport->cache_notice(first, card, [](b::LocalDeliveryCode) {}) ==
                b::LocalDeliveryCode::wrong_route);
        wait([](auto* slot) { return slot->ready(); }, &done);
        require(done.join(loop) == b::LocalDeliveryCode::ok);
        b::CacheHotResult result{"cache_warm_result", b::CacheHotOutcome::compacted, {}};

        require(transport->cache_notice(
                    first,
                    b::CacheHotResult{"cache_warm_invalid", b::CacheHotOutcome::failed,
                                      std::string("{}")},
                    [](b::LocalDeliveryCode) {}) == b::LocalDeliveryCode::invalid_frame);
        require(transport->cache_notice(first, result, done.callback()) ==
                b::LocalDeliveryCode::ok);
        require(transport->cache_notice(first, result, [](b::LocalDeliveryCode) {}) ==
                b::LocalDeliveryCode::wrong_route);
        wait([](auto* slot) { return slot->ready(); }, &done);
        require(done.join(loop) == b::LocalDeliveryCode::ok);
        auto second = acquire();
        require(transport->cache_notice(first, result, [](b::LocalDeliveryCode) {}) ==
                b::LocalDeliveryCode::wrong_route);
        auto stale = card;
        stale.identity.assign("cache_warm_stale");
        require(transport->cache_notice(first, stale, [](b::LocalDeliveryCode) {}) ==
                b::LocalDeliveryCode::wrong_route);
        require(transport->cache_notice(second, b::CacheNoticeWithdraw{card.identity},
                                        [](b::LocalDeliveryCode) {}) ==
                b::LocalDeliveryCode::wrong_route);

        require(transport->cache_notice(first, b::CacheNoticeWithdraw{card.identity},
                                        done.callback()) == b::LocalDeliveryCode::ok);
        wait([](auto* slot) { return slot->ready(); }, &done);
        require(done.join(loop) == b::LocalDeliveryCode::ok);
        require(transport->cache_notice(first, b::CacheNoticeWithdraw{card.identity},
                                        [](b::LocalDeliveryCode) {}) ==
                b::LocalDeliveryCode::wrong_route);
    }
};
int cache_notice_port(std::string root, std::string module) {
    auto ports = b::make_python_language_ports({});
    require(bool(ports));
    uv_loop_t loop{};
    require(uv_loop_init(&loop) == 0);
    auto transport = b::make_queued_human_transport(
        &loop, {"fixture-external", "fixture_provider", "fixture-provider", "1.0.0"},
        std::uint64_t{1} << b::human_scope_bits,
        ports->create(transfer::move(module), "physical-1", {}, {}));
    require(bool(transport));
    auto* thread = PyEval_SaveThread();
    require(transport->start(root, {}) &&
            b::supports(transport->capabilities(), b::ChannelCapabilities::cache_notice));
    NoticeProbe{transport.get(), &loop}.verify();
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
    auto configured =
        PyConfig_SetBytesString(&config, &config.program_name, PAL_NATIVE_PYTHON_EXECUTABLE);
    auto status = PyStatus_Exception(configured) ? configured : Py_InitializeFromConfig(&config);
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
    auto code =
        b::run_common_resident(argv[1], {}, output, c::LocalMountMode::configured,
                               std::get<b::LanguageComposition>(transfer::move(factory)), false);
    PyEval_RestoreThread(thread);
    auto final = Py_FinalizeEx();
    return code == b::ResidentBootstrapCode::clean && final == 0 ? 0 : 1;
}
