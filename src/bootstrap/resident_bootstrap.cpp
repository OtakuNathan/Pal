#include "pal_native/bind_once.hpp"
#include "pal_native/loop_commands.hpp"
#include "pal_native/loop_inbox.hpp"
#include "../include/pal_native/stdio_line.hpp"
#include "pal_native/interop/uv/walk/handles.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "resident_bootstrap.hpp"
#include "resident_debug_dump.hpp"
#include "native_tool_execution.hpp"
#include "core_observation.hpp"
#include "channel_observation.hpp"
#include "channel_send.hpp"
#include "channel_attachment.hpp"
#include "channel_management.hpp"
#include "channel_auth.hpp"
#include "memory_observation.hpp"
#include "memory_history.hpp"
#include "memory_commit.hpp"
#include "memory_dreaming.hpp"
#include "failure_observation.hpp"
#include "model_observation.hpp"
#include "plugin_observation.hpp"
#include "plugin_rescan.hpp"
#include "package_observation.hpp"
#include "package_operation.hpp"
#include "package_runtime.hpp"
#include "package_activation.hpp"
#include "text_exchange.hpp"
#include "../history/revision_archive.hpp"
#include "plugin_inventory_work.hpp"
#include "installed_language_plan.hpp"
#include "plugin_hub.hpp"
#include "cache_reminder_owner.hpp"
#include <filesystem>
#include <set>
#include "../history/l3_directory.hpp"
#include "local_resident_text.hpp"
#include "memory_review_control.hpp"
#include "memory_swap_background.hpp"
#include "memory_swap_generation_background.hpp"
#include "receipt_watch.hpp"
#include <latch>
#include "../include/pal_native/static_flow.hpp"
#include "../include/pal_native/interop/uv/handle.hpp"
#include "../include/pal_native/storage/owner.hpp"
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/read_range.hpp"
#include "../include/pal_native/variant_access.hpp"
#include <csignal>
#include <uv.h>

namespace pal::native_v1::bootstrap {
using namespace presentation;
namespace m = model;
namespace {
// Cold startup joins only existing physical receipt tickets. There is no
// stdin/socket consumer, normal-turn reducer, or second model dispatcher.
class ColdDialogueJoiner final {
    uv_loop_t loop_{};
    const bool ready_ = uv_loop_init(&loop_) == 0;

  public:
    ResidentSlot<DialogueJoiner, ColdDialogueJoiner> port{this};
    ColdDialogueJoiner() = default;
    ColdDialogueJoiner(ColdDialogueJoiner const&) = delete;
    ~ColdDialogueJoiner() {
        if (ready_ && uv_loop_close(&loop_))
            std::terminate();
    }
    int wait_identity(int fd) {
        if (!ready_ || fd < 0)
            return UV_EINVAL;
        ReceiptWatch watch(&loop_);
        if (auto code = watch.arm(fd))
            return code;
        while (!watch.ready())
            if (!uv_run(&loop_, UV_RUN_ONCE) && !watch.ready())
                std::terminate();
        return watch.take();
    }
    std::optional<swap_work::Receipt> memory_work(swap_work::Command command) noexcept {
        if (!ready_)
            return {};
        LoopInbox<swap_work::Receipt> joined;
        // This cold join scope owns both the callback and the destination
        // until the one FF receiver on this loop has completed.
        swap_work::Lane work(&loop_);
        auto receive = [port = joined.route()](swap_work::Receipt value) {
            port->send(transfer::move(value));
        };
        if (swap_work::submit(work.port(), transfer::move(command), transfer::move(receive)) !=
            Enqueue::queued)
            return {};
        while (!joined.ready())
            if (!uv_run(&loop_, UV_RUN_ONCE) && !joined.ready())
                std::terminate();
        return joined.take();
    }
    std::optional<DialogueStep> join(DialogueOwner* owner, DialogueStep step, JoinScope) {
        if (!ready_)
            return {};
        while (auto* wait = std::get_if<DialogueWait>(&step)) {
            if (wait->delta || wait_identity(wait->fd))
                return {};
            transfer::install(&step, owner->advance(wait->ticket));
        }
        return step;
    }
};
class CommonTextTrace final {
  private:
    ::pal::native_v1::ResidentSlot<::pal::native_v1::Observer, CommonTextTrace> observer_slot_{
        this};

  public:
    [[nodiscard]] auto bind_observer() {
        return observer_slot_.bind_observer();
    }

  private:
    // Resident emits stopped once after joining its loop. Startup failure never waits here.
    std::latch done_{1};

  public:
    void observe(Trace) noexcept {}
    void stopped() noexcept {
        done_.count_down();
    }
    void wait() noexcept {
        done_.wait();
    }
};
class CommonTextService final {
    // One service write lineage. Facet callbacks borrow the same stable
    // loop-local port until their shutdown continuations have joined.
    using ServicePort = LoopCommands<CommonTextService>;
    // ServicePort exposes only a stable lineage. Apply the full operation on
    // the loop owner so a nested callback never borrows a member through it.
    void review_reply(std::uint64_t ticket, std::string run,
                      swap_work::GenerationBackground::ReviewReply reply) {
        if (generation_background_->reviewed(ticket, transfer::move(reply)) != Enqueue::queued)
            report({{"event", "memory_review_stale_reply"}, {"run", run}});
    }
    void package_delivered(package_completion::Stamp receipt, std::string scope) {
        if (package_jobs_)
            package_jobs_->delivered(transfer::move(receipt), transfer::move(scope));
    }
    Enqueue submit_package(config::packages::job::Launch launch, std::stop_token stop,
                           plugin_inventory_work::PrepareDone done) {
        if (!package_flow_ || !host_ || !host_->physical_admission_current() || !installed_)
            return Enqueue::closed;
        if (std::holds_alternative<config::packages::job::Uninstall>(launch.operation)) {
            if (!removal_flow_)
                return Enqueue::closed;
            return removal_flow_->start(
                {root_, {installed_->python, installed_->source_root}, transfer::move(launch)},
                stop, transfer::move(done));
        }
        return package_flow_->start(
            {root_, {installed_->python, installed_->source_root}, transfer::move(launch)}, stop,
            transfer::move(done));
    }
    Enqueue removal_work(plugin_inventory_work::Port<package_removal::Work::Result> slot,
                         package_removal::Work work,
                         std::function<void(package_removal::Joined)> done) {
        if (!configuration_loop_)
            return Enqueue::closed;
        return package_removal::submit(loop_work_->port(), transfer::move(slot),
                                       transfer::move(work), transfer::move(done));
    }
    Enqueue removal_change(config::packages::removal::Ticket request, std::string id,
                           package_removal::Done done) {
        if (!package_binding_ || scan_attempt_ || !host_ || !host_->physical_admission_current())
            return Enqueue::closed;
        return package_binding_->remove(transfer::move(request), transfer::move(id),
                                        transfer::move(done));
    }
    Enqueue package_work(plugin_inventory_work::Port<package_publication::Work::Result> slot,
                         package_publication::Work work,
                         std::function<void(package_publication::Joined)> done) {
        if (!configuration_loop_)
            return Enqueue::closed;
        return package_publication::submit(loop_work_->port(), transfer::move(slot),
                                           transfer::move(work), transfer::move(done));
    }
    Enqueue package_scan(plugin_inventory_work::Port<package_activation::Scan::Result> slot,
                         config::packages::Kind kind, package_activation::Scanned done) {
        if (!configuration_loop_)
            return Enqueue::closed;
        return package_activation::submit(loop_work_->port(), transfer::move(slot), {root_, kind},
                                          transfer::move(done));
    }
    Enqueue package_change(package_publication::Change request,
                           package_publication::ChangedDone done) {
        if (!package_binding_ || scan_attempt_ || !host_ || !host_->physical_admission_current())
            return Enqueue::closed;
        return package_binding_->change(transfer::move(request), transfer::move(done));
    }
    void package_release(std::string job) {
        if (package_binding_)
            package_binding_->release(transfer::move(job));
    }
    void package_catalogue(config::plugins::Roster roster) {
        scan_catalogue_.commit(transfer::move(roster));
    }
    Enqueue start_package(std::string turn, package_operation::Request request,
                          package_runtime::Done done,
                          lease::access::shared_access<LocalResidentTextChannel const> channel) {
        if (!package_jobs_ || !host_ || !host_->physical_admission_current())
            return Enqueue::closed;
        auto route = effects_.invocation_route(turn);
        package_runtime::Notify notify;
        if (route && resident_view_) {
            auto publish = package_jobs_->notifier({transfer::move(turn), *transfer::move(route)},
                                                   [channel] { channel->wake_observations(); });
            // Shutdown timer receipts can finish the job before LoopService::shutdown.
            // No subsequent admission can consume a notice after the stop latch.
            if (publish)
                lease::access::make_rw(notify).assign(
                    [view = resident_view_,
                     publish = transfer::move(publish)](config::packages::job::Notify notice)
                        -> std::optional<config::packages::Failure> {
                        if (view().quiescing)
                            return config::packages::Failure{
                                "Package completion delivery is stopping"};
                        return publish(transfer::move(notice));
                    });
        }
        std::stop_source stop;
        auto execute = [port = callback_,
                        token = stop.get_token()](config::packages::job::Launch launch,
                                                  plugin_inventory_work::PrepareDone finish) {
            return port->call<&CommonTextService::submit_package>(transfer::move(launch), token,
                                                                  transfer::move(finish));
        };
        return package_jobs_->start({std::exchange(request.operation, {}), request.wait,
                                     transfer::move(execute), transfer::move(notify),
                                     [stop]() { stop.request_stop(); }},
                                    transfer::move(done));
    }
    void package_status(package_observation::Query query, package_runtime::Done done) {
        if (!package_jobs_)
            return done(config::packages::Failure{"package service unavailable"});
        package_jobs_->inspect(std::exchange(query.jobs, {}), query.wait, transfer::move(done));
    }
    Enqueue read_packages(plugin_inventory_work::Port<config::packages::Outcome> slot,
                          config::packages::Jobs jobs, std::optional<std::string> active,
                          package_runtime::Done done) {
        auto root = root_;
        if (!configuration_loop_)
            return Enqueue::closed;
        return plugin_inventory_work::submit_read(loop_work_->port(), transfer::move(slot),
                                                  transfer::move(root), transfer::move(jobs),
                                                  transfer::move(active), transfer::move(done));
    }
    Enqueue write_job(plugin_inventory_work::Port<config::packages::job::Stored> slot,
                      config::packages::job::Write write, plugin_inventory_work::WriteDone done) {
        auto root = root_;
        if (!configuration_loop_ || !host_ || !host_->physical_admission_current())
            return Enqueue::closed;
        return plugin_inventory_work::submit_write(loop_work_->port(), transfer::move(slot),
                                                   transfer::move(root), transfer::move(write),
                                                   transfer::move(done));
    }
    void package_idle() {
        if (std::exchange(package_shutdown_pending_, false))
            return shutdown_after_package();
        finish_deferred_close();
    }
    void package_failure(config::packages::Failure failure) {
        report({{"event", "package_runtime_failed"},
                {"reason", std::exchange(failure.diagnostic, {})},
                {"system", failure.system}});
    }
    void plugin_inspected(InstalledRegistryObservation value) {
        auto ticket = *ticket_;
        auto reply = host_->finish_text_plugin_inspection(ticket, transfer::move(value));
        finish_configuration(transfer::move(reply));
    }
    void scan_attached(plugin_rescan::batch::Step step, ToolPluginReceipt receipt) {
        auto joined = scan_attempt_->settled(
            transfer::move(step), receipt.ok && receipt.attached,
            receipt.diagnostic.empty() ? "Plugin attachment failed. Inspect the plugin lifecycle."
                                       : std::exchange(receipt.diagnostic, {}));
        advance_scan(transfer::move(joined));
    }
    std::optional<plugin_observation::Snapshot> inspect_plugins() {
        if (!ticket_ || !host_ || !memberships_)
            return {};
        auto declarations = scan_catalogue_.published ? scan_catalogue_.published
                                                      : host_->plugin_declarations(*ticket_);
        if (!declarations)
            return {};
        auto live = memberships_();
        if (cache_owner_)
            live.try_emplace("cache_reminder",
                             PluginMembership{true, true, false, false, 0, {}, {}, false});
        auto append = [this, roster = &*declarations,
                       memberships = &live](std::string provider, memory::ModuleReceipt mount) {
            if (!exact_review_mount(provider, mount))
                return;
            auto lineage = std::ranges::find(review_lineages_, provider,
                                             &ReviewProviderRegistration::provider);
            if (lineage == review_lineages_.end())
                return;
            auto decl = read_range::first(roster->rows.begin(), roster->rows.end(),
                                          [lineage](auto const* row) {
                                              return row->manifest.id == lineage->plugin &&
                                                     row->manifest.version == lineage->version;
                                          });
            if (decl != roster->rows.end())
                memberships->try_emplace(
                    lineage->plugin,
                    PluginMembership{
                        decl->enabled, true, false, false, mount.ticket, {}, {}, false});
        };
        if (review_bound())
            append(review_selection_->provider, *review_mount_);
        for (auto mount = detached_review_mounts_.cbegin(); mount != detached_review_mounts_.cend();
             ++mount)
            append(mount->provider, mount->membership);
        return plugin_observation::Snapshot{*transfer::move(declarations), transfer::move(live),
                                            scan_catalogue_.status, scan_catalogue_.errors};
    }
    Enqueue dreaming_control(std::string owner, ir::Json args, PluginControlDone done,
                             PluginControlDone preview) {
        if (!review_port_ || !review_bound() || review_selection_->provider != "sqlite_vec_l3")
            return Enqueue::closed;
        if (swap_busy())
            return Enqueue::full;
        return review_port_(transfer::move(owner), transfer::move(args), transfer::move(done),
                            transfer::move(preview));
    }
    std::optional<memory_history::Binding> history_binding() {
        if (!review_bound() || swap_busy())
            return {};
        auto const* selected = &*review_selection_;
        if (selected->provider != "sqlite_vec_l3")
            return {};
        return memory_history::Binding{selected->root, selected->provider, selected->generation,
                                       review_provider_->archive_tokenizer()};
    }
    std::optional<memory_observation::Snapshot> inspect_memory() {
        auto observed = effects_.status();
        auto* status = std::get_if<DialogueStatus>(&observed);
        if (!status || swap_busy() || review_retirement_failed_)
            return {};
        memory_observation::Snapshot view;
        if (status->l1_count)
            view.turns.emplace(*status->l1_count);
        if (review_selection_) {
            if (!review_bound())
                return {};
            auto const* selected = &*review_selection_;
            view.active.assign(selected->provider);
            view.generation.assign(selected->generation);
            view.embedding.embedding_ollama_model_name.assign(selected->embedding.model);
            view.embedding.embedding_model_revision.assign(selected->embedding.revision);
            view.embedding.embedding_text_processing_version.assign(selected->embedding.processing);
            view.embedding.embedding_ollama_local_base_url.assign(selected->embedding.local_url);
            view.embedding.embedding_ollama_remote_base_urls.assign(
                selected->embedding.remote_urls.begin(), selected->embedding.remote_urls.end());
            view.read_only = !review_provider_->make_mutation();
            view.mounted.push_back(view.active);
        }
        for (auto mount = detached_review_mounts_.cbegin(); mount != detached_review_mounts_.cend();
             ++mount) {
            if (!exact_review_mount(mount->provider, mount->membership))
                return {};
            view.mounted.push_back(mount->provider);
        }
        std::ranges::sort(view.mounted);
        return view;
    }
    std::variant<ModelObservation, DialogueFault> inspect_model() {
        return effects_.inspect_model();
    }
    failure_observation::Window failures() {
        return failure_reports_.recent();
    }
    void failed_turn(TurnFailureEvidence evidence) {
        if (!failure_reports_.record(transfer::move(evidence))) {
            report({{"event", "failure_report_identity_unavailable"}});
            return;
        }
        auto window = failure_reports_.recent();
        auto const* report = &window.reports.back();
        ir::Json event{{"failure_id", report->at("report_id")}};
        for (auto key : {"subsystem", "component", "failure_kind", "severity", "related_ids"})
            wire_json::put(&event, key, report->at(key));
        effects_.fire_core_event("failure.started", event);
        wire_json::put(&event, "status", report->at("verification_status"));
        effects_.fire_core_event("failure.finished", transfer::move(event));
    }
    ObservationClaim peek_package() {
        if (!package_jobs_)
            return {};
        auto stamp = package_jobs_->next_notice();
        if (!stamp)
            return {};
        return [port = callback_,
                key = *transfer::move(stamp)]() -> std::optional<ObservationOpening> {
            return port->call<&CommonTextService::claim_package>(key);
        };
    }
    std::optional<ObservationOpening> claim_package(package_completion::Stamp key) {
        if (!package_jobs_)
            return {};
        auto record = package_jobs_->claim_notice(key);
        if (!record || record->message.parts.size() != 1)
            return {};
        auto* text = std::get_if<ir::Text>(&record->message.parts.front());
        if (!text)
            return {};
        return ObservationOpening{"package:" + key.job + ":completed",
                                  std::exchange(text->text, {}),
                                  std::exchange(record->origin.route, {})};
    }
    std::optional<core_observation::Snapshot> observe() {
        if (!resident_view_)
            return {};
        auto observed = effects_.status();
        if (!std::holds_alternative<DialogueStatus>(observed))
            return {};
        core_observation::Snapshot value{
            resident_view_(), {}, std::get<DialogueStatus>(transfer::move(observed))};
        if (detached_modules_)
            value.detached.emplace(detached_modules_());
        return value;
    }
    int change_events(lease::access::shared_access<LocalResidentTextChannel const> channel,
                      port::Owner<TaskEventSource> source) noexcept {
        if (review_slot_.busy())
            return UV_EBUSY;
        bool attached = bool(source);
        int rc = channel->change_events(transfer::move(source));
        if (!rc)
            plugins_.task_published(attached);
        return rc;
    }
    failure_observation::Owner failure_reports_;
    DialogueTextEffects effects_;
    ServicePort service_port_{lease::access::make_rw(*this)};
    ServicePort::Route callback_ = service_port_.port();
    DiagnosticSink output_;
    std::uint64_t observation_id_{};
    std::string root_;
    std::optional<std::string> deployment_;
    channel::LocalMountMode mount_mode_;
    ExternalChannelFactory external_factory_;
    std::optional<LanguageComposition> language_;
    std::optional<InstalledComposition> installed_;
    port::Owner<LanguagePortFactory> tool_language_ports_;
    port::Owner<ToolFacetRetirement> tool_retirement_;
    bool enable_tools_ = false;
    std::vector<ReviewProviderRegistration> review_lineages_;
    port::Owner<ReviewProviderFactory> review_provider_;
    std::optional<ReviewProviderSelection> review_selection_;
    std::optional<memory::ResidentL3Directory> review_directory_;
    std::optional<memory::ModuleReceipt> review_mount_;
    std::uint64_t next_review_payload_ = 1;
    struct DetachedReviewMount {
        std::string provider;
        memory::ModuleReceipt membership;
        port::Owner<ReviewProviderFactory> factory;
    };
    std::vector<DetachedReviewMount> detached_review_mounts_;
    std::optional<DetachedReviewMount> pending_review_mount_;
    bool review_retirement_failed_ = false;
    std::unique_ptr<HumanDialogueHost> host_;
    // Construct and retire on the actual resident owner lane, outside the transport.
    std::optional<channel::HubDirectory> channel_directory_;
    std::optional<std::uint64_t> ticket_;
    std::optional<HumanResidentContinuation> continuation_;
    std::optional<m::budget::PaidHotCompact> active_hot_;
    struct ConfigurationWatch {
        uv_poll_t handle{};
        ServicePort::Route service;
        int fd;
        ConfigurationWatch(decltype(service) callback, int descriptor)
            : service(transfer::move(callback)), fd(descriptor) {}
    };
    uv_loop_t* configuration_loop_ = nullptr;
    std::optional<loop_work::WorkQueue> loop_work_;
    std::optional<swap_work::Lane> swap_lane_;
    // Fixed slots live through close_loop(), just like the signal handles.
    std::array<std::optional<ConfigurationWatch>, 2> configuration_watches_;
    std::optional<ConfigurationReadWait> configuration_wait_;
    LocalConfigurationDone configuration_done_;
    std::optional<memory::l3_inventory::SwapStatusQuery> status_recheck_;
    bool attached_ = false;
    port::Owner<DialogueTextSink> retired_sink_;
    std::optional<lease::access::shared_access<LocalResidentTextChannel const>> shutdown_port_;
    review_work::Slot review_slot_;
    review_work::Port review_receipt_ = review_slot_.port();
    PluginHub plugins_;
    std::unique_ptr<swap_work::Background> swap_background_;
    std::unique_ptr<swap_work::GenerationBackground> generation_background_;
    std::function<View()> resident_view_;
    NativeToolExecutionHost::ReviewPort review_port_;
    NativeToolExecutionHost::DeadlinePort deadline_port_;
    NativeToolExecutionHost::DetachedModules detached_modules_;
    NativeToolExecutionHost::MembershipView memberships_;
    NativeToolExecutionHost::DiscoverPlugins discover_plugins_;
    NativeToolExecutionHost::AttachPlugin attach_plugin_;
    plugin_inventory_work::InventorySlot inventory_slot_;
    plugin_inventory_work::Port<InstalledRegistryObservation> inventory_port_ =
        inventory_slot_.port();
    std::optional<package_runtime::Service> package_jobs_;
    std::optional<package_activation::Binding> package_binding_;
    std::optional<package_publication::Flow> package_flow_;
    std::optional<package_removal::Flow> removal_flow_;
    bool package_shutdown_pending_{};
    plugin_rescan::Catalogue scan_catalogue_;
    std::optional<plugin_rescan::Attempt> scan_attempt_;
    void scan(ToolCallRequest req, NativeToolDone done) {
        auto request = plugin_rescan::validate(transfer::move(req), transfer::move(done));
        if (!request)
            return;
        if ((package_binding_ && package_binding_->reserved()) || scan_attempt_ ||
            configuration_done_ || !configuration_loop_ || !ticket_ || !host_) {
            request->done(
                Fault{FaultKind::unavailable, Extent::not_applied, "plugin scan unavailable"});
            return;
        }
        scan_attempt_.emplace(*transfer::move(request));
        auto code = plugin_inventory_work::submit(
            loop_work_->port(), inventory_port_, root_,
            [port = callback_](InstalledRegistryObservation value) {
                port->call<&CommonTextService::scanned>(transfer::move(value));
            });
        if (code != Enqueue::queued)
            scanned(InstalledLanguageFailure{InstalledLanguageStage::work, 0, UV_EBUSY});
    }
    void finish_scan(bool committed) {
        auto completed = *std::exchange(scan_attempt_, {});
        completed.finish(committed);
    }
    void scanned(InstalledRegistryObservation value) {
        auto prior = inspect_plugins();
        if (!prior || !host_->physical_admission_current()) {
            auto done = std::exchange(scan_attempt_->request.done, {});
            scan_attempt_.reset();
            done(Fault{FaultKind::stale, Extent::not_applied, "plugin host no longer available"});
            return;
        }
        auto step = plugin_rescan::publish(
            lease::access::make_rw(scan_catalogue_), lease::access::make_rw(*scan_attempt_),
            *transfer::move(prior), transfer::move(value), discover_plugins_);
        if (!step)
            return finish_scan(false);
        advance_scan(*transfer::move(step));
    }
    void advance_scan(plugin_rescan::batch::Step step) {
        if (plugin_rescan::advance(
                lease::access::make_rw(*scan_attempt_), transfer::move(step), attach_plugin_,
                [port = callback_](plugin_rescan::batch::Step target, ToolPluginReceipt receipt) {
                    port->call<&CommonTextService::scan_attached>(transfer::move(target),
                                                                  transfer::move(receipt));
                }))
            finish_scan(true);
    }
    cache_notice::Owner::TimerPort schedule_service_;
    cache_notice::Owner::CancelPort cancel_service_;
    std::function<channel::TaskDestinations()> service_routes_;
    std::uint64_t service_timer_ = 0;
    bool service_requested_ = false;
    // The resident owns the deadline and terminal receipt. A job borrows
    // only the current published generation, never the lifetime of the timer.
    bool arm_service(std::uint64_t delay) {
        if (!deadline_port_)
            return true;
        if (service_timer_)
            (void)cancel_service_(std::exchange(service_timer_, 0));
        if (!delay)
            return true;
        auto offer = schedule_service_(
            delay, ::pal::native_v1::ReceiptSink<::pal::native_v1::TimerReceipt>{
                       [this](TimerReceipt receipt) noexcept {
                           if (receipt.identity != service_timer_)
                               return ReceiptDelivery::delivered;
                           service_timer_ = 0;
                           if (receipt.disposition == TimerDisposition::due)
                               run_service();
                           else if (receipt.disposition == TimerDisposition::unavailable)
                               return ReceiptDelivery::refused;
                           return ReceiptDelivery::delivered;
                       }});
        if (offer.outcome != Enqueue::queued || !offer.identity) {
            report(
                {{"event", "service_deadline_refused"}, {"code", static_cast<int>(offer.outcome)}});
            return false;
        }
        service_timer_ = offer.identity;
        return true;
    }
    void run_service() {
        if (!deadline_port_ || !resident_view_)
            return;
        auto view = resident_view_();
        if (view.quiescing)
            return;
        if (!view.serving || swap_busy() || view.barriers.contains("memory_maintenance")) {
            arm_service(250);
            return;
        }
        auto code = deadline_port_(service_routes_(), [this](int delay) {
            if (!deadline_port_ || service_timer_ || resident_view_().quiescing)
                return;
            if (delay < 0)
                report({{"event", "plugin_deadline_failed"}});
            arm_service(delay < 0 ? 2000u : static_cast<unsigned>(delay));
        });
        if (code == Enqueue::full)
            arm_service(100);
        else if (code != Enqueue::queued)
            report({{"event", "plugin_deadline_unavailable"}, {"code", static_cast<int>(code)}});
    }
    bool side_active_ = false;
    std::unique_ptr<cache_notice::Owner> cache_owner_;
    bool cache_stop_wait_ = false;

    std::optional<LocalResidentChannelReport> effect_close_deferred_;

    std::function<void()> stop_;
    debug_dump::Writer dump_;
    void dump_scene(uv_loop_t* loop) {
        if (dump_.busy())
            return debug_dump::report({"busy", UV_EBUSY});
        auto status = effects_.status();
        if (auto* error = std::get_if<DialogueFault>(&status))
            return debug_dump::report({"status", static_cast<int>(error->code)});
        auto value = std::get<DialogueStatus>(transfer::move(status));
        auto checkpoint = std::exchange(value.history, {});
        auto scene = status_json(transfer::move(value));
        if (checkpoint) {
            wire_json::put(&scene, "checkpoint",
                           {{"code", static_cast<int>(checkpoint->code)},
                            {"archive_debt", checkpoint->archive_debt},
                            {"sequence", checkpoint->sequence ? ir::Json(*checkpoint->sequence)
                                                              : ir::Json(nullptr)}});
        }
        wire_json::put(&scene, "captured_at", std::time(nullptr));
        wire_json::put(&scene, "pid", ::getpid());
        if (resident_view_) {
            auto v = resident_view_();
            wire_json::put(&scene, "resident",
                           {{"serving", v.serving},
                            {"quiescing", v.quiescing},
                            {"phase", std::holds_alternative<Idle>(v.phase)      ? "idle"
                                      : std::holds_alternative<Running>(v.phase) ? "running"
                                                                                 : "finalizing"},
                            {"pending_users", v.pending_users},
                            {"pending_owner_events", v.pending_owner_events},
                            {"owner_work_active", v.owner_work_active},
                            {"source_scan_pending", v.source_scan_pending},
                            {"compaction_active", v.compaction_active},
                            {"barriers", v.barriers}});
        }
        auto handles = ir::Json::object();
        interop::visit_handles(loop, [counts = &handles](uv_handle_t* h) noexcept {
            auto* kind = uv_handle_type_name(h->type);
            auto name = kind ? kind : "unknown";
            wire_json::put(counts, name, counts->value(name, std::size_t{}) + 1);
        });
        wire_json::put(&scene, "handles", transfer::move(handles));
        ir::Json summary{{"event", "resident_debug_scene"},
                         {"activity", scene.at("activity")},
                         {"active_turns", scene.at("active_turns")},
                         {"handles", scene.at("handles")}};
        if (scene.contains("checkpoint"))
            wire_json::put(&summary, "checkpoint", scene.at("checkpoint"));
        stdio::line(stderr, {"pal-diag ", summary.dump().c_str()});
        auto history = effects_.diagnostic_history();
        if (!history.outcome)
            return debug_dump::report({"history", static_cast<int>(history.outcome.code)});
        dump_.submit(loop, {root_, transfer::move(scene), transfer::move(history).pin});
    }
    std::array<uv_signal_t, 3> signals_{};
    std::array<bool, 3> signal_initialized_{};
    DialogueClose dialogue_{true, {}};

    struct DisplayBatch {
        std::vector<DisplayEvent> events;
        LoopCommands<DisplayBatch> commands{lease::access::make_rw(*this)};
        void append(DisplayKind kind, Json body) {
            events.push_back({kind, transfer::move(body)});
        }
        auto sink(bool cache_mounted) const {
            return [batch = commands.port(), cache_mounted](DisplayKind kind, Json body) {
                if (cache_mounted && body.value("event", std::string{}) == "cache_policy")
                    cache_presentation(&body, true);
                batch->call<&DisplayBatch::append>(kind, transfer::move(body));
                return true;
            };
        }
        auto terminal_sink() const {
            return [sink = commands.port()](DisplayKind kind, Json event) {
                // An unanswered common route may be terminated by the actual
                // domain settlement, not by re-materializing a successful answer
                // that the common Reply effect never admitted.
                if (kind == DisplayKind::reply) {
                    sink->call<&DisplayBatch::append>(
                        DisplayKind::failure,
                        Json{{"event", "native_reply_effect_missing"},
                             {"checkpoint", std::exchange(event["checkpoint"], {})}});
                    return false;
                }
                sink->call<&DisplayBatch::append>(kind, transfer::move(event));
                return true;
            };
        }
        std::vector<DisplayEvent> take() {
            return std::exchange(events, {});
        }
    };
    static channel::HumanFrames terminal_frames(DialogueTurn value, std::string prefix) {
        DisplayBatch batch;
        auto shown = present(batch.terminal_sink(), HumanReply{transfer::move(value)});
        return human_frames(batch.take(), shown, transfer::move(prefix));
    }
    struct Presentation {
        HumanResidentReply reply;
        std::optional<CompactProposalDraft> proposal;
        explicit Presentation(HumanResidentReply value)
            : reply(transfer::move(value)), proposal(detach(&reply.reply)) {}
        static std::optional<CompactProposalDraft> detach(HumanReply* payload) {
            if (auto* compact = std::get_if<DialogueCompactReport>(payload))
                return std::exchange(compact->proposal, {});
            if (auto* handoff = std::get_if<DialogueHandoffReport>(payload);
                handoff && handoff->compact)
                return std::exchange(handoff->compact->proposal, {});
            return {};
        }
    };
    static void cache_presentation(Json* value, bool mounted) {
        if (!mounted || !value->is_object() || !value->contains("state") ||
            !(*value)["state"].is_object() || !value->contains("timer_owner"))
            return;
        auto mode = (*value)["state"].value("mode", std::string{});
        if (mode == "reminder") {
            wire_json::put(value, "activation", "live");
            wire_json::put(value, "timer_owner", "estimated_reminder");
        } else if (mode == "keep-alive") {
            wire_json::put(value, "activation", "live");
            wire_json::put(value, "timer_owner", "paid_heartbeat_and_compact");
        }
    }
    static channel::HumanFrames control_frames(HumanResidentReply value, bool interactive,
                                               bool reset_interactive, bool cache_mounted) {
        auto menu = std::exchange(value.menu, {});
        std::optional<HumanModelChoice> card;
        std::string back_token;
        bool compact = false;
        std::optional<HumanResetOffered> reset;
        if (reset_interactive)
            if (auto* offer = std::get_if<HumanResetOffered>(&value.reply))
                reset.emplace(*offer);
        if (interactive)
            if (auto* advice = std::get_if<HumanAdvice>(&value.reply); advice && advice->card) {
                card.emplace(*std::exchange(advice->card, {}));
                back_token.assign(std::exchange(advice->back_token, {}));
                compact = advice->compact;
            }
        DisplayBatch batch;
        DisplayResult shown;
        {
            auto output = batch.sink(cache_mounted);
            shown = present(output, std::exchange(value.reply, {}));
            if (value.followup &&
                present(output, *std::exchange(value.followup, {})) == DisplayResult::failed)
                shown = DisplayResult::failed;
            if (value.transport) {
                auto fault = *std::exchange(value.transport, {});
                output(DisplayKind::failure, {{"event", "catalogue_receipt_fault"},
                                              {"kind", static_cast<int>(fault.kind)},
                                              {"extent", static_cast<int>(fault.extent)},
                                              {"diagnostic", transfer::move(fault).diagnostic}});
                shown = DisplayResult::failed;
            }
        }
        auto frames = human_frames(batch.take(), shown, {});
        if (card && frames.size() == 2 &&
            std::holds_alternative<channel::Completed>(frames.back())) {
            if (auto* text = std::get_if<channel::ControlText>(&frames.front())) {
                auto label = compact ? "Compact and switch" : "Confirm switch";
                Json projection{
                    {"interaction_id", card->identity},
                    {"interaction_kind", "model_switch_confirmation"},
                    {"text", std::exchange(text->human, {})},
                    {"revision", card->identity},
                    {"expires_at", nullptr},
                    {"buttons",
                     Json::array({Json::array(
                         {Json{{"label", label}, {"token", std::exchange(card->token, {})}}})})},
                    {"items", Json::array()},
                    {"inputs", Json::array()}};
                if (!back_token.empty())
                    projection["buttons"].push_back(Json::array({Json{
                        {"label", "Back to models"}, {"token", transfer::move(back_token)}}}));
                frames.front().emplace<channel::InteractiveCard>(channel::InteractionMode::open,
                                                                 projection.dump());
            }
        }
        if (reset && frames.size() == 2 &&
            std::holds_alternative<channel::Completed>(frames.back())) {
            if (auto* text = std::get_if<channel::TextDelta>(&frames.front())) {
                Json projection{
                    {"interaction_id", reset->request_id},
                    {"interaction_kind", "reset_confirmation"},
                    {"text", std::exchange(text->text, {})},
                    {"revision", "reset_card_" + reset->confirm_token},
                    {"expires_at", nullptr},
                    {"buttons",
                     Json::array(
                         {Json::array({Json{{"label", reset->clear_personal ? "Confirm Reset All"
                                                                            : "Confirm Reset"},
                                            {"token", std::exchange(reset->confirm_token, {})}}}),
                          Json::array({Json{{"label", "Cancel"},
                                            {"token", std::exchange(reset->cancel_token, {})}}})})},
                    {"items", Json::array()},
                    {"inputs", Json::array()}};
                frames.front().emplace<channel::InteractiveCard>(channel::InteractionMode::open,
                                                                 projection.dump());
            }
        }
        if (menu && frames.size() == 2 &&
            std::holds_alternative<channel::Completed>(frames.back())) {
            if (auto* text = std::get_if<channel::ControlText>(&frames.front())) {
                auto buttons = Json::array();
                for (auto row = menu->buttons.begin(); row != menu->buttons.end(); ++row)
                    buttons.push_back(
                        Json::array({Json{{"label", std::exchange(row->label, {})},
                                          {"token", std::exchange(row->token, {})}}}));
                Json projection{{"interaction_id", menu->identity},
                                {"interaction_kind", menu->kind == HumanMenuKind::model
                                                         ? "model_menu"
                                                         : "control_panel"},
                                {"text", std::exchange(text->human, {})},
                                {"revision", menu->identity},
                                {"expires_at", nullptr},
                                {"buttons", transfer::move(buttons)},
                                {"items", Json::array()},
                                {"inputs", Json::array()}};
                frames.front().emplace<channel::InteractiveCard>(channel::InteractionMode::open,
                                                                 projection.dump());
            }
        }
        return frames;
    }
    channel::HumanFrames status(LocalStatusFacts facts) {
        auto observed = effects_.status();
        if (auto* failure = std::get_if<DialogueFault>(&observed))
            return {channel::PresentationFailure{channel::FailureKind::terminal,
                                                 fault_json(failure).dump()}};
        auto value = std::get<DialogueStatus>(transfer::move(observed));
        // The dialogue observes native model/usage/record state. The common
        // Resident may already own an admitted turn whose domain Open has
        // not yet completed, or a file/profile control awaiting its lane.
        if (facts.memory_maintenance)
            value.activity.assign("memory_maintenance (sleeping)");
        else if (value.activity == "idle") {
            if (facts.finalizing)
                value.activity.assign("finalizing (finishing a turn)");
            else if (facts.running)
                value.activity.assign("in_turn (processing a turn)");
            else if (facts.control)
                value.activity.assign("control");
        }
        if (facts.running || facts.finalizing)
            value.active_turns = std::max<std::uint64_t>(value.active_turns, 1);
        value.queued_messages.emplace(facts.queued);
        return {control_text(status_json(transfer::move(value))),
                channel::Completed{channel::CompletionKind::control, channel::FinishReason::stop}};
    }
    Enqueue side_question(DialogueTextDelivery input, LocalSideDone done) noexcept {
        if (!done || side_active_ ||
            (resident_view_ && resident_view_().barriers.contains("memory_maintenance")))
            return Enqueue::invalid;
        side_active_ = true;
        auto accepted = effects_.begin_side(
            transfer::move(input),
            [this, done = transfer::move(done)](DialogueSideReceipt receipt) {
                side_active_ = false;
                DisplayBatch batch;
                DisplayResult shown;
                if (auto* fault = std::get_if<Fault>(&receipt)) {
                    batch.events.push_back(
                        {DisplayKind::failure,
                         {{"event", "side_receipt_fault"},
                          {"kind", static_cast<int>(fault->kind)},
                          {"extent", static_cast<int>(fault->extent)},
                          {"diagnostic", std::exchange(fault->diagnostic, {})}}});
                    shown = DisplayResult::failed;
                } else {
                    shown = present(
                        batch.sink(false),
                        std::holds_alternative<DialogueSideNoModel>(receipt)
                            ? HumanReply{HumanRefused{HumanRefusal::no_active_model}}
                            : human_text_result(std::get<DialogueStep>(transfer::move(receipt))));
                }
                // All domain and DSO-backed values are consumed above. The local
                // channel applies its own accepted prefix to these detached events.
                done(ff_static::bind_once(
                    [shown](auto events, std::string prefix) {
                        return human_frames(transfer::move(events), shown, transfer::move(prefix));
                    },
                    batch.take()));
            });
        if (accepted != Enqueue::queued)
            side_active_ = false;
        return accepted;
    }
    void finish_deferred_close() noexcept {
        if (effect_close_deferred_) {
            auto receipt = std::exchange(effect_close_deferred_, {});
            join_host(*transfer::move(receipt));
        }
    }
    void finish_configuration(ConfigurationReply reply,
                              swap_work::GenerationBackground::Notice notice) {
        configuration_wait_.reset();
        auto recheck = std::exchange(status_recheck_, {});
        if (auto* inspection = std::get_if<MemoryInspectionReceipt>(&reply))
            if (auto* outcome = std::get_if<memory::l3_inventory::Outcome>(&inspection->outcome))
                if (auto* status = std::get_if<memory::l3_inventory::SwapStatusSnapshot>(outcome)) {
                    status->running = swap_running(status->identity);
                    // The storage snapshot may predate terminal delivery by the
                    // background slot. Join one fresh read after that retirement
                    // before reporting an idle job. This never repeats a mutation.
                    if (recheck && recheck->job_id == status->identity && !status->running)
                        return advance_configuration(
                            host_->begin_text_configuration(*ticket_, inspection->query, {}, false,
                                                            {}, {}, transfer::move(recheck)));
                }
        if (auto* inspection = std::get_if<MemoryInspectionReceipt>(&reply))
            if (auto* outcome = std::get_if<memory::l3_inventory::Outcome>(&inspection->outcome))
                if (auto* roster = std::get_if<memory::l3_inventory::ProviderSnapshot>(outcome)) {
                    if (language_)
                        for (auto entry = language_->reviews.cbegin();
                             entry != language_->reviews.cend(); ++entry)
                            roster->declarations.push_back(entry->provider);
                    roster->mounted = review_bound() &&
                                      review_selection_->provider == roster->provider &&
                                      review_selection_->generation == roster->generation;
                    for (auto mount = detached_review_mounts_.cbegin();
                         mount != detached_review_mounts_.cend(); ++mount)
                        if (mount->provider != roster->provider &&
                            exact_review_mount(mount->provider, mount->membership))
                            roster->mounted_declarations.push_back(mount->provider);
                }
        if (auto* inventory = std::get_if<PluginInventoryReceipt>(&reply)) {
            // The declaration snapshot is cold. Only actual exact resident
            // membership joins may add live Memory provider bindings; a
            // configured or newly installed record alone is not a mount.
            auto append = [this, inventory](std::string provider, memory::ModuleReceipt membership,
                                            bool selected) {
                if (!exact_review_mount(provider, membership))
                    return;
                auto lineage = std::ranges::find(review_lineages_, provider,
                                                 &ReviewProviderRegistration::provider);
                if (lineage == review_lineages_.end())
                    return;
                inventory->bindings.push_back({lineage->plugin, lineage->version, lineage->module,
                                               PluginFacet::memory_review, transfer::move(provider),
                                               membership.ticket, selected});
            };
            if (review_bound())
                append(review_selection_->provider, *review_mount_, true);
            for (auto mount = detached_review_mounts_.cbegin();
                 mount != detached_review_mounts_.cend(); ++mount)
                if (!review_selection_ || mount->provider != review_selection_->provider)
                    append(mount->provider, mount->membership, false);
        }
        if (cache_owner_)
            if (auto* observed = std::get_if<m::HostCacheConfigurationObservation>(&reply);
                observed && observed->configuration.storage &&
                observed->configuration.storage.extent == m::settings::Extent::committed &&
                observed->configuration.previous && observed->configuration.current)
                cache_owner_->changed(*observed->configuration.previous,
                                      *observed->configuration.current);
        auto done = std::exchange(configuration_done_, {});
        auto response = configuration_response(transfer::move(reply));
        if (response.value("ok", false) && response.contains("result"))
            cache_presentation(&response["result"], bool(cache_owner_));
        if (notice && response.value("ok", false) && response.contains("result") &&
            response["result"].value("status", std::string{}) == "ok")
            wire_json::put(
                &response["result"], "message",
                "切换记忆后端将触发 Pal 睡眠。睡眠期间暂不接收新对话，完成切换后会恢复。");
        else if (notice) {
            auto refused = std::exchange(notice, {});
            refused(false);
        }
        if (done)
            done(transfer::move(response), transfer::move(notice));
        else if (notice)
            notice(false);
        finish_deferred_close();
    }
    void finish_configuration(ConfigurationReply reply) {
        return finish_configuration(transfer::move(reply), {});
    }

    void configuration_wake(ConfigurationReadWake wake) {
        if (!configuration_wait_ || *configuration_wait_ != wake.wait || !host_ || !ticket_)
            return;
        configuration_wait_.reset();
        advance_configuration(host_->resume_text_configuration(*ticket_, wake));
    }
    void watch_configuration(ConfigurationReadWait wait) {
        configuration_wait_.emplace(wait);
        auto slot = read_range::first(
            configuration_watches_.begin(), configuration_watches_.end(),
            [fd = wait.fd](auto const* watch) { return *watch && (*watch)->fd == fd; });
        if (slot == configuration_watches_.end()) {
            slot = read_range::first(configuration_watches_.begin(), configuration_watches_.end(),
                                     [](auto const* watch) { return !*watch; });
            if (slot == configuration_watches_.end())
                return configuration_wake({wait, UV_ENOSPC});
            slot->emplace(callback_, wait.fd);
            auto* watch = &slot->value();
            if (auto status = uv_poll_init(configuration_loop_, &watch->handle, wait.fd)) {
                slot->reset();
                return configuration_wake({wait, status});
            }
            uv_handle_set_data(interop::uv_handle(&watch->handle), watch);
        }
        auto status = uv_poll_start(
            &slot->value().handle, UV_READABLE, [](uv_poll_t* handle, int status, int) {
                auto* watch = static_cast<ConfigurationWatch*>(handle->data);
                auto stopped = uv_poll_stop(handle);
                watch->service->call<&CommonTextService::configuration_ready>(
                    watch->fd, stopped ? stopped : status);
            });
        if (status)
            configuration_wake({wait, status});
    }
    void configuration_ready(int fd, int status) {
        if (configuration_wait_ && configuration_wait_->fd == fd)
            configuration_wake({*configuration_wait_, status});
    }
    void advance_configuration(ConfigurationStep step) {
        if (std::holds_alternative<ConfigurationReply>(step))
            return finish_configuration(std::get<ConfigurationReply>(transfer::move(step)));
        if (auto* wait = std::get_if<ConfigurationReadWait>(&step))
            return watch_configuration(*wait);
        auto command = std::get<m::cache_configuration::Command>(transfer::move(step));
        auto admitted = effects_.catalogue(
            CatalogueControlInput{transfer::move(command)},
            [this](CatalogueControlResult result, DialogueEpochResult) -> CatalogueControlProgress {
                auto reply = host_->finish_text_cache(*ticket_, transfer::move(result));
                // Cache settings are on-start policy; no model recipe change.
                return DialogueControlPublication{
                    KeepDialogueRecipe{},
                    {},
                    ff_static::bind_once(
                        [this](auto reply, std::optional<DialogueCode> failed) {
                            if (failed)
                                finish_configuration(ConfigurationUnavailable{});
                            else
                                finish_configuration(transfer::move(reply));
                        },
                        transfer::move(reply))};
            });
        if (admitted != Enqueue::queued)
            finish_configuration(host_->finish_text_cache(
                *ticket_, Fault{FaultKind::unavailable, Extent::not_applied,
                                "native cache admission refused"}));
    }
    bool swap_busy() const noexcept {
        return (swap_background_ && swap_background_->busy()) ||
               (generation_background_ && generation_background_->busy());
    }
    bool swap_running(std::string_view id) const noexcept {
        return (swap_background_ && swap_background_->running(id)) ||
               (generation_background_ && generation_background_->running(id));
    }
    bool exact_review_mount(std::string provider, memory::ModuleReceipt membership) const {
        if (!review_directory_ || membership.code != memory::ModuleCode::ok || !membership.ticket ||
            !membership.payload)
            return false;
        auto registered = review_directory_->lookup(transfer::move(provider));
        return registered.code == memory::ModuleCode::ok &&
               registered.ticket == membership.ticket && registered.payload == membership.payload;
    }
    memory::ModuleReceipt claim_review_mount(std::string provider) {
        if (!review_directory_ || next_review_payload_ == std::numeric_limits<std::uint64_t>::max())
            return {memory::ModuleCode::exhausted};
        return review_directory_->claim({transfer::move(provider), next_review_payload_++});
    }
    bool retire_review_mount(std::string provider, memory::ModuleReceipt membership) {
        if (!exact_review_mount(provider, membership))
            return false;
        auto retired = review_directory_->release({transfer::move(provider), membership.ticket});
        return retired.code == memory::ModuleCode::ok && retired.ticket == membership.ticket &&
               retired.payload == membership.payload;
    }
    bool review_bound() const {
        if (!review_provider_ || !review_selection_ || !review_mount_ || !review_directory_ ||
            review_retirement_failed_)
            return false;
        auto registered = review_directory_->lookup(review_selection_->provider);
        auto selected = review_directory_->selection();
        return registered.code == memory::ModuleCode::ok &&
               registered.ticket == review_mount_->ticket &&
               registered.payload == review_mount_->payload &&
               selected.code == memory::ModuleCode::ok &&
               selected.id == review_selection_->provider;
    }
    std::string review_catalogue() const {
        return root_ + "/memory/archive.sqlite3";
    }
    memory::BindingReceipt begin_review_binding(ReviewProviderSelection selected,
                                                memory::ModuleReceipt mount) {
        if (!review_directory_ || mount.code != memory::ModuleCode::ok)
            return {memory::BindingCode::invalid};
        return review_directory_->begin_binding(
            {{selected.provider, selected.generation, selected.provider, selected.generation},
             mount.ticket,
             mount.payload,
             review_catalogue()});
    }
    bool settle_review_binding(memory::BindingReceipt pin, ReviewBindingProof proof) {
        if (!review_directory_ || pin.code != memory::BindingCode::ok || !pin.operation)
            return false;
        bool success = proof.code == ReviewBindingCode::complete && proof.diagnostic.empty() &&
                       proof.ready && proof.provider == pin.provider &&
                       proof.generation == pin.generation &&
                       proof.repository_generation == pin.generation;
        auto settled = review_directory_->settle_binding(
            {pin, success, std::exchange(proof.provider, {}), std::exchange(proof.generation, {}),
             std::exchange(proof.repository_generation, {}), review_catalogue(), proof.ready});
        return success && settled.code == memory::BindingCode::ok &&
               settled.operation == pin.operation && settled.mount == pin.mount &&
               settled.payload == pin.payload && settled.provider == pin.provider &&
               settled.generation == pin.generation;
    }
    port::Owner<memory::swap_facet::Operation> generation_facet(std::string provider) {
        if (!review_bound())
            return {};
        memory::swap_facet::Source source{root_, review_selection_->provider,
                                          review_selection_->generation};
        if (provider == source.provider)
            return review_provider_->make_swap_generation(transfer::move(source));
        auto target =
            std::ranges::find(detached_review_mounts_, provider, &DetachedReviewMount::provider);
        if (target == detached_review_mounts_.end() ||
            !exact_review_mount(provider, target->membership))
            return {};
        return target->factory->make_swap_generation(transfer::move(source));
    }
    bool mount_generation(swap_work::GenerationBackground::Published value) {
        auto row = memory::swap::detail::decode_job(value->job);
        if (!row || !value->publication ||
            value->publication->settlement.extent != memory::swap::Extent::committed ||
            !review_bound() || !language_ || !language_->ports ||
            row->source_provider != review_selection_->provider ||
            row->source != review_selection_->generation ||
            value->stage != memory::swap_generation::Stage::published || !value->physical ||
            !value->physical->confirms(row->target_provider, row->candidate))
            return false;
        auto selected = *review_selection_;
        selected.generation.assign(row->candidate);
        selected.provider.assign(row->target_provider);
        auto registration = language_->review(selected.provider);
        if (!registration)
            return false;
        auto replacement = language_->ports->create_review(registration->module, selected,
                                                           registration->index_refresh);
        if (!replacement)
            return false;
        const auto change_provider = row->target_provider != row->source_provider;
        auto detached = change_provider
                            ? std::ranges::find(detached_review_mounts_, row->target_provider,
                                                &DetachedReviewMount::provider)
                            : detached_review_mounts_.end();
        if (change_provider && (detached == detached_review_mounts_.end() ||
                                !exact_review_mount(detached->provider, detached->membership)))
            return false;
        const auto target_mount = change_provider ? detached->membership : *review_mount_;
        std::optional<DetachedReviewMount> retired_source;
        if (change_provider) {
            auto source_registration = language_->review(row->source_provider);
            if (!source_registration)
                return false;
            // The source's exact membership remains attached, but loses its
            // retired generation authority. Prepare every factory before
            // committing the selection; the vector already has one target slot.
            auto old = *review_selection_;
            old.generation.clear();
            auto unbound =
                language_->ports->create_review(source_registration->module, transfer::move(old),
                                                source_registration->index_refresh);
            if (!unbound)
                return false;
            retired_source.emplace(
                DetachedReviewMount{row->source_provider, *review_mount_, transfer::move(unbound)});
        }
        // Final work already joined the exact physical target bind effect.
        auto pin = begin_review_binding(selected, target_mount);
        if (!settle_review_binding(transfer::move(pin), {ReviewBindingCode::complete,
                                                         value->physical->provider,
                                                         value->physical->generation,
                                                         value->physical->generation,
                                                         true,
                                                         {}}))
            return false;
        if (retired_source) {
            detached_review_mounts_.erase(detached);
            detached_review_mounts_.push_back(*transfer::move(retired_source));
        }
        lease::access::make_rw(review_provider_).assign(transfer::move(replacement));
        review_selection_.emplace(transfer::move(selected));
        review_mount_.emplace(target_mount);
        return true;
    }
    void generation_final(std::string id, std::optional<memory::swap_generation::Result> value,
                          bool mounted, bool released, bool skip) {
        namespace g = memory::swap_generation;
        if (!value)
            return;
        const bool success = value->stage == g::Stage::published && mounted && released;
        auto extent = value->publication ? value->publication->settlement.extent
                                         : memory::swap::Extent::not_applied;
        if (!success) {
            report({{"event", "memory_swap_generation_failed"},
                    {"job_id", id},
                    {"stage", static_cast<int>(value->stage)},
                    {"extent", static_cast<int>(extent)},
                    {"mounted", mounted},
                    {"released", released},
                    {"diagnostic", value->diagnostic}});
            // If publication/cleanup cannot be reconciled to a mounted
            // provider, fail closed before the kernel pumps another turn.
            if ((value->fence || value->publication || value->stage == g::Stage::release) &&
                (!released || extent != memory::swap::Extent::not_applied)) {
                if (stop_)
                    stop_();
            }
            return;
        }
        report({{"event", "memory_swap_generation_published"},
                {"job_id", id},
                {"mounted", mounted},
                {"released", released}});
        if (skip || (resident_view_ && (!resident_view_().serving || resident_view_().quiescing)))
            return;
        auto job = memory::swap::detail::decode_job(value->job);
        if (!job || job->id != id || job->phase != memory::swap::State::Committed) {
            report({{"event", "memory_swap_generation_index_refused"},
                    {"job_id", id},
                    {"diagnostic", "Exact publication handoff row unavailable"}});
            return;
        }
        // Internal handoff is not a second human resume. Use the exact
        // committed row/head and no presentation parse (wide owner
        // metadata is irrelevant to the physical indexing contract).
        memory::swap::RecoverySelection handoff{id, job->candidate, value->job, false};
        auto admitted = swap_background_->start(
            id, review_provider_->make_swap_index(),
            [this, id](swap_work::Receipt r) {
                if (r.work_error || (r.result.code != memory::swap_runner::Code::batch &&
                                     r.result.code != memory::swap_runner::Code::terminal))
                    report({{"event", "memory_swap_generation_index_refused"},
                            {"job_id", id},
                            {"diagnostic", r.result.diagnostic}});
            },
            transfer::move(handoff));
        if (admitted != Enqueue::queued)
            report({{"event", "memory_swap_generation_index_refused"}, {"job_id", id}});
    }
    Enqueue schedule_review(std::string run, std::string source, ControlReviewStart start,
                            ControlTextJoin done) {
        using Background = swap_work::GenerationBackground;
        if (!review_bound() || !generation_background_ || swap_busy() ||
            review_selection_->provider != "sqlite_vec_l3" ||
            source != review_selection_->generation || !start || !done)
            return Enqueue::invalid;
        auto facet = generation_facet(review_selection_->provider);
        if (!facet)
            return Enqueue::invalid;
        auto const* e = &review_selection_->embedding;
        auto profile =
            ir::Json::array({e->model, e->revision, e->processing, e->keep_alive, e->local_url,
                             e->remote_urls, e->local_timeout, e->remote_timeout, e->cooldown})
                .dump();
        auto launch = ff_static::bind_once(
            [port = callback_, run](auto start, auto profile, std::uint64_t ticket) {
                return start(transfer::move(profile), [port, run,
                                                       ticket](ControlReviewReply result) {
                    Background::ReviewReply reply = Background::Unchanged{};
                    if (auto* failure = std::get_if<ControlTextFault>(&result))
                        reply.emplace<Background::ReviewFailure>(
                            std::exchange(failure->diagnostic, {}));
                    if (auto* item = std::get_if<ControlReviewEvidence>(&result))
                        reply.emplace<Background::Candidate>(Background::Candidate{
                            std::exchange(item->generation, {}),
                            {run, std::exchange(item->report, {}), std::exchange(item->before, {}),
                             std::exchange(item->after, {}), item->cursor}});
                    port->call<&CommonTextService::review_reply>(ticket, run,
                                                                 transfer::move(reply));
                });
            },
            transfer::move(start), transfer::move(profile));
        auto finish = ff_static::bind_once(
            [port = callback_](auto run, auto done, Background::ReviewResult result) {
                port->call<&CommonTextService::review_finished>(
                    transfer::move(run), transfer::move(done), transfer::move(result));
            },
            run, transfer::move(done));
        return generation_background_->schedule_review(
            {transfer::move(run), transfer::move(source), transfer::move(facet),
             transfer::move(launch), transfer::move(finish)});
    }
    void review_finished(std::string run, ControlTextJoin done,
                         swap_work::GenerationBackground::ReviewResult result) {
        using Background = swap_work::GenerationBackground;
        std::optional<ControlTextFault> failure;
        const bool claimed = result.claimed, mounted = result.mounted, released = result.released;
        const int work_error = result.work_error;
        if (auto* fault = std::get_if<Background::ReviewFailure>(&result.outcome))
            failure.emplace(ControlTextFault{std::exchange(fault->diagnostic, {})});
        if (auto* published = std::get_if<memory::swap_generation::Result>(&result.outcome)) {
            auto job = memory::swap::detail::decode_job(published->job);
            if (!mounted || !released || !job || work_error)
                failure.emplace(
                    ControlTextFault{"Review publication not confirmed. " + published->diagnostic});
            generation_final(
                job ? job->id : std::string{},
                std::get<memory::swap_generation::Result>(transfer::move(result).outcome), mounted,
                released, false);
        }
        if (claimed && !released) {
            if (!failure)
                failure.emplace(ControlTextFault{"Review maintenance release not confirmed."});
            if (stop_)
                stop_();
        }
        if (failure)
            report({{"event", "memory_review_failed"},
                    {"run", run},
                    {"work_error", work_error},
                    {"released", released}});
        done(transfer::move(failure));
    }
    void start_generation(ConfigurationQuery query, swap_work::Command command, std::string id) {
        auto admitted = generation_background_
                            ? generation_background_->start(
                                  transfer::move(command), transfer::move(id),
                                  [this, query](swap_work::Receipt receipt,
                                                swap_work::GenerationBackground::Notice notice) {
                                      finish_configuration(
                                          host_->finish_text_memory_effect(
                                              *ticket_,
                                              MemoryInspectionReceipt{
                                                  query, swap_work::generation_admission_outcome(
                                                             transfer::move(receipt))}),
                                          transfer::move(notice));
                                  })
                            : Enqueue::closed;
        if (admitted != Enqueue::queued)
            background_reply(query, memory::l3_inventory::Fault{
                                        memory::l3_inventory::Stage::swap_job, SQLITE_BUSY});
    }

    void background_reply(ConfigurationQuery query, memory::l3_inventory::Outcome outcome) {
        finish_configuration(host_->finish_text_memory_effect(
            *ticket_, MemoryInspectionReceipt{query, transfer::move(outcome)}));
    }
    void background_control(ConfigurationQuery query, memory::l3_inventory::SwapStatusQuery swap,
                            bool cache_idle) {
        namespace l3 = memory::l3_inventory;
        const bool resume = query == ConfigurationQuery::memory_swap_resume;
        const bool create = query == ConfigurationQuery::memory_swap_start;
        const bool same_generation =
            generation_background_ && generation_background_->running(swap.job_id);
        const bool same_index = swap_background_ && swap_background_->running(swap.job_id);
        if (resume && (same_generation || same_index)) {
            // An exact active resume is an observation, not another writer.
            swap.action = l3::SwapControl::inspect;
            status_recheck_.emplace(swap);
            return advance_configuration(host_->begin_text_configuration(
                *ticket_, query, {}, cache_idle, {}, {}, transfer::move(swap)));
        }
        const bool joined_pause = !resume && !create && (same_generation || same_index);
        const bool idle = (cache_idle || joined_pause) && !review_slot_.busy() &&
                          swap_background_ && (!swap_busy() || joined_pause);
        if (auto refusal =
                host_->begin_text_memory_effect(*ticket_, query, idle, joined_pause && idle))
            return finish_configuration(*transfer::move(refusal));
        if (create) {
            auto facet = generation_facet(swap.provider);
            if (!facet)
                return background_reply(
                    query, l3::SwapWorkerFault{"Native migration target provider unavailable"});
            return start_generation(
                query,
                swap_work::AdmitNewGeneration{
                    {root_, review_selection_->generation, review_selection_->provider,
                     std::exchange(swap.provider, {}), transfer::move(facet)}},
                {});
        }
        auto done = [this, query, resume](swap_work::Receipt receipt) {
            background_reply(query, resume ? swap_work::launch_outcome(transfer::move(receipt))
                                           : swap_work::pause_outcome(transfer::move(receipt)));
        };
        if (resume) {
            auto id = std::exchange(swap.job_id, {});
            auto request = id;
            auto submitted = swap_work::submit(
                swap_lane_->port(), swap_work::Probe{root_, transfer::move(request)},
                ff_static::bind_once(
                    [this, query](auto id, auto done, swap_work::Receipt receipt) {
                        auto* status = receipt.status
                                           ? std::get_if<l3::SwapStatusSnapshot>(&*receipt.status)
                                           : nullptr;
                        if (!status)
                            return background_reply(
                                query, receipt.status ? *std::exchange(receipt.status, {})
                                                      : l3::Outcome{l3::Fault{l3::Stage::swap_job,
                                                                              SQLITE_IOERR}});
                        auto job = memory::swap::detail::decode_job(status->job);
                        if (job && memory::swap::precommit(job->phase) && !status->activated &&
                            job->source == status->generation && job->dreaming.empty() &&
                            review_bound() && job->source_provider == review_selection_->provider &&
                            job->source == review_selection_->generation) {
                            auto facet = generation_facet(job->target_provider);
                            if (!facet)
                                return background_reply(
                                    query,
                                    l3::SwapWorkerFault{
                                        "Native committed migration provider unavailable; prepublication target not mounted"});
                            return start_generation(
                                query,
                                swap_work::AdmitGeneration{{root_, id, transfer::move(facet)}}, id);
                        }
                        auto admitted = swap_background_->start(
                            transfer::move(id),
                            review_bound() ? review_provider_->make_swap_index() : nullptr,
                            transfer::move(done));
                        if (admitted != Enqueue::queued)
                            background_reply(query, l3::Fault{l3::Stage::swap_job, SQLITE_BUSY});
                    },
                    transfer::move(id), transfer::move(done)));
            if (submitted != Enqueue::queued)
                background_reply(query, l3::Fault{l3::Stage::swap_job, SQLITE_BUSY});
            return;
        }
        auto admitted =
            same_generation
                ? generation_background_->pause(std::exchange(swap.job_id, {}),
                                                transfer::move(done))
                : swap_background_->pause(std::exchange(swap.job_id, {}), transfer::move(done));
        if (admitted != Enqueue::queued)
            background_reply(query, l3::Fault{l3::Stage::swap_job, SQLITE_BUSY});
    }
    void lifecycle_reply(ProviderLifecycleReceipt receipt) {
        finish_configuration(host_->finish_text_memory_effect(*ticket_, transfer::move(receipt)));
    }
    void lifecycle_refused(std::string provider, std::string diagnostic,
                           ProviderLifecycleCode code) {
        lifecycle_reply({code, transfer::move(provider), false, transfer::move(diagnostic)});
    }
    void lifecycle_refused(std::string provider, std::string diagnostic) {
        return lifecycle_refused(transfer::move(provider), transfer::move(diagnostic),
                                 ProviderLifecycleCode::refused);
    }

    void failed_review_retirement(std::string provider) {
        review_retirement_failed_ = true;
        lifecycle_refused(transfer::move(provider), "Exact Memory provider retirement unconfirmed",
                          ProviderLifecycleCode::unconfirmed);
        if (stop_)
            stop_();
    }
    using DetachedMountAdmission = std::variant<swap_work::BindReview, ProviderLifecycleReceipt>;
    DetachedMountAdmission begin_detached_mount(std::string provider,
                                                memory::index_refresh::Binding anchor) {
        auto registration = language_ ? language_->review(provider) : std::nullopt;
        if (!registration || !review_bound() || pending_review_mount_ ||
            provider == anchor.provider)
            return ProviderLifecycleReceipt{ProviderLifecycleCode::refused,
                                            transfer::move(provider), false,
                                            "Unknown or unavailable Memory provider declaration"};
        auto selection = *review_selection_;
        selection.provider.assign(provider);
        selection.generation.clear();
        auto factory = language_->ports->create_review(registration->module, selection,
                                                       registration->index_refresh);
        if (!factory)
            return ProviderLifecycleReceipt{ProviderLifecycleCode::refused,
                                            transfer::move(provider), false,
                                            "Native Memory provider declaration open refused"};
        auto membership = claim_review_mount(provider);
        if (membership.code != memory::ModuleCode::ok)
            return ProviderLifecycleReceipt{ProviderLifecycleCode::refused,
                                            transfer::move(provider), false,
                                            "Native Memory provider claim refused"};
        pending_review_mount_.emplace(
            DetachedReviewMount{transfer::move(provider), membership, transfer::move(factory)});
        return swap_work::BindReview{transfer::move(selection),
                                     pending_review_mount_->factory->make_binding(),
                                     transfer::move(anchor)};
    }
    bool valid_detached_mount(swap_work::Receipt const* receipt) const {
        if (!pending_review_mount_)
            return false;
        return !receipt->work_error && receipt->binding &&
               receipt->binding->code == ReviewBindingCode::complete &&
               receipt->binding->provider == pending_review_mount_->provider &&
               receipt->binding->generation.empty() &&
               receipt->binding->repository_generation.empty() && !receipt->binding->ready &&
               receipt->binding->diagnostic.empty() &&
               exact_review_mount(pending_review_mount_->provider,
                                  pending_review_mount_->membership);
    }
    ProviderLifecycleReceipt settle_detached_mount(swap_work::Receipt receipt) {
        auto unconfirmed = [this](std::string provider) {
            review_retirement_failed_ = true;
            return ProviderLifecycleReceipt{ProviderLifecycleCode::unconfirmed,
                                            transfer::move(provider), false,
                                            "Exact Memory provider retirement unconfirmed"};
        };
        if (!pending_review_mount_)
            return unconfirmed({});
        auto provider = pending_review_mount_->provider;
        auto membership = pending_review_mount_->membership;
        if (!valid_detached_mount(&receipt)) {
            if (!retire_review_mount(provider, membership))
                return unconfirmed(transfer::move(provider));
            pending_review_mount_.reset();
            auto diagnostic =
                receipt.binding ? std::exchange(receipt.binding->diagnostic, {}) : std::string{};
            return {ProviderLifecycleCode::refused, transfer::move(provider), false,
                    diagnostic.empty() ? "Native Memory provider attachment refused"
                                       : transfer::move(diagnostic)};
        }
        detached_review_mounts_.push_back(*std::exchange(pending_review_mount_, {}));
        return {ProviderLifecycleCode::complete, transfer::move(provider), true};
    }
    void finish_detached_attach(swap_work::Receipt receipt) {
        auto result = settle_detached_mount(transfer::move(receipt));
        auto fatal = result.code == ProviderLifecycleCode::unconfirmed;
        lifecycle_reply(transfer::move(result));
        if (fatal && stop_)
            stop_();
    }
    struct ColdTargetRestoration {
        port::Owner<memory::swap_facet::Operation> facet;
        std::string diagnostic;
    };
    ColdTargetRestoration restore_cold_target(ColdDialogueJoiner* cold, std::string provider) {
        auto anchor = memory::index_refresh::Binding{root_, review_selection_->provider,
                                                     review_selection_->generation};
        auto admission = begin_detached_mount(transfer::move(provider), anchor);
        if (auto* refused = std::get_if<ProviderLifecycleReceipt>(&admission)) {
            return {{}, std::exchange(refused->diagnostic, {})};
        }
        auto joined = cold->memory_work(std::get<swap_work::BindReview>(transfer::move(admission)));
        auto receipt = joined ? *transfer::move(joined) : swap_work::Receipt{};
        auto valid = valid_detached_mount(&receipt);
        auto facet = valid ? pending_review_mount_->factory->make_swap_generation(
                                 {anchor.root, anchor.provider, anchor.generation})
                           : nullptr;
        if (valid) {
            if (!facet)
                receipt.binding.emplace(ReviewBindingProof{
                    ReviewBindingCode::refused,
                    {},
                    {},
                    {},
                    false,
                    "Native cold target generation/index capability unavailable"});
        }
        auto result = settle_detached_mount(transfer::move(receipt));
        if (result.code != ProviderLifecycleCode::complete) {
            return {{}, transfer::move(result).diagnostic};
        }
        return {transfer::move(facet), {}};
    }
    void provider_lifecycle(ConfigurationQuery query, ProviderLifecycleRequest request,
                            bool cache_idle) {
        const bool idle = cache_idle && !review_slot_.busy() && !side_active_ && !continuation_ &&
                          !swap_busy() && !pending_review_mount_;
        if (auto refusal = host_->begin_text_memory_effect(*ticket_, query, idle))
            return finish_configuration(*transfer::move(refusal));
        if (installed_ && request.action == ProviderLifecycleAction::attach && review_bound() &&
            language_ && language_->ports) {
            if (!host_->physical_admission_current())
                return lifecycle_refused(std::exchange(request.provider, {}),
                                         "Native installed Memory root admission changed");
            auto done = ff_static::bind_once(
                [this](auto request, swap_work::Receipt receipt) {
                    if (!resident_view_ || resident_view_().quiescing)
                        return lifecycle_refused(
                            std::exchange(request.provider, {}),
                            "Native Resident closing before installed Memory attachment");
                    if (!host_->physical_admission_current())
                        return lifecycle_refused(std::exchange(request.provider, {}),
                                                 "Native installed Memory root admission changed");
                    auto* observed = receipt.declarations
                                         ? std::get_if<std::vector<ReviewProviderRegistration>>(
                                               &*receipt.declarations)
                                         : nullptr;
                    if (receipt.work_error || !observed)
                        return lifecycle_refused(
                            std::exchange(request.provider, {}),
                            "Native installed Memory declaration observation refused");
                    if (!reconcile_review_declarations(std::exchange(*observed, {})))
                        return lifecycle_refused(
                            std::exchange(request.provider, {}),
                            "Native installed Memory declaration lineage changed or mounted provider missing");
                    provider_lifecycle_admitted(transfer::move(request));
                },
                transfer::move(request));
            auto admitted = swap_work::submit(swap_lane_->port(),
                                              swap_work::ObserveReviewRegistry{root_}, done);
            if (admitted != Enqueue::queued)
                done(swap_work::Receipt{{}, {}, UV_EBUSY});
            return;
        }
        return provider_lifecycle_admitted(transfer::move(request));
    }
    bool reconcile_review_declarations(std::vector<ReviewProviderRegistration> declared) {
        if (!language_ || !review_bound())
            return false;
        auto same_mounted = [this, entries = std::span<const ReviewProviderRegistration>(declared)](
                                std::string_view provider) {
            auto old = language_->review(provider);
            auto now = std::ranges::find(entries, provider, &ReviewProviderRegistration::provider);
            return old && now != entries.end() && now->matches(&*old);
        };
        if (!same_mounted(review_selection_->provider))
            return false;
        for (auto mount = detached_review_mounts_.cbegin(); mount != detached_review_mounts_.cend();
             ++mount)
            if (!same_mounted(mount->provider))
                return false;
        auto next = review_lineages_;
        for (auto entry = declared.cbegin(); entry != declared.cend(); ++entry) {
            auto prior =
                std::ranges::find(next, entry->provider, &ReviewProviderRegistration::provider);
            if (prior != next.end()) {
                if (!prior->matches(&*entry))
                    return false;
                continue;
            }
            // New declarations may add a new module, but cannot relabel an
            // already observed interpreter module as a new owner/version.
            if (next.size() >= installed_review_limit ||
                std::ranges::find(next, entry->module, &ReviewProviderRegistration::module) !=
                    next.end() ||
                std::ranges::find(next, entry->plugin, &ReviewProviderRegistration::plugin) !=
                    next.end())
                return false;
            next.push_back(*entry);
        }
        lease::access::make_rw(review_lineages_).assign(transfer::move(next));
        lease::access::make_rw(language_->reviews).assign(transfer::move(declared));
        return true;
    }
    void provider_lifecycle_admitted(ProviderLifecycleRequest request) {
        auto registration = language_ ? language_->review(request.provider) : std::nullopt;
        if (!registration || !review_bound() || !language_->ports)
            return lifecycle_refused(std::exchange(request.provider, {}),
                                     "Unknown or unavailable Memory provider declaration");
        bool attaching = request.action == ProviderLifecycleAction::attach;
        auto anchor = memory::index_refresh::Binding{root_, review_selection_->provider,
                                                     review_selection_->generation};
        if (request.provider == anchor.provider) {
            if (!attaching)
                return lifecycle_refused(
                    std::exchange(request.provider, {}),
                    "Complete a managed memory swap before detaching the active backend");
            // Active attach is an exact read-only re-observation, not a
            // replacement or a second provider generation.
            auto pin = begin_review_binding(*review_selection_, *review_mount_);
            if (pin.code != memory::BindingCode::ok || !pin.operation)
                return lifecycle_refused(std::exchange(request.provider, {}),
                                         "Native active Memory binding unavailable");
            auto checked = ff_static::bind_once(
                [this](auto pin, swap_work::Receipt receipt) {
                    auto provider = pin.provider;
                    auto proof = !receipt.work_error && receipt.binding
                                     ? *std::exchange(receipt.binding, {})
                                     : ReviewBindingProof{};
                    if (!settle_review_binding(transfer::move(pin), transfer::move(proof))) {
                        auto remaining = review_directory_->binding();
                        if (remaining.code != memory::BindingCode::ok || remaining.operation)
                            return failed_review_retirement(transfer::move(provider));
                        return lifecycle_refused(
                            transfer::move(provider),
                            "Native active Memory binding observation refused");
                    }
                    lifecycle_reply(
                        {ProviderLifecycleCode::complete, transfer::move(provider), true});
                },
                pin);
            auto admitted = swap_work::submit(
                swap_lane_->port(),
                swap_work::BindReview{*review_selection_, review_provider_->make_binding()},
                checked);
            if (admitted != Enqueue::queued)
                checked(swap_work::Receipt{{}, {}, UV_EBUSY});
            return;
        }
        auto found = std::ranges::find(detached_review_mounts_, request.provider,
                                       &DetachedReviewMount::provider);
        if (!attaching || found != detached_review_mounts_.end()) {
            // Retiring a factory must not detach a provider which became the
            // committed owner. Observe the exact current catalogue before
            // any membership mutation. An already attached request is idempotent.
            std::optional<memory::ModuleReceipt> expected;
            if (found != detached_review_mounts_.end())
                expected.emplace(found->membership);
            auto finish = ff_static::bind_once(
                [this, expected, anchor](auto request, swap_work::Receipt receipt) {
                    if (receipt.work_error || receipt.catalogue_binding != anchor)
                        return lifecycle_refused(std::exchange(request.provider, {}),
                                                 "Native committed Memory binding changed");
                    auto at = std::ranges::find(detached_review_mounts_, request.provider,
                                                &DetachedReviewMount::provider);
                    if (expected) {
                        if (at == detached_review_mounts_.end() ||
                            at->membership.ticket != expected->ticket ||
                            at->membership.payload != expected->payload ||
                            !exact_review_mount(request.provider, *expected))
                            return failed_review_retirement(std::exchange(request.provider, {}));
                    } else if (at != detached_review_mounts_.end())
                        return failed_review_retirement(std::exchange(request.provider, {}));
                    if (request.action == ProviderLifecycleAction::attach)
                        return lifecycle_reply({ProviderLifecycleCode::complete,
                                                std::exchange(request.provider, {}), true});
                    if (expected) {
                        if (!retire_review_mount(request.provider, *expected))
                            return failed_review_retirement(std::exchange(request.provider, {}));
                        detached_review_mounts_.erase(at);
                    }
                    lifecycle_reply({ProviderLifecycleCode::complete,
                                     std::exchange(request.provider, {}), false});
                },
                transfer::move(request));
            auto admitted =
                swap_work::submit(swap_lane_->port(), swap_work::CheckReview{anchor}, finish);
            if (admitted != Enqueue::queued)
                finish(swap_work::Receipt{{}, {}, UV_EBUSY});
            return;
        }
        auto admission =
            begin_detached_mount(transfer::move(request).provider, transfer::move(anchor));
        if (std::holds_alternative<ProviderLifecycleReceipt>(admission))
            return lifecycle_reply(std::get<ProviderLifecycleReceipt>(transfer::move(admission)));
        auto admitted = swap_work::submit(
            swap_lane_->port(), std::get<swap_work::BindReview>(transfer::move(admission)),
            [this](swap_work::Receipt receipt) {
                finish_detached_attach(transfer::move(receipt));
            });
        if (admitted != Enqueue::queued)
            finish_detached_attach({{}, {}, UV_EBUSY});
    }
    Enqueue configuration(ConfigurationQuery query,
                          std::optional<m::cache_configuration::Patch> patch,
                          std::optional<memory::index_refresh::Request> refresh,
                          std::optional<memory::l3_inventory::SwapStatusQuery> swap,
                          std::optional<ProviderLifecycleRequest> provider, bool cache_idle,
                          LocalConfigurationDone done) noexcept {
        if (!host_ || !ticket_ || !configuration_loop_ || !done)
            return Enqueue::closed;
        if ((package_binding_ && package_binding_->reserved()) || scan_attempt_ ||
            configuration_done_ || (cache_owner_ && cache_owner_->observing()))
            return Enqueue::full;
        lease::access::make_rw(configuration_done_).assign(transfer::move(done));
        if (query == ConfigurationQuery::plugins_inspect) {
            if (provider || patch || refresh || swap) {
                finish_configuration(ConfigurationUnavailable{});
                return Enqueue::queued;
            }
            if (auto refusal = host_->begin_text_plugin_inspection(*ticket_)) {
                finish_configuration(*transfer::move(refusal));
                return Enqueue::queued;
            }
            auto joined = [port = callback_](InstalledRegistryObservation value) {
                port->call<&CommonTextService::plugin_inspected>(transfer::move(value));
            };
            auto admitted =
                plugin_inventory_work::submit(loop_work_->port(), inventory_port_, root_, joined);
            if (admitted != Enqueue::queued)
                joined(InstalledLanguageFailure{InstalledLanguageStage::work, 0, UV_EBUSY});
            return Enqueue::queued;
        }
        if (provider || memory_provider_query(query)) {
            if (!provider || patch || refresh || swap || query != provider_method(provider->action))
                finish_configuration(ConfigurationUnavailable{});
            else
                provider_lifecycle(query, *transfer::move(provider), cache_idle);
            return Enqueue::queued;
        }
        if (swap && (query == ConfigurationQuery::memory_swap_resume ||
                     query == ConfigurationQuery::memory_swap_start ||
                     (query == ConfigurationQuery::memory_swap_cancel && swap_busy()))) {
            if (patch || refresh || swap_method(swap->action) != query)
                finish_configuration(ConfigurationUnavailable{});
            else
                background_control(query, *transfer::move(swap), cache_idle);
            return Enqueue::queued;
        }
        if (refresh && refresh->provider && review_selection_ &&
            *refresh->provider != review_selection_->provider) {
            finish_configuration(MemoryInspectionReceipt{
                query, memory::l3_inventory::Outcome{memory::index_refresh::Receipt{
                           memory::index_refresh::Code::refused,
                           {},
                           {},
                           "Invalid index refresh arguments: provider is not mounted"}}});
            return Enqueue::queued;
        }
        auto operation =
            refresh && review_bound() && cache_idle && !review_slot_.busy() && !swap_busy()
                ? review_provider_->make_refresh()
                : nullptr;
        auto owner_idle = cache_idle && (!refresh || !swap_busy());
        if (swap && query == ConfigurationQuery::memory_swap_status &&
            swap->action == memory::l3_inventory::SwapControl::inspect &&
            swap_running(swap->job_id))
            status_recheck_.emplace(*swap);
        advance_configuration(host_->begin_text_configuration(
            *ticket_, query, transfer::move(patch), owner_idle, transfer::move(refresh),
            transfer::move(operation), transfer::move(swap)));
        return Enqueue::queued;
    }
    template <class Publish> struct CatalogueJoin {
        CommonTextService* service;
        Publish publish;
        CatalogueControlProgress operator()(CatalogueControlResult result,
                                            DialogueEpochResult observed) {
            auto next = std::exchange(service->continuation_, {});
            if (!next)
                return publish(std::nullopt);
            auto advanced = service->host_->resume_text_control(
                *service->ticket_, *transfer::move(next), transfer::move(result),
                transfer::move(observed));
            if (std::holds_alternative<HumanResidentQuery>(advanced)) {
                auto work = std::get<HumanResidentQuery>(transfer::move(advanced));
                service->continuation_.emplace(std::exchange(work.next, {}));
                return transfer::move(work).input;
            }
            return publish(std::get<HumanResidentReply>(transfer::move(advanced)));
        }
    };
    template <class Publish> Enqueue follow_catalogue(HumanResidentQuery query, Publish publish) {
        continuation_.emplace(std::exchange(query.next, {}));
        return effects_.catalogue(transfer::move(query).input,
                                  CatalogueJoin<Publish>{this, transfer::move(publish)});
    }
    Enqueue catalogue(HumanLine line, LocalCatalogueDone done) noexcept {
        if (!host_ || !ticket_ || !done)
            return Enqueue::closed;
        if (continuation_ || configuration_done_ || (cache_owner_ && cache_owner_->observing()) ||
            (resident_view_ && resident_view_().barriers.contains("memory_maintenance")))
            return Enqueue::full;
        auto interactive = supports(line.capabilities, ChannelCapabilities::model_confirmation);
        auto reset_interactive =
            supports(line.capabilities, ChannelCapabilities::reset_confirmation);
        auto step = host_->begin_text_control(*ticket_, transfer::move(line));
        if (auto* reply = std::get_if<HumanResidentReply>(&step)) {
            // A command panel consumes any pending human draft just as the
            // ordinary control dispatcher does. Retire the domain reset offer
            // before publishing the synchronous reply as well.
            if (std::holds_alternative<HumanCommandCatalog>(reply->reply) &&
                !effects_.retire_reset_offer()) {
                reply->menu.reset();
                reply->reply.emplace<HumanFailed>(HumanError::reset_prepare);
            }
            if (auto* log = std::get_if<HumanLogRequest>(&reply->reply)) {
                if (effects_.retire_reset_offer()) {
                    if (auto enabled = effects_.prompt_log(log->setting)) {
                        if (reply->menu && reply->menu->buttons.size() == 3)
                            reply->menu->buttons[*enabled ? 0 : 1].label.insert(0, "> ");
                        reply->reply.emplace<HumanLogState>(*enabled);
                    } else
                        reply->reply.emplace<HumanFailed>(HumanError::not_ready);
                } else
                    reply->reply.emplace<HumanFailed>(HumanError::reset_prepare);
            }
            Presentation display{std::get<HumanResidentReply>(transfer::move(step))};
            auto proposal = std::exchange(display.proposal, {});
            done({control_frames(transfer::move(display).reply, interactive, reset_interactive,
                                 bool(cache_owner_)),
                  transfer::move(proposal)});
            return Enqueue::queued;
        }
        auto query = std::get<HumanResidentQuery>(transfer::move(step));
        auto admitted = follow_catalogue(
            transfer::move(query),
            ff_static::bind_once(
                [this, interactive, reset_interactive](
                    auto done,
                    std::optional<HumanResidentReply> reply) -> DialogueControlPublication {
                    if (!reply)
                        return DialogueControlPublication{DropDialogueRecipe{}, {}};
                    auto final = transfer::move(reply).value();
                    auto recipe = std::exchange(final.recipe, {});
                    auto generation = final.catalogue_generation;
                    Presentation display{transfer::move(final)};
                    auto proposal = std::exchange(display.proposal, {});
                    if (cache_owner_)
                        if (auto* observed = std::get_if<m::HostCacheConfigurationObservation>(
                                &display.reply.reply);
                            observed && observed->configuration.storage &&
                            observed->configuration.storage.extent ==
                                m::settings::Extent::committed &&
                            observed->configuration.previous && observed->configuration.current)
                            cache_owner_->changed(*observed->configuration.previous,
                                                  *observed->configuration.current);
                    auto frames = control_frames(transfer::move(display).reply, interactive,
                                                 reset_interactive, bool(cache_owner_));
                    return DialogueControlPublication{
                        transfer::move(recipe), generation,
                        ff_static::bind_once(
                            [](auto done, auto frames, auto proposal,
                               std::optional<DialogueCode> failed) {
                                if (failed) {
                                    Json diagnostic{{"event", "native_recipe_publication_failed"},
                                                    {"code", static_cast<int>(*failed)}};
                                    if (!frames.empty()) {
                                        if (auto* prior = std::get_if<channel::PresentationFailure>(
                                                &frames.back()))
                                            wire_json::put(&diagnostic, "prior_error",
                                                           std::exchange(prior->diagnostic, {}));
                                        frames.pop_back(); // replace the single terminal
                                    }
                                    frames.emplace_back(channel::PresentationFailure{
                                        channel::FailureKind::terminal, diagnostic.dump()});
                                }
                                done({transfer::move(frames), transfer::move(proposal)});
                            },
                            transfer::move(done), transfer::move(frames),
                            transfer::move(proposal))};
                },
                transfer::move(done)));
        if (admitted != Enqueue::queued) {
            continuation_.reset();
            if (!host_->abandon_text_control(*ticket_))
                return Enqueue::closed;
        }
        return admitted;
    }

    bool cache_ready() noexcept {
        if (!resident_view_ || side_active_ || review_slot_.busy() || continuation_ ||
            configuration_done_ || swap_busy())
            return false;
        auto view = resident_view_();
        return view.serving && !view.quiescing && !view.pending_users &&
               view.admission(TurnKind::chat) == Admission::eligible;
    }
    Enqueue
    cache_observe(std::function<void(std::optional<m::HostCacheConfigurationObservation>)> done) {
        if (!cache_ready() || !done)
            return Enqueue::full;
        return effects_.catalogue(
            CatalogueControlInput{m::cache_configuration::Command{}},
            ff_static::bind_once(
                [](auto done, CatalogueControlResult result,
                   DialogueEpochResult) -> CatalogueControlProgress {
                    std::optional<m::HostCacheConfigurationObservation> value;
                    if (auto* step = std::get_if<DialogueStep>(&result))
                        if (auto* receipt = std::get_if<DialogueControlReceipt>(step))
                            if (std::holds_alternative<m::HostCacheConfigurationObservation>(
                                    receipt->value))
                                value.emplace(std::get<m::HostCacheConfigurationObservation>(
                                    std::get<DialogueControlReceipt>(
                                        std::get<DialogueStep>(transfer::move(result)))
                                        .value));
                    return DialogueControlPublication{
                        KeepDialogueRecipe{},
                        {},
                        ff_static::bind_once(
                            [](auto done, auto value, std::optional<DialogueCode> failed) {
                                done(failed ? std::nullopt : transfer::move(value));
                            },
                            transfer::move(done), transfer::move(value))};
                },
                transfer::move(done)));
    }
    Enqueue cache_heartbeat(m::PaidHeartbeat input, cache_paid::Owner::Done done) {
        if (!cache_ready() || !done)
            return Enqueue::full;
        return effects_.catalogue(
            transfer::move(input),
            ff_static::bind_once(
                [](auto done, CatalogueControlResult result,
                   DialogueEpochResult) -> CatalogueControlProgress {
                    std::optional<m::PaidHeartbeatReceipt> value;
                    if (auto* step = std::get_if<DialogueStep>(&result))
                        if (std::holds_alternative<m::PaidHeartbeatReceipt>(*step))
                            value.emplace(std::get<m::PaidHeartbeatReceipt>(
                                std::get<DialogueStep>(transfer::move(result))));
                    return DialogueControlPublication{
                        KeepDialogueRecipe{},
                        {},
                        ff_static::bind_once(
                            [](auto done, auto value, std::optional<DialogueCode> failed) {
                                done(failed ? std::nullopt : transfer::move(value));
                            },
                            transfer::move(done), transfer::move(value))};
                },
                transfer::move(done)));
    }
    cache_paid::Owner::HotReceipt hot_result(HumanResidentReply value) {
        cache_paid::Owner::HotReceipt result{
            CacheHotOutcome::unavailable, false, !value.transport && !value.followup, {}};
        if (auto* compact = std::get_if<DialogueCompactReport>(&value.reply)) {
            bool complete = compact_complete(compact);
            result.outcome = complete ? CacheHotOutcome::compacted
                             : compact->extent == m::Extent::not_submitted
                                 ? CacheHotOutcome::unavailable
                                 : CacheHotOutcome::failed;
            result.cancelled =
                compact->cancelled && !compact->installed && !compact->failure && !compact->cleanup;
            result.clean &= compact->ready && !compact->cleanup && !compact->outstanding_stream &&
                            !compact->outstanding_attempt && !compact->accounting_failure;
            if (compact->accounting_failure)
                report({{"event", "native_paid_hot_compact_accounting_failed"},
                        {"code", static_cast<int>(*compact->accounting_failure)}});
            if (complete && compact->proposal)
                result.proposal.emplace(*std::exchange(compact->proposal, {}));
        } else if (value.transport) {
            result.outcome = CacheHotOutcome::failed;
        }
        // Keep the real typed domain diagnostic, not a fabricated successful
        // user-control reply. Presentation never contains the proposal body.
        auto diagnostic = [this](DisplayKind, Json event) {
            report({{"event", "native_paid_hot_compact"}, {"receipt", transfer::move(event)}});
            return true;
        };
        (void)present(diagnostic, std::exchange(value.reply, {}));
        if (value.followup)
            (void)present(diagnostic, *std::exchange(value.followup, {}));
        return result;
    }
    Enqueue cache_hot_compact(m::budget::PaidHotCompact input, cache_paid::Owner::HotDone done) {
        if (!cache_ready() || !done || !host_ || !ticket_ || active_hot_)
            return Enqueue::full;
        auto step = host_->begin_text_hot_compact(*ticket_, input);
        if (std::holds_alternative<HumanResidentReply>(step)) {
            done(hot_result(std::get<HumanResidentReply>(transfer::move(step))));
            return Enqueue::queued;
        }
        auto query = std::get<HumanResidentQuery>(transfer::move(step));
        active_hot_.emplace(transfer::move(input));
        auto admitted = follow_catalogue(
            transfer::move(query),
            ff_static::bind_once(
                [this](auto done,
                       std::optional<HumanResidentReply> reply) -> DialogueControlPublication {
                    if (!reply)
                        return DialogueControlPublication{
                            DropDialogueRecipe{},
                            {},
                            [this, done = transfer::move(done)](std::optional<DialogueCode>) {
                                active_hot_.reset();
                                done({});
                            }};
                    auto final = transfer::move(reply).value();
                    auto recipe = std::exchange(final.recipe, {});
                    auto generation = final.catalogue_generation;
                    auto receipt = hot_result(transfer::move(final));
                    return DialogueControlPublication{
                        transfer::move(recipe), generation,
                        ff_static::bind_once(
                            [this](auto done, auto receipt, std::optional<DialogueCode> failed) {
                                active_hot_.reset();
                                if (failed)
                                    receipt.clean = false;
                                done(transfer::move(receipt));
                            },
                            transfer::move(done), transfer::move(receipt))};
                },
                transfer::move(done)));
        if (admitted != Enqueue::queued) {
            active_hot_.reset();
            continuation_.reset();
            if (!host_->abandon_text_control(*ticket_))
                return Enqueue::closed;
        }
        return admitted;
    }
    DialogueHotCancel cache_hot_cancel(m::budget::PaidHotCompact permit) {
        if (active_hot_ != permit)
            return DialogueHotCancel::stale;
        if (continuation_) {
            if (auto* profile = std::get_if<HumanProfileRead>(&*continuation_))
                return profile->cancel_hot(transfer::move(permit)) ? DialogueHotCancel::accepted
                                                                   : DialogueHotCancel::stale;
            if (std::holds_alternative<HumanRecipeRebind>(*continuation_))
                return DialogueHotCancel::too_late;
        }
        return effects_.cancel_hot_compact(transfer::move(permit));
    }
    void cache_tick(bool idle, bool demand) {
        if (!cache_owner_)
            return;
        cache_owner_->pump(idle && cache_ready(), demand);
        if (cache_stop_wait_ && cache_owner_->drained()) {
            cache_stop_wait_ = false;
            cache_owner_clean = cache_owner_->clean();
            effects_.quiesce([this] { finish_effect_shutdown(); });
        }
    }
    Enqueue cache_selection(HumanInteractionSelection selection, channel::UserRoute route,
                            std::uint64_t scope, LocalCatalogueDone done) {
        if (!cache_owner_ || !done)
            return Enqueue::invalid;
        auto claim = cache_owner_->claim(transfer::move(route), std::exchange(selection.id, {}),
                                         std::exchange(selection.token, {}));
        if (!claim)
            return Enqueue::invalid;
        if (!host_ || !ticket_ || !host_->retire_text_advice(*ticket_, scope) ||
            !effects_.retire_reset_offer())
            return Enqueue::invalid;
        if (*claim == cache_notice::Action::compact)
            return catalogue(HumanLine{"/compact", scope}, transfer::move(done));
        if (*claim == cache_notice::Action::dismiss) {
            done({{channel::TextDelta{"Cache reminder dismissed."},
                   channel::Completed{channel::CompletionKind::control,
                                      channel::FinishReason::stop}},
                  {}});
            return Enqueue::queued;
        }
        m::cache_configuration::Patch patch;
        patch.enabled.emplace(false);
        return configuration(
            ConfigurationQuery::cache_configure, transfer::move(patch), {}, {}, {}, true,
            ff_static::bind_once(
                [](auto done, Json response, std::function<void(bool)> notice) {
                    if (notice)
                        notice(false);
                    if (response.value("ok", false))
                        done({{channel::TextDelta{
                                   "Compaction reminders before cache expiry are disabled."},
                               channel::Completed{channel::CompletionKind::control,
                                                  channel::FinishReason::stop}},
                              {}});
                    else
                        done({{channel::PresentationFailure{channel::FailureKind::terminal,
                                                            "Could not disable cache reminders."}},
                              {}});
                },
                transfer::move(done)));
    }
    void start_cold_recovery(std::optional<swap_work::Receipt> observed,
                             port::Owner<memory::index_refresh::Operation> facet,
                             port::Owner<memory::swap_facet::Operation> generation_facet,
                             std::string unavailable) {
        if (!observed || !observed->scanned_jobs)
            return;
        namespace swap = memory::swap;
        namespace runner = memory::swap_runner;
        auto* storage = &observed->result.storage;
        if (observed->work_error || storage->stage != swap::Stage::complete || storage->system ||
            storage->sqlite || storage->cleanup || storage->extent == swap::Extent::unknown ||
            !storage->recovery) {
            report({{"event", "memory_swap_recovery_refused"},
                    {"stage", static_cast<int>(storage->stage)},
                    {"system", storage->system},
                    {"sqlite", storage->sqlite},
                    {"cleanup", storage->cleanup},
                    {"extent", static_cast<int>(storage->extent)},
                    {"work_error", observed->work_error}});
            return;
        }
        auto plan = *std::exchange(storage->recovery, {});
        if (!plan.superseded.empty() || !plan.deferred.empty() || plan.selected) {
            Json deferred = Json::array();
            for (auto entry = plan.deferred.begin(); entry != plan.deferred.end(); ++entry) {
                auto reason = entry->reason == swap::RecoveryReason::prepublication
                                  ? "prepublication_not_mounted"
                              : entry->reason == swap::RecoveryReason::foreign_owner
                                  ? "foreign_prepublication_owner"
                              : entry->reason == swap::RecoveryReason::notice_required
                                  ? "prepublication_notice_required"
                              : entry->reason == swap::RecoveryReason::index_unmounted
                                  ? "committed_index_not_mounted"
                                  : "target_binding_changed";
                deferred.push_back({{"job_id", std::exchange(entry->id, {})}, {"reason", reason}});
            }
            report({{"event", "memory_swap_recovery"},
                    {"selected", plan.selected ? Json(plan.selected->id) : Json(nullptr)},
                    {"superseded", std::exchange(plan.superseded, {})},
                    {"deferred", transfer::move(deferred)},
                    {"extent", static_cast<int>(storage->extent)}});
        }
        if (!plan.selected)
            return;
        auto id = plan.selected->id;
        if (plan.selected->needs_source) {
            auto admitted = generation_background_->start(
                swap_work::AdmitGeneration{{root_, id, transfer::move(generation_facet), false,
                                            std::exchange(plan.selected, {}),
                                            transfer::move(unavailable)}},
                id,
                [this, id](swap_work::Receipt receipt,
                           swap_work::GenerationBackground::Notice notice) {
                    auto const* result = receipt.generation ? &*receipt.generation : nullptr;
                    if (receipt.work_error || !result ||
                        result->stage != memory::swap_generation::Stage::admitted ||
                        receipt.notice != swap_work::NoticeAuthority::no_route) {
                        Json diagnostic{
                            {"event", "memory_swap_recovery_launch_refused"},
                            {"job_id", id},
                            {"stage", result ? static_cast<int>(result->stage) : -1},
                            {"diagnostic", result
                                               ? result->diagnostic
                                               : "Native cold prepublication receipt unavailable"},
                            {"extent", result ? static_cast<int>(result->storage.extent) : 0},
                            {"work_error", receipt.work_error}};
                        if (result && result->failure) {
                            auto const* r = &*result->failure;
                            wire_json::put(&diagnostic, "error_record",
                                           {{"stage", static_cast<int>(r->stage)},
                                            {"sqlite", r->sqlite},
                                            {"extent", static_cast<int>(r->extent)}});
                        }
                        report(transfer::move(diagnostic));
                    }
                    if (notice)
                        notice(false);
                });
            if (admitted != Enqueue::queued)
                report({{"event", "memory_swap_recovery_launch_refused"},
                        {"job_id", id},
                        {"diagnostic", "Native prepublication recovery slot unavailable"}});
            return;
        }
        auto admitted = swap_background_->start(
            id, transfer::move(facet),
            [this, id](swap_work::Receipt receipt) {
                auto const* result = &receipt.result;
                if (receipt.work_error ||
                    (result->code != runner::Code::batch &&
                     result->code != runner::Code::terminal) ||
                    result->physical == memory::index_refresh::Code::unconfirmed) {
                    Json diagnostic{{"event", "memory_swap_recovery_launch_refused"},
                                    {"job_id", id},
                                    {"diagnostic", result->diagnostic},
                                    {"stage", static_cast<int>(result->storage.stage)},
                                    {"system", result->storage.system},
                                    {"sqlite", result->storage.sqlite},
                                    {"cleanup", result->storage.cleanup},
                                    {"extent", static_cast<int>(result->storage.extent)},
                                    {"launch_extent", static_cast<int>(result->launch)},
                                    {"physical", static_cast<int>(result->physical)},
                                    {"work_error", receipt.work_error}};
                    if (result->recovery_error) {
                        auto const* record = &*result->recovery_error;
                        wire_json::put(&diagnostic, "error_record",
                                       {{"stage", static_cast<int>(record->stage)},
                                        {"system", record->system},
                                        {"sqlite", record->sqlite},
                                        {"cleanup", record->cleanup},
                                        {"extent", static_cast<int>(record->extent)}});
                    }
                    report(transfer::move(diagnostic));
                }
            },
            transfer::move(plan).selected);
        if (admitted != Enqueue::queued)
            report({{"event", "memory_swap_recovery_launch_refused"},
                    {"job_id", transfer::move(id)},
                    {"diagnostic", "Native background slot admission unavailable"}});
    }

  public:
    HumanHostClose host_close;
    LocalResidentChannelReport channel_close;
    bool joined = false;
    bool channel_directory_closed = true;
    bool language_retired = true;
    bool cache_owner_clean = true;
    std::uint64_t remaining_hubs = 0;
    int signal_cleanup = 0;
    std::optional<DialogueCode> unresolved_control;
    CommonTextService(std::string root, std::optional<std::string> deployment,
                      DiagnosticSink output, channel::LocalMountMode mode,
                      ResidentProviders providers, bool enable_tools)
        : output_(transfer::move(output)), root_(transfer::move(root)),
          deployment_(transfer::move(deployment)), mount_mode_(mode), enable_tools_(enable_tools) {
        if (std::holds_alternative<LanguageComposition>(providers)) {
            language_.emplace(std::get<LanguageComposition>(transfer::move(providers)));
            lease::access::make_rw(external_factory_.kinds)
                .assign(std::exchange(language_->kinds, {}));
        } else if (std::holds_alternative<InstalledComposition>(providers)) {
            installed_.emplace(std::get<InstalledComposition>(transfer::move(providers)));
        } else
            lease::access::make_rw(external_factory_)
                .assign(std::get<ExternalChannelFactory>(transfer::move(providers)));
    }
    // Reuse the service's single write lineage. The resident owns only the
    // two grants on this forwarding endpoint, never new roots on the service
    // or on its dialogue owner (also used by the isolated text path).
    bool compaction_supported() const noexcept {
        return effects_.supports_compaction();
    }
    bool persistence_required() const noexcept {
        return effects_.requires_persistence();
    }
    Enqueue submit_effect(Effect effect) noexcept {
        return effects_.submit(transfer::move(effect));
    }
    void cancel_effect(Ticket ticket) noexcept {
        effects_.cancel_generation(transfer::move(ticket));
    }
    void latch_effect(Lease value) noexcept {
        effects_.stop_latched(transfer::move(value));
    }
    prompt::ToolGuidance active_guidance() const {
        return effects_.tool_guidance();
    }
    class ResidentEndpoint final {
      private:
        ::pal::native_v1::ResidentSlot<::pal::native_v1::EffectPort, ResidentEndpoint>
            effects_slot_{this};
        ::pal::native_v1::ResidentSlot<::pal::native_v1::LoopService, ResidentEndpoint>
            service_slot_{this};

      public:
        [[nodiscard]] auto bind_effects() {
            return effects_slot_.bind_effects();
        }
        [[nodiscard]] auto bind_service() {
            return service_slot_.bind_service();
        }

      private:
        ServicePort::Route service_;

      public:
        explicit ResidentEndpoint(ServicePort::Route service) noexcept
            : service_(transfer::move(service)) {}
        bool supports_compaction() const noexcept {
            return service_->call<&CommonTextService::compaction_supported>();
        }
        bool requires_persistence() const noexcept {
            return service_->call<&CommonTextService::persistence_required>();
        }
        Enqueue submit(Effect effect) noexcept {
            return service_->call<&CommonTextService::submit_effect>(transfer::move(effect));
        }
        void cancel_generation(Ticket ticket) noexcept {
            service_->call<&CommonTextService::cancel_effect>(transfer::move(ticket));
        }
        void stop_latched(Lease value) noexcept {
            service_->call<&CommonTextService::latch_effect>(transfer::move(value));
        }
        bool attach(uv_loop_s*) noexcept {
            return false;
        }
        bool attach(uv_loop_s* loop, HumanLoopIngress ingress,
                    BackgroundIngress background) noexcept {
            return service_->call<&CommonTextService::attach>(loop, transfer::move(ingress),
                                                              transfer::move(background));
        }
        void shutdown() noexcept {
            service_->call<&CommonTextService::shutdown>();
        }
    };
    ResidentEndpoint endpoint() {
        return ResidentEndpoint(callback_);
    }
    bool report(Json value) {
        return output_ && output_(transfer::move(value));
    }
    [[nodiscard]] LocalResidentTextChannel::ControlPorts control_ports() {
        return {
            .catalogue =
                [this](HumanLine line, LocalCatalogueDone done) {
                    return catalogue(transfer::move(line), transfer::move(done));
                },
            .review =
                [this](ReviewRequest request, channel::UserRoute route, LocalReviewDone done) {
                    return review(transfer::move(request), transfer::move(route),
                                  transfer::move(done));
                },
            .classify =
                [this](std::string text) {
                    return host_ && ticket_
                               ? host_->classify_text_control(*ticket_, transfer::move(text))
                               : HumanControlPlan{HumanControlRoute::unavailable, {}};
                },
            .retire_advice =
                [this](std::uint64_t scope) {
                    return host_ && ticket_ && host_->retire_text_advice(*ticket_, scope) &&
                           effects_.retire_reset_offer();
                },
            .status = [this](LocalStatusFacts facts) { return status(facts); },
            .side_port = LocalSidePort{[this](DialogueTextDelivery input, LocalSideDone done) {
                                           return side_question(transfer::move(input),
                                                                transfer::move(done));
                                       },
                                       [this](std::string binding, std::string message) {
                                           return effects_.stop_side(transfer::move(binding),
                                                                     transfer::move(message));
                                       }},
            .configuration_port =
                [this](ConfigurationQuery query, std::optional<m::cache_configuration::Patch> patch,
                       std::optional<memory::index_refresh::Request> refresh,
                       std::optional<memory::l3_inventory::SwapStatusQuery> swap,
                       std::optional<ProviderLifecycleRequest> provider, bool idle,
                       LocalConfigurationDone done) {
                    return configuration(query, transfer::move(patch), transfer::move(refresh),
                                         transfer::move(swap), transfer::move(provider), idle,
                                         transfer::move(done));
                },
            .terminal_render = terminal_frames,
            .panel = [this](HumanMenuChoice choice, std::uint64_t scope) -> LocalPanelResult {
                auto selected =
                    host_ && ticket_
                        ? host_->select_text_panel(*ticket_, transfer::move(choice), scope)
                        : HumanPanelSelection{HumanFailed{HumanError::not_ready}};
                if (std::holds_alternative<HumanControlPlan>(selected))
                    return std::get<HumanControlPlan>(transfer::move(selected));
                if (std::holds_alternative<HumanRefused>(selected))
                    return control_frames(
                        HumanResidentReply{std::get<HumanRefused>(transfer::move(selected))}, false,
                        false, false);
                return control_frames(
                    HumanResidentReply{std::get<HumanFailed>(transfer::move(selected))}, false,
                    false, false);
            },
            .panel_view =
                [this] {
                    auto reply = host_ && ticket_ ? host_->active_text_panel(*ticket_)
                                                  : HumanReply{HumanFailed{HumanError::not_ready}};
                    return control_frames(HumanResidentReply{transfer::move(reply)}, false, false,
                                          bool(cache_owner_));
                }};
    }
    bool attach(uv_loop_s* loop, HumanLoopIngress ingress, BackgroundIngress background) noexcept {
        // Cold startup only: the same existing native host composition and
        // its actual identity/settings/checkpoint joins. No independent turn
        // consumer survives this startup scope.
        // Own stop signals before any plugin can launch a child. A signal
        // arriving during attach is delivered when this loop starts pumping.
        lease::access::make_rw(stop_).assign(ingress.stop);
        for (std::size_t i = 0; i < signals_.size(); ++i) {
            auto status = uv_signal_init(loop, &signals_[i]);
            if (status)
                return false;
            signal_initialized_[i] = true;
            uv_handle_set_data(interop::uv_handle(&signals_[i]), this);
            if (uv_signal_start(
                    &signals_[i],
                    [](uv_signal_t* h, int kind) {
                        auto* service = static_cast<CommonTextService*>(h->data);
                        if (kind == SIGUSR1)
                            return service->dump_scene(h->loop);
                        if (service->stop_)
                            service->stop_();
                    },
                    i == 2 ? SIGUSR1
                    : i    ? SIGTERM
                           : SIGINT))
                return false;
        }
        ColdDialogueJoiner cold;
        const bool installed = installed_.has_value();
        std::optional<RuntimeRootLease> admitted;
        std::optional<InstalledOwnerRoster> owners;
        if (installed) {
            std::error_code ec;
            auto canonical = std::filesystem::canonical(root_, ec);
            if (ec || !std::filesystem::is_directory(canonical, ec) || ec) {
                report({{"event", "error"},
                        {"stage", "installed_language_root"},
                        {"system", ec.value()}});
                return false;
            }
            root_.assign(canonical.string());
            auto leased = RuntimeRootLease::acquire(root_);
            if (auto* fault = std::get_if<RuntimeLeaseFailure>(&leased)) {
                report({{"event", "error"},
                        {"stage", "installed_language_root_lock"},
                        {"code", static_cast<int>(fault->code)},
                        {"system", fault->system}});
                return false;
            }
            admitted.emplace(std::get<RuntimeRootLease>(transfer::move(leased)));
            if (auto migration = admitted->endpoint_migration_fence()) {
                auto cleanup = admitted->close();
                report({{"event", "error"},
                        {"stage", "endpoint_migration"},
                        {"code", static_cast<int>(migration->code)},
                        {"system", migration->system},
                        {"root_cleanup", cleanup.root},
                        {"package_cleanup", cleanup.package}});
                return false;
            }
            auto plan =
                installed_language_plan(root_, lease::access::make_ro(std::as_const(*admitted)),
                                        std::exchange(installed_->ports, {}));
            if (auto* fault = std::get_if<InstalledLanguageFailure>(&plan)) {
                auto cleanup = admitted->close();
                report({{"event", "error"},
                        {"stage", fault->stage == InstalledLanguageStage::memory_binding
                                      ? "review_provider_binding"
                                  : fault->stage == InstalledLanguageStage::language_unavailable
                                      ? "installed_language_unavailable"
                                  : fault->stage == InstalledLanguageStage::passive_declaration
                                      ? "installed_passive_declaration"
                                  : fault->stage == InstalledLanguageStage::cache_declaration
                                      ? "installed_cache_declaration"
                                      : "installed_language_registry"},
                        {"code", static_cast<int>(fault->stage)},
                        {"detail", fault->detail},
                        {"system", fault->system},
                        {"root_cleanup", cleanup.root},
                        {"package_cleanup", cleanup.package}});
                return false;
            }
            auto ready = std::get<InstalledLanguageReady>(transfer::move(plan));
            owners.emplace(std::exchange(ready.owners, {}));
            plugins_.discover(&owners->declarations);
            if (ready.language) {
                language_.emplace(*std::exchange(ready.language, {}));
                lease::access::make_rw(external_factory_.kinds)
                    .assign(std::exchange(language_->kinds, {}));
                review_lineages_.assign(language_->reviews.begin(), language_->reviews.end());
            }
            if (ready.tool_ports)
                lease::access::make_rw(tool_language_ports_)
                    .assign(std::exchange(ready.tool_ports, {}));
        }
        const bool cache_selected =
            owners && owners->cache_control == CacheControlMount::configured;
        auto startup = HumanDialogueHost::open(
            root_, std::exchange(deployment_, {}), &cold.port,
            HumanDialogueHost::Channels{mount_mode_, external_factory_.kinds,
                                        external_factory_.source},
            HumanDialogueHost::Session{
                .stream = true,
                .review = true,
                .tool_guidance =
                    [port = callback_] {
                        return port->call<&CommonTextService::active_guidance>();
                    }},
            transfer::move(admitted), transfer::move(owners));
        if (std::holds_alternative<HumanStartupFailure>(startup)) {
            (void)startup_error(std::get<HumanStartupFailure>(transfer::move(startup)), output_);
            return false;
        }
        auto ready = std::get<HumanHostReady>(transfer::move(startup));
        lease::access::make_rw(host_).assign(std::exchange(ready.host, {}));
        // Normal configured startup never writes the endpoint roster. The
        // explicit recovery path keeps its existing wizard transaction.
        root_.assign(ready.root);
        review_directory_.emplace();
        if (installed && (!language_ || language_->reviews.empty()) &&
            host_->review_provider_selection()) {
            report({{"event", "error"},
                    {"stage", "review_provider_binding"},
                    {"diagnostic", "Committed Memory provider has no enabled native declaration"}});
            return false;
        }
        if (language_ && !language_->reviews.empty()) {
            // Mount only the exact declared committed binding under the root lease.
            auto selected = host_->review_provider_selection();
            auto registration = selected ? language_->review(selected->provider) : std::nullopt;
            if (!registration) {
                report({{"event", "error"}, {"stage", "review_provider_binding"}});
                return false;
            }
            auto factory = language_->ports->create_review(registration->module, *selected,
                                                           registration->index_refresh);
            if (!factory) {
                report({{"event", "error"}, {"stage", "review_provider_open"}});
                return false;
            }
            auto mount = claim_review_mount(selected->provider);
            auto pin = begin_review_binding(*selected, mount);
            if (pin.code != memory::BindingCode::ok || !pin.operation) {
                if (mount.ticket)
                    (void)review_directory_->release({selected->provider, mount.ticket});
                report({{"event", "error"}, {"stage", "review_provider_binding"}});
                return false;
            }
            auto joined =
                cold.memory_work(swap_work::BindReview{*selected, factory->make_binding()});
            auto proof = joined && joined->binding && !joined->work_error
                             ? *std::exchange(joined->binding, {})
                             : ReviewBindingProof{};
            auto diagnostic = proof.diagnostic;
            if (!settle_review_binding(transfer::move(pin), transfer::move(proof))) {
                auto retired = review_directory_->release({selected->provider, mount.ticket});
                report({{"event", "error"},
                        {"stage", "review_provider_binding"},
                        {"diagnostic", transfer::move(diagnostic)},
                        {"retired", retired.code == memory::ModuleCode::ok &&
                                        retired.ticket == mount.ticket}});
                return false;
            }
            review_mount_.emplace(mount);
            review_selection_.emplace(*transfer::move(selected));
            lease::access::make_rw(review_provider_).assign(transfer::move(factory));
        }
        auto recovery_facet = review_bound() ? review_provider_->make_swap_index() : nullptr;
        auto generation_recovery_facet =
            review_bound() ? generation_facet(review_selection_->provider) : nullptr;
        std::optional<memory::index_refresh::Binding> recovery_anchor;
        std::vector<std::string> generation_targets;
        if (review_bound()) {
            recovery_anchor.emplace(memory::index_refresh::Binding{
                root_, review_selection_->provider, review_selection_->generation});
            if (recovery_facet && recovery_facet->binding() != *recovery_anchor) {
                report({{"event", "error"}, {"stage", "memory_recovery_binding"}});
                return false;
            }
            if (generation_recovery_facet)
                generation_targets.push_back(review_selection_->provider);
            // A unique durable job may authorize restoration of an inactive
            // declared target. This is not a claim that its physical capability
            // is mounted; import and binding occur only after selection.
            for (auto declaration = language_->reviews.cbegin();
                 declaration != language_->reviews.cend(); ++declaration)
                if (declaration->provider != review_selection_->provider &&
                    declaration->index_refresh)
                    generation_targets.push_back(declaration->provider);
        }
        auto recovery_scan = review_provider_
                                 ? cold.memory_work(swap_work::Scan{
                                       root_, transfer::move(recovery_anchor), bool(recovery_facet),
                                       transfer::move(generation_targets)})
                                 : std::optional<swap_work::Receipt>{};
        // The root lease precedes abandoned fence recovery. An uncertain
        // physical guard cannot be treated as a ready Memory provider.
        if (review_provider_ &&
            (!recovery_scan || !recovery_scan->recovered_fence ||
             recovery_scan->recovered_fence->stage != memory::fence::Stage::complete ||
             recovery_scan->recovered_fence->system || recovery_scan->recovered_fence->sqlite ||
             recovery_scan->recovered_fence->cleanup ||
             recovery_scan->recovered_fence->guard == memory::fence::Extent::unknown ||
             recovery_scan->recovered_fence->catalogue == memory::fence::Extent::unknown)) {
            Json diagnostic{{"event", "error"}, {"stage", "memory_fence_recovery"}};
            if (recovery_scan && recovery_scan->recovered_fence) {
                auto const* f = &*recovery_scan->recovered_fence;
                wire_json::put(&diagnostic, "receipt",
                               {{"stage", static_cast<int>(f->stage)},
                                {"system", f->system},
                                {"sqlite", f->sqlite},
                                {"cleanup", f->cleanup},
                                {"guard", static_cast<int>(f->guard)},
                                {"catalogue", static_cast<int>(f->catalogue)}});
            }
            report(transfer::move(diagnostic));
            return false;
        }
        std::string recovery_target_refusal;
        if (recovery_scan && recovery_scan->result.storage.recovery &&
            recovery_scan->result.storage.recovery->selected &&
            recovery_scan->result.storage.recovery->selected->needs_source) {
            auto const* selection = &*recovery_scan->result.storage.recovery->selected;
            auto job = memory::swap::detail::decode_job(selection->row);
            if (!job || !review_bound() || job->source_provider != review_selection_->provider ||
                job->source != review_selection_->generation) {
                generation_recovery_facet.reset();
                recovery_target_refusal.assign("Native cold generation source binding unavailable");
            } else if (job->target_provider != review_selection_->provider) {
                auto restored = restore_cold_target(&cold, std::exchange(job->target_provider, {}));
                lease::access::make_rw(generation_recovery_facet)
                    .assign(std::exchange(restored.facet, {}));
                recovery_target_refusal.assign(transfer::move(restored).diagnostic);
                if (review_retirement_failed_) {
                    report({{"event", "error"},
                            {"stage", "memory_recovery_target_retirement"},
                            {"diagnostic", recovery_target_refusal}});
                    return false;
                }
            }
        }
        const bool configured_mount = mount_mode_ == channel::LocalMountMode::configured;
        if (configured_mount && !ready.configured_channel)
            return false;
        auto declarations = configured_mount ? *std::exchange(ready.configured_channel, {})
                                             : channel::ConfiguredChannelPlan{};
        if (!configured_mount) {
            auto configured = channel::ensure_recovery_endpoint(std::exchange(ready.root, {}));
            if (auto* failure = std::get_if<channel::RecoveryConfigFailure>(&configured)) {
                report({{"event", "error"},
                        {"stage", "common_channel_configuration"},
                        {"code", static_cast<int>(failure->stage)},
                        {"sqlite", failure->sqlite_code},
                        {"cleanup", failure->cleanup_code},
                        {"extent", static_cast<int>(failure->extent)}});
                return false;
            }
            declarations.sockets.push_back(
                std::get<channel::LocalSocketDeclaration>(transfer::move(configured)));
        }
        auto active_provider = std::ranges::find_if(declarations.external,
                                                    &channel::ExternalChannelDeclaration::opens);
        auto active_socket =
            std::ranges::find_if(declarations.sockets, &channel::LocalSocketDeclaration::opens);
        if (active_socket == declarations.sockets.end() &&
            active_provider == declarations.external.end())
            return false;
        auto channel_id = active_socket == declarations.sockets.end() ? active_provider->endpoint
                                                                      : active_socket->endpoint;
        auto unmounted =
            declarations.unmounted +
            (declarations.sockets.empty() ? 0 : declarations.sockets.front().unmounted);
        std::vector<std::string> channel_ids, sink_ids;
        for (auto declaration = declarations.sockets.cbegin();
             declaration != declarations.sockets.cend(); ++declaration)
            if (declaration->opens())
                channel_ids.push_back(declaration->endpoint);
        for (auto declaration = declarations.sinks.cbegin();
             declaration != declarations.sinks.cend(); ++declaration) {
            if (!declaration->opens())
                continue;
            channel_ids.push_back(declaration->endpoint);
            sink_ids.push_back(declaration->endpoint);
        }
        for (auto declaration = declarations.external.cbegin();
             declaration != declarations.external.cend(); ++declaration)
            if (declaration->opens())
                channel_ids.push_back(declaration->endpoint);
        auto graph = host_->transfer_text_graph(&cold.port);
        auto* transferred = std::get_if<HumanHostTextGraph>(&graph);
        if (!transferred) {
            report({{"event", "error"}, {"stage", "common_text_prepare"}});
            return false;
        }
        ticket_.emplace(transferred->ticket);
        port::Owner<TaskEventSource> events, observations;
        auto attachment = effects_.attach_sink<LocalResidentTextChannel>(
            loop, std::exchange(transferred->owner, {}), transferred->generation,
            std::exchange(transferred->recipe, {}));
        if (!attachment) {
            lease::access::make_rw(dialogue_).assign(
                decltype(dialogue_){false, DialogueFault{DialogueCode::invariant}});
            return false;
        }
        attached_ = true;
        auto socket = transfer::move(attachment).value();
        shutdown_port_.emplace(socket);
        if (!effects_.bind_auto_profile([this](AutoProfileInput input) {
                return host_->text_auto_profile(*ticket_, transfer::move(input));
            }))
            return false;
        // A registry can contain only disabled providers. Obtaining an
        // observation port initializes the language image, so only bind one
        // for an admitted consumer. A tool facet may attach channels later.
        bool observe_language = active_provider != declarations.external.end() || review_bound();
        if (enable_tools_) {
            NativeToolHostOptions tool_options;
            std::error_code tool_ec;
            const auto manifest =
                std::filesystem::path(root_) / "config/native_tool_providers.json";
            const auto entry = std::filesystem::symlink_status(manifest, tool_ec);
            // An absent declaration is a valid empty surface. A broken declaration
            // must never silently turn an installed tool host into a text-only one.
            const bool absent = entry.type() == std::filesystem::file_type::not_found &&
                                tool_ec == std::errc::no_such_file_or_directory;
            if (!absent && (tool_ec || !std::filesystem::is_regular_file(manifest, tool_ec))) {
                report({{"event", "error"},
                        {"stage", "native_tool_manifest"},
                        {"system", tool_ec.value()}});
                return false;
            }
            if (!absent) {
                LanguagePortFactory* ports = (language_ && language_->ports)
                                                 ? language_->ports.get()
                                                 : tool_language_ports_.get();
                if (!ports) {
                    report({{"event", "error"}, {"stage", "native_tool_facet_unavailable"}});
                    return false;
                }
                for (auto sink = declarations.sinks.cbegin(); sink != declarations.sinks.cend();
                     ++sink)
                    if (!sink->installed_version.empty())
                        tool_options.channel_plugins.providers.try_emplace(
                            std::string(sink->provider),
                            ChannelProvider{sink->installed_version, sink->enabled,
                                            ChannelOrigin::builtin, sink->default_enabled});
                for (auto binding = declarations.external.cbegin();
                     binding != declarations.external.cend(); ++binding) {
                    auto* ids = &tool_options.channel_plugins.providers;
                    if (read_range::any(
                            external_factory_.kinds.begin(), external_factory_.kinds.end(),
                            [provider = std::string_view(binding->provider)](auto const* kind) {
                                return kind->provider == provider &&
                                       kind->module == "pal.channel.native_installed_provider";
                            }))
                        ids->try_emplace(binding->provider,
                                         ChannelProvider{binding->version, binding->enabled});
                }
                auto target = socket;
                lease::access::make_rw(service_routes_).assign([target] {
                    return target->task_destinations();
                });
                if (!tool_options.channel_plugins.providers.empty())
                    lease::access::make_rw(tool_options.channel_plugins.change)
                        .assign([target](std::string name, ToolPluginAction action,
                                         PluginChangeDone finish) {
                            target->change_provider(transfer::move(name), action,
                                                    transfer::move(finish));
                        });
                lease::access::make_rw(tool_options.publish_controls)
                    .assign([this, target](PluginCommands group, PluginPublishBarrier barrier) {
                        if (!host_ || !ticket_)
                            return PluginCommandReceipt{execution::GateCode::closed};
                        auto published = host_->publish_text_commands(
                            *ticket_, transfer::move(group), transfer::move(barrier));
                        // Startup passes the completed snapshot to the factory below. A live
                        // menu notification is a presentation effect after route commit.
                        if (published.code == execution::GateCode::ok && configuration_loop_) {
                            auto menu = host_->text_command_menu(*ticket_);
                            if (!menu || !target->refresh_menu(*transfer::move(menu)))
                                report({{"event", "channel_menu_refresh_refused"},
                                        {"routes_committed", true}});
                        }
                        return published;
                    });
                lease::access::make_rw(tool_options.resolve_action)
                    .assign([this](PluginActionQuery query) -> PluginActionResolution {
                        if (!host_ || !ticket_ || !resident_view_)
                            return execution::GateCode::closed;
                        auto view = resident_view_();
                        if (!view.serving || view.quiescing)
                            return execution::GateCode::closed;
                        auto result = host_->resolve_text_action(*ticket_, transfer::move(query));
                        if (auto* action = std::get_if<PluginActionDeclaration>(&result);
                            action && view.barriers.contains("memory_maintenance") &&
                            !action->allow_during_maintenance)
                            return execution::GateCode::busy;
                        return result;
                    });
                tool_options.preference_database.assign(
                    (std::filesystem::path(root_) / "pal.sqlite3").string());
                // Memory dependencies are proven by the committed mount, outside the
                // tool dependency graph. Never manufacture a sqlite_vec_l3 tool owner.
                if (plugins_.has_dreaming() && review_bound() &&
                    review_selection_->provider == "sqlite_vec_l3") {
                    auto registration = language_->review(review_selection_->provider);
                    if (registration && registration->plugin == "sqlite_vec_l3" &&
                        registration->module == "pal.plugins.l3.native_review_facade" &&
                        registration->version == "0.1.1" && registration->index_refresh) {
                        plugins_.bind_dreaming();
                        tool_options.control_reviews.emplace(
                            "dreaming",
                            ControlReviewBinding{
                                "memory_dreaming",
                                [port = callback_](std::string run, std::string source,
                                                   ControlReviewStart start, ControlTextJoin done) {
                                    return port->call<&CommonTextService::schedule_review>(
                                        transfer::move(run), transfer::move(source),
                                        transfer::move(start), transfer::move(done));
                                }});
                        tool_options.control_text.emplace(
                            "dreaming",
                            [this](ControlTextAccess input, ControlTextJoin joined) -> int {
                                if (!configuration_loop_ || !language_ || !language_->ports ||
                                    !review_bound() || (swap_busy() && !input.maintenance) ||
                                    review_selection_->provider != "sqlite_vec_l3" ||
                                    input.endpoints.empty() || input.endpoints.size() > 2)
                                    return UV_EBUSY;
                                auto port = language_->ports->create_text(input.token);
                                auto scope = "memory:dreaming:" + input.token;
                                std::vector<PluginTextGrant> grants{
                                    {scope, "memory_dreaming_merge", input.endpoints.front()},
                                    {scope, "memory_dreaming_review", input.endpoints.back()}};
                                return attach_text_exchange(
                                    configuration_loop_, input.reader, transfer::move(port),
                                    lease::access::make_rw(effects_), transfer::move(grants),
                                    [joined = transfer::move(joined)](TextExchangeJoin result) {
                                        if (result.code == TextExchangeCode::joined &&
                                            !result.cleanup && !result.disconnect &&
                                            result.outstanding.empty())
                                            return joined({});
                                        joined(ControlTextFault{
                                            "Text exchange failed (" +
                                            std::to_string(static_cast<int>(result.code)) + "," +
                                            std::to_string(result.system) + "," +
                                            std::to_string(result.cleanup) + "," +
                                            std::to_string(result.disconnect) +
                                            "). Submission may be unknown."});
                                    });
                            });
                        tool_options.control_captures.emplace(
                            "dreaming",
                            [this](std::optional<std::string> preferred, ControlTextDone done) {
                                return effects_.capture_text_endpoint(
                                    {transfer::move(preferred)},
                                    [done = transfer::move(done)](TextCaptureResult result) {
                                        if (auto* failure = std::get_if<Fault>(&result))
                                            return done(ControlTextFault{
                                                "Endpoint capture failed (" +
                                                std::to_string(static_cast<int>(failure->kind)) +
                                                ")."});
                                        if (auto* failure = std::get_if<DialogueFault>(&result))
                                            return done(ControlTextFault{
                                                "Endpoint observation failed (" +
                                                std::to_string(static_cast<int>(failure->code)) +
                                                ")."});
                                        auto receipt = std::get<m::HostTextEndpointReceipt>(
                                            transfer::move(result));
                                        if (receipt.code == m::HostCatalogCode::invalid)
                                            return done(ControlTextMissing{});
                                        if (receipt.code != m::HostCatalogCode::ok ||
                                            !receipt.endpoint)
                                            return done(ControlTextFault{
                                                "Model catalogue unavailable (" +
                                                std::to_string(static_cast<int>(receipt.code)) +
                                                ")."});
                                        done(ControlTextEndpoint{
                                            std::exchange(receipt.endpoint->binding, {}),
                                            std::exchange(receipt.endpoint->public_metadata, {})});
                                    });
                            });
                    }
                }
                auto mount = plugins_.prepare(&tool_options);
                if (!mount.owned_provider.empty()) {
                    struct EventSink final {
                        ServicePort::Route app;
                        lease::access::shared_access<LocalResidentTextChannel const> channel;
                        EventSink(decltype(app) owner, decltype(channel) target)
                            : app(transfer::move(owner)), channel(transfer::move(target)) {}
                        int invoke(port::Owner<TaskEventSource> source) noexcept {
                            return app->call<&CommonTextService::change_events>(
                                channel, transfer::move(source));
                        }
                    };
                    tool_options.task_events.plugin.assign(plugins_.task_owner());
                    lease::access::make_rw(tool_options.task_events.sink)
                        .assign(port::create<TaskEventSink, EventSink>(callback_, target));
                    if (!tool_options.task_events.sink) {
                        report({{"event", "error"}, {"stage", "native_event_sink_allocation"}});
                        return false;
                    }
                }
                auto scope = ports->create_tool_facet(root_, transfer::move(mount));
                if (!scope.facet || !scope.retirement) {
                    report({{"event", "error"}, {"stage", "native_tool_facet_open"}});
                    return false;
                }
                observe_language = true;
                lease::access::make_rw(events).assign(std::exchange(scope.events, {}));
                lease::access::make_rw(observations).assign(std::exchange(scope.observations, {}));
                lease::access::make_rw(tool_options.facet).assign(std::exchange(scope.facet, {}));
                if (installed) {
                    tool_options.native_tools.push_back(channel_observation::endpoint_declaration(
                        [target](std::string name) {
                            return target->channel_inventory(transfer::move(name));
                        },
                        root_));
                    tool_options.native_tools.push_back(
                        channel_send::declaration([target](channel::ActiveMessage message) {
                            return target->send_message(transfer::move(message));
                        }));
                    tool_options.native_tools.push_back(channel_send::attachment(target));
                    tool_options.native_tools.push_back(channel_management::declaration(target));
                    tool_options.native_tools.push_back(
                        channel_management::auth_declaration(target));
                    for (auto query :
                         {channel_observation::Query::state, channel_observation::Query::list})
                        tool_options.native_tools.push_back(channel_observation::declaration(
                            query, [target] { return target->channel_inventory(); }, root_));
                    tool_options.native_tools.push_back(memory_dreaming::declaration(
                        root_,
                        [port = callback_](std::string owner, ir::Json args, PluginControlDone done,
                                           PluginControlDone preview) {
                            return port->call<&CommonTextService::dreaming_control>(
                                transfer::move(owner), transfer::move(args), transfer::move(done),
                                transfer::move(preview));
                        },
                        [port = callback_](PluginControlReply result) {
                            port->call<&CommonTextService::report>(
                                Json{{"event", "dreaming_preview_finished"}, {"ok", result.ok}});
                        }));
                    tool_options.native_tools.push_back(memory_commit::declaration(
                        [port = callback_](std::string batch, CommitDone done) {
                            return port->call<&CommonTextService::commit_authorized>(
                                transfer::move(batch), transfer::move(done));
                        }));
                    tool_options.native_tools.push_back(
                        memory_history::declaration([port = callback_] {
                            return port->call<&CommonTextService::history_binding>();
                        }));
                    tool_options.native_tools.push_back(memory_observation::declaration(
                        [port = callback_] {
                            return port->call<&CommonTextService::inspect_memory>();
                        },
                        root_));
                    tool_options.native_tools.push_back(core_observation::declaration(
                        [port = callback_] { return port->call<&CommonTextService::observe>(); }));
                    tool_options.native_tools.push_back(
                        model_observation::declaration([port = callback_] {
                            return port->call<&CommonTextService::inspect_model>();
                        }));
                    for (auto query :
                         {plugin_observation::Query::list, plugin_observation::Query::inspect})
                        tool_options.native_tools.push_back(plugin_observation::declaration(
                            query,
                            [port = callback_] {
                                return port->call<&CommonTextService::inspect_plugins>();
                            },
                            root_));
                    package_jobs_.emplace(package_runtime::Ports{
                        [port = callback_](auto slot, auto jobs, auto active, auto done) {
                            return port->call<&CommonTextService::read_packages>(
                                transfer::move(slot), transfer::move(jobs), transfer::move(active),
                                transfer::move(done));
                        },
                        [port = callback_](auto slot, auto write, auto done) {
                            return port->call<&CommonTextService::write_job>(
                                transfer::move(slot), transfer::move(write), transfer::move(done));
                        },
                        ingress.cache_timer, ingress.cancel_cache_timer,
                        [port = callback_](auto failure) {
                            port->call<&CommonTextService::package_failure>(
                                transfer::move(failure));
                        },
                        [port = callback_] { port->call<&CommonTextService::package_idle>(); }});
                    tool_options.native_tools.push_back(package_observation::declaration(
                        [port = callback_](auto query, auto done) {
                            port->call<&CommonTextService::package_status>(transfer::move(query),
                                                                           transfer::move(done));
                        },
                        [port = callback_](auto stamp, auto scope) {
                            port->call<&CommonTextService::package_delivered>(
                                transfer::move(stamp), transfer::move(scope));
                        }));
                    if (!installed_->source_root.empty())
                        for (auto action : {package_operation::Action::prepare,
                                            package_operation::Action::install,
                                            package_operation::Action::uninstall})
                            tool_options.native_tools.push_back(package_operation::declaration(
                                action, [port = callback_, target](
                                            std::string turn, package_operation::Request request,
                                            package_runtime::Done done) {
                                    return port->call<&CommonTextService::start_package>(
                                        transfer::move(turn), transfer::move(request),
                                        transfer::move(done), target);
                                }));
                    tool_options.native_tools.push_back(plugin_rescan::declaration(
                        [port = callback_](ToolCallRequest req, NativeToolDone done) {
                            port->call<&CommonTextService::scan>(transfer::move(req),
                                                                 transfer::move(done));
                        }));
                }
                // Resolve on the owner loop for each invocation. The FF worker
                // receives an owning operation, never this or the mutable directory.
                lease::access::make_rw(tool_options.bind_recall).assign([this]() -> RecallBinding {
                    if (!review_bound() || swap_busy())
                        return {};
                    return {review_selection_->provider, review_provider_->make_recall()};
                });
                lease::access::make_rw(tool_options.bind_mutation)
                    .assign([this]() -> memory::mutation::Binding {
                        if (!review_bound() || swap_busy() || review_slot_.busy())
                            return {};
                        auto forget = [root = root_, provider = review_selection_->provider,
                                       generation = review_selection_->generation](
                                          std::string ref) -> memory::mutation::Tombstones {
                            namespace archive = memory::revision_archive;
                            using Evidence = memory::mutation::Evidence;
                            auto now = dialogue_timestamp();
                            if (!now)
                                return {Evidence::not_started, {}};
                            auto r = archive::run(
                                root, static_cast<unsigned>(archive::Operation::forget), generation,
                                transfer::move(ref), *transfer::move(now), provider);
                            if (r.stage == archive::Stage::complete &&
                                r.extent == archive::Extent::committed)
                                return {Evidence::returned, std::exchange(r.rows, {})};
                            return {r.extent == archive::Extent::committed ? Evidence::applied
                                    : r.extent == archive::Extent::unknown ? Evidence::unconfirmed
                                                                           : Evidence::not_started,
                                    {}};
                        };
                        return {root_, review_selection_->provider, review_selection_->generation,
                                review_provider_->make_mutation(), transfer::move(forget)};
                    });
                tool_options.snapshot_root.assign(
                    (std::filesystem::path(root_) / "data/result-snapshots").string());
                if (installed)
                    tool_options.native_tools.push_back(failure_observation::declaration(
                        [port = callback_] { return port->call<&CommonTextService::failures>(); },
                        tool_options.snapshot_root));
                lease::access::make_rw(tool_retirement_)
                    .assign(std::exchange(scope.retirement, {}));
            }
            auto created_tools =
                NativeToolExecutionHost::create(loop, transfer::move(tool_options));
            if (auto* err = std::get_if<ToolHostError>(&created_tools)) {
                report({{"event", "error"},
                        {"stage", "native_tool_host"},
                        {"code", static_cast<int>(err->code)},
                        {"diagnostic", err->diagnostic}});
                return false;
            }
            auto tool_host =
                std::get<std::unique_ptr<NativeToolExecutionHost>>(transfer::move(created_tools));
            if (tool_host->has_tools()) {
                lease::access::make_rw(review_port_).assign(tool_host->review_port());
                lease::access::make_rw(detached_modules_).assign(tool_host->detached_modules());
                lease::access::make_rw(memberships_).assign(tool_host->memberships());
                if (package_jobs_) {
                    package_binding_.emplace(package_activation::Ports{
                        tool_host->replacement(), memberships_,
                        [port = callback_](auto slot, auto kind, auto done) {
                            return port->call<&CommonTextService::package_scan>(
                                transfer::move(slot), kind, transfer::move(done));
                        },
                        [port = callback_](auto roster) {
                            port->call<&CommonTextService::package_catalogue>(
                                transfer::move(roster));
                        },
                        [port = callback_](auto error) {
                            port->call<&CommonTextService::package_failure>(transfer::move(error));
                        }});
                    removal_flow_.emplace(package_removal::Ports{
                        [port = callback_](auto slot, auto work, auto done) {
                            return port->call<&CommonTextService::removal_work>(
                                transfer::move(slot), transfer::move(work), transfer::move(done));
                        },
                        [port = callback_](auto request, auto id, auto done) {
                            return port->call<&CommonTextService::removal_change>(
                                transfer::move(request), transfer::move(id), transfer::move(done));
                        },
                        [port = callback_](auto job) {
                            port->call<&CommonTextService::package_release>(transfer::move(job));
                        },
                        [port = callback_](auto error) {
                            port->call<&CommonTextService::package_failure>(transfer::move(error));
                        }});
                    package_flow_.emplace(package_publication::Ports{
                        [port = callback_](auto slot, auto work, auto done) {
                            return port->call<&CommonTextService::package_work>(
                                transfer::move(slot), transfer::move(work), transfer::move(done));
                        },
                        [port = callback_](auto request, auto done) {
                            return port->call<&CommonTextService::package_change>(
                                transfer::move(request), transfer::move(done));
                        },
                        [port = callback_](auto job) {
                            port->call<&CommonTextService::package_release>(transfer::move(job));
                        },
                        [port = callback_](auto error) {
                            port->call<&CommonTextService::package_failure>(transfer::move(error));
                        }});
                }
                lease::access::make_rw(attach_plugin_).assign(tool_host->attacher());
                lease::access::make_rw(discover_plugins_).assign(tool_host->discoverer());
                socket->bind_plugin_control(tool_host->control_port());
                lease::access::make_rw(deadline_port_)
                    .assign(tool_host->bind_deadline([this](bool enabled) {
                        service_requested_ = enabled;
                        if (deadline_port_)
                            arm_service(enabled ? 1 : 0);
                    }));
                if (deadline_port_) {
                    lease::access::make_rw(schedule_service_).assign(ingress.cache_timer);
                    lease::access::make_rw(cancel_service_).assign(ingress.cancel_cache_timer);
                    if (!schedule_service_ || !cancel_service_)
                        return false;
                }
            }
            if (installed &&
                !effects_.bind_failure_observer([port = callback_](TurnFailureEvidence evidence) {
                    port->call<&CommonTextService::failed_turn>(transfer::move(evidence));
                })) {
                report({{"event", "error"}, {"stage", "failure_observer_binding"}});
                return false;
            }
            if (tool_host->has_tools() && !effects_.bind_tool_port(NativeToolExecutionHost::publish(
                                              transfer::move(tool_host)))) {
                report({{"event", "error"}, {"stage", "native_tool_bind"}});
                return false;
            }
        }
        // Native channel factories can operate without a language image.
        auto* observation_ports =
            (language_ && language_->ports) ? language_->ports.get() : tool_language_ports_.get();
        if (observe_language && observation_ports && observation_ports->observes()) {
            observation_id_ =
                effects_.subscribe_core_events(observation_ports->observation_port(root_));
            if (!observation_id_) {
                report({{"event", "error"}, {"stage", "observation_binding"}});
                return false;
            }
        }
        if (language_ && !language_->registrations.empty()) {
            auto menu = host_->text_command_menu(*ticket_);
            if (!menu) {
                report({{"event", "error"}, {"stage", "native_control_catalogue"}});
                return false;
            }
            lease::access::make_rw(external_factory_.port)
                .assign(make_registered_channel_factory(std::exchange(language_->registrations, {}),
                                                        lease::access::make_rw(*language_->ports),
                                                        *transfer::move(menu)));
            if (!external_factory_.port)
                return false;
        }
        configuration_loop_ = loop;
        loop_work_.emplace(loop);
        swap_lane_.emplace(loop);
        lease::access::make_rw(swap_background_)
            .assign(std::make_unique<swap_work::Background>(
                loop, root_, [this] { finish_deferred_close(); },
                [this](memory::l3_inventory::SwapWorkerFault fault) {
                    report({{"event", "memory_swap_worker_failed"},
                            {"stage", fault.stage},
                            {"system", fault.system},
                            {"sqlite", fault.sqlite},
                            {"cleanup", fault.cleanup},
                            {"extent", fault.extent},
                            {"physical", fault.physical},
                            {"launch_extent", fault.launch_extent},
                            {"work_error", fault.work_error},
                            {"diagnostic", transfer::move(fault).diagnostic}});
                }));
        if (!swap_background_->valid())
            return false;
        lease::access::make_rw(resident_view_).assign(ingress.view);
        LocalCacheReminderPort cache_port;
        if (cache_selected) {
            if (!ingress.cache_timer || !ingress.cancel_cache_timer)
                return false;
            lease::access::make_rw(cache_owner_)
                .assign(std::make_unique<cache_notice::Owner>(
                    ingress.cache_timer, ingress.cancel_cache_timer,
                    [this](std::function<void(std::optional<m::HostCacheConfigurationObservation>)>
                               done) { return cache_observe(transfer::move(done)); },
                    [this](channel::UserRoute route, CacheNoticeProjection value,
                           std::function<void(bool)> done) {
                        return effects_.cache_notice(transfer::move(route), transfer::move(value),
                                                     transfer::move(done));
                    },
                    [this](std::string diagnostic) {
                        report({{"event", "cache_reminder_diagnostic"},
                                {"diagnostic", transfer::move(diagnostic)}});
                    },
                    [this](m::PaidHeartbeat input, cache_paid::Owner::Done done) {
                        return cache_heartbeat(transfer::move(input), transfer::move(done));
                    },
                    [this](m::PaidHeartbeatCancel input, cache_paid::Owner::CancelDone done) {
                        return effects_.cancel_paid(transfer::move(input), transfer::move(done));
                    },
                    [this](m::budget::PaidHotCompact input, cache_paid::Owner::HotDone done) {
                        return cache_hot_compact(transfer::move(input), transfer::move(done));
                    },
                    [this](m::budget::PaidHotCompact input) {
                        return cache_hot_cancel(transfer::move(input));
                    },
                    [this](channel::UserRoute route, CacheHotResult result,
                           std::optional<CompactProposalDraft> proposal,
                           std::function<void(bool)> done) {
                        return effects_.cache_hot_result(
                            transfer::move(route), transfer::move(result), transfer::move(proposal),
                            transfer::move(done));
                    }));
            lease::access::make_rw(cache_port)
                .assign(LocalCacheReminderPort{
                    [this](bool idle, bool demand) { cache_tick(idle, demand); },
                    [this] { return cache_owner_ && cache_owner_->observing(); },
                    [this] { return cache_owner_ && cache_owner_->stopping(); },
                    [this] {
                        if (cache_owner_)
                            cache_owner_->activity();
                    },
                    [this](channel::UserRoute route, std::string turn, bool hot_capable) {
                        if (cache_owner_)
                            cache_owner_->settled(transfer::move(route), transfer::move(turn),
                                                  hot_capable);
                    },
                    [this](HumanInteractionSelection selection, channel::UserRoute route,
                           std::uint64_t scope, LocalCatalogueDone done) {
                        return cache_selection(transfer::move(selection), transfer::move(route),
                                               scope, transfer::move(done));
                    }});
        }
        using Generation = swap_work::GenerationBackground;
        lease::access::make_rw(generation_background_)
            .assign(std::make_unique<Generation>(
                loop, root_,
                Generation::Control{
                    .claim = ingress.claim_memory,
                    .release = ingress.release_memory,
                    .ready =
                        [this] {
                            return !side_active_ && !review_slot_.busy() && !continuation_ &&
                                   !configuration_done_ &&
                                   (!cache_owner_ || !cache_owner_->observing()) &&
                                   resident_view_ && resident_view_().serving &&
                                   !resident_view_().quiescing;
                        },
                    .closing = [this] { return !resident_view_ || resident_view_().quiescing; }},
                Generation::Publication{
                    .deliver_notice =
                        [this](channel::UserRoute route,
                               swap_work::GenerationBackground::Notice done) {
                            return effects_.maintenance_notice(transfer::move(route),
                                                               transfer::move(done));
                        },
                    .mount =
                        [this](Generation::Published value) {
                            return mount_generation(transfer::move(value));
                        },
                    .final =
                        [this](std::string id, std::optional<memory::swap_generation::Result> value,
                               bool mounted, bool released, bool skip) {
                            generation_final(transfer::move(id), transfer::move(value), mounted,
                                             released, skip);
                        },
                },
                Generation::Lifecycle{.idle = [this] { finish_deferred_close(); },
                                      .fatal =
                                          [this] {
                                              if (stop_)
                                                  stop_();
                                          },
                                      .observe_sleep =
                                          [this](std::string component, bool sleeping) {
                                              effects_.fire_core_event(
                                                  "memory.sleep",
                                                  {{"subsystem", "memory"},
                                                   {"component", transfer::move(component)},
                                                   {"sleeping", sleeping}});
                                          }}));
        if (!generation_background_->valid())
            return false;
        channel_directory_.emplace();
        if (!socket->start(loop, root_, transfer::move(declarations),
                           lease::access::make_rw(*channel_directory_), transfer::move(ingress),
                           control_ports(), std::exchange(external_factory_, {}),
                           transfer::move(cache_port))) {
            report({{"event", "error"},
                    {"stage", socket->report().configuration_failure
                                  ? "common_configuration_socket_start"
                                  : "common_socket_start"}});
            return false;
        }
        socket->bind_observations(transfer::move(background), [port = callback_] {
            return port->call<&CommonTextService::peek_package>();
        });
        if (observations) {
            if (int rc = socket->bind_tool_observations(transfer::move(observations))) {
                report({{"event", "error"}, {"stage", "tool_observation_source"}, {"system", rc}});
                return false;
            }
        }
        if (events) {
            if (int rc = socket->change_events(transfer::move(events))) {
                report(
                    {{"event", "error"}, {"stage", "native_event_source_start"}, {"system", rc}});
                return false;
            }
            plugins_.task_published(true);
        }
        if (service_requested_ && !arm_service(1))
            return false;
        if (!report({{"event", "ready"},
                     {"restored", ready.restored.restored},
                     {"checkpoint", ready.restored.sequence},
                     {"endpoint", ready.selection.setting.view->active.value_or("")},
                     {"effort", ready.selection.setting.view->effort},
                     {"common_resident", true},
                     {"review_provider_bound", review_bound()},
                     {"configured_channel", mount_mode_ == channel::LocalMountMode::configured},
                     {"channel_endpoint", transfer::move(channel_id)},
                     {"channel_endpoints", transfer::move(channel_ids)},
                     {"passive_channel_endpoints", transfer::move(sink_ids)},
                     {"unmounted_channels", unmounted}}))
            return false;
        start_cold_recovery(transfer::move(recovery_scan), transfer::move(recovery_facet),
                            transfer::move(generation_recovery_facet),
                            transfer::move(recovery_target_refusal));
        return true;
    }
    Enqueue commit_authorized(std::string batch, CommitDone done) noexcept {
        if (!loop_work_ || !host_ || !ticket_ || review_slot_.busy() || swap_busy() || !done)
            return Enqueue::full;
        if (review_provider_ && !review_bound())
            return Enqueue::closed;
        auto provider =
            review_bound() ? review_provider_->make() : port::Owner<ReviewProviderOperation>{};
        if (review_provider_ && !provider)
            return Enqueue::full;
        auto source =
            provider && language_ ? plugins_.review_source(language_->ports.get(), root_) : nullptr;
        return run_authorized_commit(
            loop_work_->port(), review_receipt_, root_, transfer::move(batch),
            transfer::move(provider), transfer::move(source),
            [this, done = transfer::move(done)](CommitReply reply) {
                done(transfer::move(reply));
                if (effect_close_deferred_) {
                    auto receipt = std::exchange(effect_close_deferred_, {});
                    join_host(*transfer::move(receipt));
                }
            });
    }
    Enqueue review(ReviewRequest request, channel::UserRoute route, LocalReviewDone done) noexcept {
        if (!loop_work_ || !host_ || !ticket_ || review_slot_.busy() || swap_busy() || !done)
            return Enqueue::full;
        if (review_provider_ && !review_bound())
            return Enqueue::closed;
        auto provider = !request.stage && review_bound() ? review_provider_->make()
                                                         : port::Owner<ReviewProviderOperation>{};
        if (!request.stage && review_provider_ && !provider)
            return Enqueue::full;
        auto source =
            provider && language_ && request.action &&
                    (request.action->decision == "submit" || request.action->decision == "retry")
                ? plugins_.review_source(language_->ports.get(), root_)
                : nullptr;
        return run_memory_review(loop_work_->port(), review_receipt_, root_,
                                 transfer::move(request), transfer::move(route),
                                 transfer::move(provider), transfer::move(source),
                                 [this, done = transfer::move(done)](ReviewResponse response) {
                                     done(transfer::move(response));
                                     if (effect_close_deferred_) {
                                         auto receipt = std::exchange(effect_close_deferred_, {});
                                         join_host(*transfer::move(receipt));
                                     }
                                 });
    }
    void join_host(LocalResidentChannelReport receipt) noexcept {
        // The scoped provider and configuration effects may still own the
        // root (and the physical language image) after a lost reply route.
        // Do not release either until the exact FF/owner receipt.
        if (review_slot_.busy() || configuration_done_ || configuration_wait_ || swap_busy() ||
            (package_jobs_ && package_jobs_->busy())) {
            effect_close_deferred_.emplace(transfer::move(receipt));
            if (swap_background_)
                swap_background_->stop();
            if (generation_background_)
                generation_background_->stop();
            return;
        }
        lease::access::make_rw(channel_close).assign(transfer::move(receipt));
        // The adapter has joined its handles and destroyed its bare writer.
        // Re-observe the stable owner; an unresolved generation is not a
        // successful drain even if the physical listener is gone.
        if (channel_directory_) {
            {
                auto access = lease::access::make_ro(std::as_const(*channel_directory_));
                auto directory = access->list(false);
                remaining_hubs = directory.rows.size();
                channel_directory_closed = directory.code == channel::HubCode::ok &&
                                           directory.rows.empty() && !directory.recovery;
            }
            channel_directory_.reset();
        }
        for (auto watch = configuration_watches_.begin(); watch != configuration_watches_.end();
             ++watch) {
            if (!*watch)
                continue;
            if (auto status = uv_poll_stop(&(*watch)->handle))
                signal_cleanup = status;
            uv_close(interop::uv_handle(&(*watch)->handle), nullptr);
        }
        loop_work_.reset();
        swap_lane_.reset();
        configuration_loop_ = nullptr;
        bool review_retired = !review_retirement_failed_ && !pending_review_mount_;
        if (review_retired) {
            for (auto mount = detached_review_mounts_.cbegin();
                 mount != detached_review_mounts_.cend(); ++mount)
                if (!retire_review_mount(mount->provider, mount->membership)) {
                    review_retired = false;
                    break;
                }
        }
        if (review_retired && review_mount_ && review_selection_)
            review_retired = retire_review_mount(review_selection_->provider, *review_mount_);
        if (review_directory_) {
            auto directory = review_directory_->read();
            review_retired = review_retired && directory.code == memory::ModuleCode::ok &&
                             directory.rows.empty();
        }
        if (review_retired) {
            detached_review_mounts_.clear();
            review_provider_.reset();
            review_selection_.reset();
            review_mount_.reset();
            review_directory_.reset();
        }
        // The channel factory no longer owns or finalizes the language
        // image. Only this common owner observes both exact joins.
        external_factory_.port.reset();
        effects_.unsubscribe_core_events(observation_id_);
        bool tool_retired = true;
        if (tool_retirement_) {
            tool_retired = tool_retirement_->close();
            if (tool_retired)
                tool_retirement_.reset();
        }
        if (language_ && language_->ports) {
            language_retired = language_->ports->retire(channel_close.cleanup_complete &&
                                                        channel_directory_closed &&
                                                        review_retired && tool_retired);
            if (language_retired)
                language_->ports.reset();
        } else if (tool_language_ports_) {
            language_retired = tool_language_ports_->retire(tool_retired);
            if (language_retired)
                tool_language_ports_.reset();
        } else {
            language_retired = tool_retired;
        }
        if (host_) {
            if (ticket_ && !host_->join_text_graph(
                               *ticket_, std::exchange(dialogue_, DialogueClose{true, {}}))) {
                lease::access::make_rw(host_close)
                    .assign(
                        decltype(host_close){false, {false, DialogueFault{DialogueCode::stale}}});
            } else
                lease::access::make_rw(host_close).assign(host_->close());
            host_.reset();
        }
        cache_owner_.reset();
        // Keep signals owned through startup rollback and the last child join.
        for (std::size_t i = 0; i < signals_.size(); ++i)
            if (signal_initialized_[i]) {
                if (auto code = uv_signal_stop(&signals_[i]); code)
                    signal_cleanup = code;
                uv_close(interop::uv_handle(&signals_[i]), nullptr);
                signal_initialized_[i] = false;
            }
        joined = true;
    }
    void shutdown() noexcept {
        if (package_jobs_)
            package_jobs_->stop();
        // A replacement may owe cleanup or restoration on the live host.
        // Do not retire its callback handles before the terminal receipt.
        if ((package_flow_ && package_flow_->busy()) || (removal_flow_ && removal_flow_->busy())) {
            package_shutdown_pending_ = true;
            return;
        }
        shutdown_after_package();
    }
    void shutdown_after_package() noexcept {
        package_binding_.reset();
        arm_service(0);
        lease::access::make_rw(detached_modules_).assign(decltype(detached_modules_){});
        lease::access::make_rw(memberships_).assign(decltype(memberships_){});
        lease::access::make_rw(attach_plugin_).assign(decltype(attach_plugin_){});
        lease::access::make_rw(discover_plugins_).assign(decltype(discover_plugins_){});
        lease::access::make_rw(deadline_port_).assign(decltype(deadline_port_){});
        lease::access::make_rw(service_routes_).assign(decltype(service_routes_){});
        if (swap_background_)
            swap_background_->stop();
        if (generation_background_)
            generation_background_->stop();
        lease::access::make_rw(stop_).assign(decltype(stop_){});
        if (attached_) {
            if (cache_owner_) {
                cache_owner_->stop();
                cache_stop_wait_ = true;
                cache_tick(false, false);
            } else
                effects_.quiesce([this] { finish_effect_shutdown(); });
            return;
        }
        join_host({});
    }
    void finish_effect_shutdown() noexcept {
        if (attached_) {
            auto detached = effects_.detach_sink();
            lease::access::make_rw(dialogue_).assign(std::exchange(detached.dialogue, {}));
            if (detached.unresolved_control)
                unresolved_control.emplace(*detached.unresolved_control);
            else
                unresolved_control.reset();
            lease::access::make_rw(retired_sink_).assign(std::exchange(detached.sink, {}));
            attached_ = false;
            if (retired_sink_) {
                // Use the same command lineage as startup through the physical join.
                (*shutdown_port_)->begin_shutdown([this](LocalResidentChannelReport receipt) {
                    join_host(transfer::move(receipt));
                });
                return;
            }
        }
        join_host({});
    }
};
}
ResidentBootstrapCode run_common_resident(std::string root, std::optional<std::string> deployment,
                                          DiagnosticSink output, channel::LocalMountMode mode,
                                          ResidentProviders providers, bool enable_tools) {
    if (!output)
        return ResidentBootstrapCode::output_failed;
    const bool configured = mode == channel::LocalMountMode::configured;
    if (auto const* factory = std::get_if<ExternalChannelFactory>(&providers)) {
        if (!factory->kinds.empty() && (!factory->port || !configured))
            return output({{"event", "error"}, {"stage", "external_channel_factory"}})
                       ? ResidentBootstrapCode::startup_failed
                       : ResidentBootstrapCode::output_failed;
    } else {
        if (!configured)
            return ResidentBootstrapCode::startup_failed;
        if (auto const* language = std::get_if<LanguageComposition>(&providers);
            language && !language->ports)
            return ResidentBootstrapCode::startup_failed;
    }
    CommonTextTrace trace;
    CommonTextService service(transfer::move(root), transfer::move(deployment),
                              transfer::move(output), mode, transfer::move(providers),
                              enable_tools);
    auto endpoint = service.endpoint();
    auto created = Resident::create(
        {64, 128, 2},
        {endpoint.bind_effects(), trace.bind_observer(), {}, endpoint.bind_service()});
    if (auto* failure = std::get_if<ResidentCreateFailure>(&created)) {
        service.report({{"event", "error"},
                        {"stage", "common_resident_start"},
                        {"code", static_cast<int>(failure->code)},
                        {"system", failure->system}});
        return ResidentBootstrapCode::startup_failed;
    }
    auto resident = std::get<std::unique_ptr<Resident>>(transfer::move(created));
    trace.wait();
    auto drained = resident->stop_and_join();
    if (!service.joined || !drained.clean || !service.channel_close.closed ||
        !service.channel_directory_closed || !service.language_retired ||
        !service.cache_owner_clean || !service.host_close.controls_closed ||
        !service.host_close.dialogue.closed || service.signal_cleanup ||
        !service.host_close.lease.ok() || !service.host_close.memory_inspection.ok() ||
        service.host_close.configuration_directory || service.unresolved_control) {
        // Report the operation's recorded extent without serializing provider text or credentials.
        auto unresolved = Json::array();
        for (auto fault = drained.unresolved.cbegin(); fault != drained.unresolved.cend();
             ++fault) {
            const char* extent = fault->extent == Extent::not_applied ? "not_applied"
                                 : fault->extent == Extent::applied   ? "applied"
                                                                      : "uncertain";
            unresolved.push_back({{"kind", static_cast<int>(fault->kind)}, {"extent", extent}});
        }
        service.report(
            {{"event", "error"},
             {"stage", "common_resident_close"},
             {"drain_clean", drained.clean},
             {"unresolved_effects", transfer::move(unresolved)},
             {"channel_closed", service.channel_close.closed},
             {"listener_failed", service.channel_close.listener_failed},
             {"channel_cleanup_complete", service.channel_close.cleanup_complete},
             {"channel_directory_closed", service.channel_directory_closed},
             {"language_retired", service.language_retired},
             {"cache_owner_clean", service.cache_owner_clean},
             {"remaining_hubs", service.remaining_hubs},
             {"configuration_closed", service.channel_close.configuration_closed},
             {"configuration_failure", service.channel_close.configuration_failure},
             {"signal_cleanup", service.signal_cleanup},
             {"unresolved_control", service.unresolved_control
                                        ? Json(static_cast<int>(*service.unresolved_control))
                                        : Json(nullptr)}});
        return ResidentBootstrapCode::close_failed;
    }
    return service.report(
               {{"event", "closed"},
                {"common_resident", true},
                {"offered", service.channel_close.offered},
                {"outbox_accepted", service.channel_close.outbox_accepted},
                {"delivered", service.channel_close.delivered},
                {"delivery_failed", service.channel_close.delivery_failed},
                {"observation_completed", service.channel_close.observation_completed},
                {"observation_failed", service.channel_close.observation_failed},
                {"echo_accepted", service.channel_close.echo_accepted},
                {"echo_refused", service.channel_close.echo_refused},
                {"echo_duplicates", service.channel_close.echo_duplicates},
                {"preview_accepted", service.channel_close.preview_accepted},
                {"preview_delivered", service.channel_close.preview_delivered},
                {"preview_failed", service.channel_close.preview_failed},
                {"preview_refused", service.channel_close.preview_refused},
                {"configuration_closed", service.channel_close.configuration_closed},
                {"configuration_accepted", service.channel_close.configuration_accepted},
                {"configuration_delivered", service.channel_close.configuration_delivered},
                {"configuration_failed", service.channel_close.configuration_failed},
                {"route_writes", service.channel_close.route_writes},
                {"route_committed", service.channel_close.route_committed},
                {"route_write_failed", service.channel_close.route_write_failed},
                {"proposal_stage_failed", service.channel_close.proposal_stage_failed},
                {"proposal_stage_retried", service.channel_close.proposal_stage_retried}})
               ? ResidentBootstrapCode::clean
               : ResidentBootstrapCode::output_failed;
}
}
