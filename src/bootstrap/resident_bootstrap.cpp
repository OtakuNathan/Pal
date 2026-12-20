#include "resident_bootstrap.hpp"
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
#include "cache_reminder_owner.hpp"
#include <filesystem>
#include <set>
#include "../history/l3_directory.hpp"
#include "local_resident_text.hpp"
#include "memory_review_control.hpp"
#include "memory_swap_background.hpp"
#include "memory_swap_generation_background.hpp"
#include "receipt_watch.hpp"
#include <atomic>
#include <csignal>
#include <uv.h>

namespace pal::native_v1::bootstrap {
using namespace presentation;
namespace m = model;
namespace {
// Cold startup joins only existing physical receipt tickets. There is no
// stdin/socket consumer, normal-turn reducer, or second model dispatcher.
class ColdDialogueJoiner final : public DialogueJoiner {
    uv_loop_t loop_{};
    const bool ready_ = uv_loop_init(&loop_) == 0;

  public:
    ColdDialogueJoiner() = default;
    ColdDialogueJoiner(ColdDialogueJoiner const&) = delete;
    ~ColdDialogueJoiner() {
        if (ready_ && uv_loop_close(&loop_))
            std::terminate();
    }
    int wait_identity(int fd) override {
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
        std::optional<swap_work::Receipt> joined;
        // A cold synchronous join scope, not a second resident consumer.
        // The FF result callback runs on this loop before the cell retires.
        if (swap_work::submit(loop_, std::move(command), [&joined](swap_work::Receipt result) {
                joined.emplace(std::move(result));
            }) != Enqueue::queued)
            return {};
        while (!joined)
            if (!uv_run(&loop_, UV_RUN_ONCE) && !joined)
                std::terminate();
        return joined;
    }
    std::optional<DialogueStep> finish(DialogueOwner& owner, DialogueStep step) override {
        if (!ready_)
            return {};
        while (auto* wait = std::get_if<DialogueWait>(&step)) {
            if (wait->delta || wait_identity(wait->fd))
                return {};
            step = owner.advance(wait->ticket);
        }
        return step;
    }
};
class CommonTextTrace final : public Observer {
    std::atomic<bool> done_{false};

  public:
    void observe(Trace const&) noexcept override {}
    void stopped() noexcept override {
        done_.store(true, std::memory_order_release);
        done_.notify_all();
    }
    void wait() noexcept {
        done_.wait(false, std::memory_order_acquire);
    }
};
class CommonTextService final : public LoopService {
    // One service write lineage. Facet callbacks borrow the same stable
    // loop-local port until their shutdown continuations have joined.
    struct ServicePort {
        mutable lease::access::exclusive_access<CommonTextService> owner;
        Enqueue schedule(std::string run, std::string source, ControlReviewStart start,
                         ControlTextJoin done) const {
            return owner->schedule_review(std::move(run), std::move(source), std::move(start),
                                          std::move(done));
        }
        void reviewed(std::uint64_t ticket, std::string run,
                      swap_work::GenerationBackground::ReviewReply reply) const {
            if (owner->generation_background_->reviewed(ticket, std::move(reply)) !=
                Enqueue::queued)
                owner->report({{"event", "memory_review_stale_reply"}, {"run", run}});
        }
        void finish(std::string run, ControlTextJoin done,
                    swap_work::GenerationBackground::ReviewResult result) const {
            owner->review_finished(std::move(run), std::move(done), std::move(result));
        }
        void package_delivered(package_completion::Stamp receipt, std::string scope) const {
            if (owner->package_jobs_)
                owner->package_jobs_->delivered(std::move(receipt), std::move(scope));
        }
        Enqueue submit_package(config::packages::job::Launch launch, std::stop_token stop,
                               plugin_inventory_work::PrepareDone done) const {
            if (!owner->package_flow_ || !owner->host_ ||
                !owner->host_->physical_admission_current() || !owner->installed_)
                return Enqueue::closed;
            if (std::holds_alternative<config::packages::job::Uninstall>(launch.operation)) {
                if (!owner->removal_flow_)
                    return Enqueue::closed;
                return owner->removal_flow_->start(
                    {owner->root_,
                     {owner->installed_->python, owner->installed_->source_root},
                     std::move(launch)},
                    stop, std::move(done));
            }
            return owner->package_flow_->start(
                {owner->root_,
                 {owner->installed_->python, owner->installed_->source_root},
                 std::move(launch)},
                stop, std::move(done));
        }
        Enqueue removal_work(plugin_inventory_work::Port<package_removal::Work::Result> slot,
                             package_removal::Work work,
                             std::function<void(package_removal::Joined)> done) const {
            if (!owner->configuration_loop_)
                return Enqueue::closed;
            return package_removal::submit(*owner->configuration_loop_, std::move(slot),
                                           std::move(work), std::move(done));
        }
        Enqueue removal_change(config::packages::removal::Ticket request, std::string id,
                               package_removal::Done done) const {
            if (!owner->package_binding_ || owner->scan_attempt_ || !owner->host_ ||
                !owner->host_->physical_admission_current())
                return Enqueue::closed;
            return owner->package_binding_->remove(std::move(request), std::move(id),
                                                   std::move(done));
        }
        Enqueue package_work(plugin_inventory_work::Port<package_publication::Work::Result> slot,
                             package_publication::Work work,
                             std::function<void(package_publication::Joined)> done) const {
            if (!owner->configuration_loop_)
                return Enqueue::closed;
            return package_publication::submit(*owner->configuration_loop_, std::move(slot),
                                               std::move(work), std::move(done));
        }
        Enqueue package_scan(plugin_inventory_work::Port<package_activation::Scan::Result> slot,
                             config::packages::Kind kind, package_activation::Scanned done) const {
            if (!owner->configuration_loop_)
                return Enqueue::closed;
            return package_activation::submit(*owner->configuration_loop_, std::move(slot),
                                              {owner->root_, kind}, std::move(done));
        }
        Enqueue package_change(package_publication::Change request,
                               package_publication::ChangedDone done) const {
            if (!owner->package_binding_ || owner->scan_attempt_ || !owner->host_ ||
                !owner->host_->physical_admission_current())
                return Enqueue::closed;
            return owner->package_binding_->change(std::move(request), std::move(done));
        }
        void package_release(std::string job) const {
            if (owner->package_binding_)
                owner->package_binding_->release(std::move(job));
        }
        void package_catalogue(config::plugins::Roster roster) const {
            owner->scan_catalogue_.published = std::move(roster);
            owner->scan_catalogue_.status = "ok";
            owner->scan_catalogue_.errors = ir::Json::array();
        }
        Enqueue
        start_package(std::string turn, package_operation::Request request,
                      package_runtime::Done done,
                      lease::access::shared_access<LocalResidentTextChannel const> channel) const {
            if (!owner->package_jobs_ || !owner->host_ ||
                !owner->host_->physical_admission_current())
                return Enqueue::closed;
            auto route = owner->effects_.invocation_route(turn);
            package_runtime::Notify notify;
            if (route && owner->resident_view_) {
                auto publish =
                    owner->package_jobs_->notifier({std::move(turn), std::move(*route)},
                                                   [channel] { channel->wake_observations(); });
                // Shutdown timer receipts can finish the job before LoopService::shutdown.
                // No subsequent admission can consume a notice after the stop latch.
                if (publish)
                    notify = [view = owner->resident_view_,
                              publish = std::move(publish)](config::packages::job::Notify notice)
                        -> std::optional<config::packages::Failure> {
                        if (view().quiescing)
                            return config::packages::Failure{
                                "Package completion delivery is stopping"};
                        return publish(std::move(notice));
                    };
            }
            std::stop_source stop;
            auto execute = [port = owner->callback_,
                            token = stop.get_token()](config::packages::job::Launch launch,
                                                      plugin_inventory_work::PrepareDone finish) {
                return port->submit_package(std::move(launch), token, std::move(finish));
            };
            return owner->package_jobs_->start({std::move(request.operation), request.wait,
                                                std::move(execute), std::move(notify),
                                                [stop]() mutable { stop.request_stop(); }},
                                               std::move(done));
        }
        void package_status(package_observation::Query query, package_runtime::Done done) const {
            if (!owner->package_jobs_)
                return done(config::packages::Failure{"package service unavailable"});
            owner->package_jobs_->inspect(std::move(query.jobs), query.wait, std::move(done));
        }
        Enqueue read_packages(plugin_inventory_work::Port<config::packages::Outcome> slot,
                              config::packages::Jobs jobs, std::optional<std::string> active,
                              package_runtime::Done done) const {
            auto root = owner->root_;
            if (!owner->configuration_loop_)
                return Enqueue::closed;
            return plugin_inventory_work::submit_read(*owner->configuration_loop_, std::move(slot),
                                                      std::move(root), std::move(jobs),
                                                      std::move(active), std::move(done));
        }
        Enqueue write_job(plugin_inventory_work::Port<config::packages::job::Stored> slot,
                          config::packages::job::Write write,
                          plugin_inventory_work::WriteDone done) const {
            auto root = owner->root_;
            if (!owner->configuration_loop_ || !owner->host_ ||
                !owner->host_->physical_admission_current())
                return Enqueue::closed;
            return plugin_inventory_work::submit_write(*owner->configuration_loop_, std::move(slot),
                                                       std::move(root), std::move(write),
                                                       std::move(done));
        }
        void package_idle() const {
            if (std::exchange(owner->package_shutdown_pending_, false))
                return owner->shutdown_after_package();
            owner->finish_deferred_close();
        }
        void package_failure(config::packages::Failure failure) const {
            owner->report({{"event", "package_runtime_failed"},
                           {"reason", std::move(failure.diagnostic)},
                           {"system", failure.system}});
        }
        void scan(ToolCallRequest req, NativeToolDone done) const {
            owner->scan(std::move(req), std::move(done));
        }
        void inspected(InstalledRegistryObservation value) const {
            auto ticket = *owner->ticket_;
            auto reply = owner->host_->finish_text_plugin_inspection(ticket, std::move(value));
            owner->finish_configuration(std::move(reply));
        }
        void scanned(InstalledRegistryObservation value) const {
            owner->scanned(std::move(value));
        }
        void attached(plugin_rescan::batch::Step step, ToolPluginReceipt receipt) const {
            auto joined = owner->scan_attempt_->settled(
                std::move(step), receipt.ok && receipt.attached,
                "Plugin attachment failed; inspect the plugin lifecycle.");
            owner->advance_scan(std::move(joined));
        }
        std::optional<plugin_observation::Snapshot> plugins() const {
            if (!owner->ticket_ || !owner->host_ || !owner->memberships_)
                return {};
            auto declarations = owner->scan_catalogue_.published
                                    ? owner->scan_catalogue_.published
                                    : owner->host_->plugin_declarations(*owner->ticket_);
            if (!declarations)
                return {};
            auto live = owner->memberships_();
            if (owner->cache_owner_)
                live.try_emplace("cache_reminder",
                                 PluginMembership{true, true, false, false, 0, {}, {}, false});
            auto append = [&](std::string provider, memory::ModuleReceipt mount) {
                if (!owner->exact_review_mount(provider, mount))
                    return;
                auto lineage = std::ranges::find(owner->review_lineages_, provider,
                                                 &ReviewProviderRegistration::provider);
                if (lineage == owner->review_lineages_.end())
                    return;
                auto decl = std::ranges::find_if(declarations->rows, [&](auto const& row) {
                    return row.manifest.id == lineage->plugin &&
                           row.manifest.version == lineage->version;
                });
                if (decl != declarations->rows.end())
                    live.try_emplace(
                        lineage->plugin,
                        PluginMembership{
                            decl->enabled, true, false, false, mount.ticket, {}, {}, false});
            };
            if (owner->review_bound())
                append(owner->review_selection_->provider, *owner->review_mount_);
            for (auto const& mount : owner->detached_review_mounts_)
                append(mount.provider, mount.membership);
            return plugin_observation::Snapshot{std::move(*declarations), std::move(live),
                                                owner->scan_catalogue_.status,
                                                owner->scan_catalogue_.errors};
        }
        std::optional<memory_history::Binding> history_binding() const {
            if (!owner->review_bound() || owner->swap_busy())
                return {};
            auto const& selected = *owner->review_selection_;
            if (selected.provider != "sqlite_vec_l3")
                return {};
            return memory_history::Binding{selected.root, selected.provider, selected.generation,
                                           owner->review_provider_->archive_tokenizer()};
        }
        std::optional<memory_observation::Snapshot> inspect_memory() const {
            auto observed = owner->effects_.status();
            auto* status = std::get_if<DialogueStatus>(&observed);
            if (!status || owner->swap_busy() || owner->review_retirement_failed_)
                return {};
            memory_observation::Snapshot view;
            view.turns = status->l1_count;
            if (owner->review_selection_) {
                if (!owner->review_bound())
                    return {};
                auto const& selected = *owner->review_selection_;
                view.active = selected.provider;
                view.generation = selected.generation;
                view.embedding.embedding_ollama_model_name = selected.embedding.model;
                view.embedding.embedding_model_revision = selected.embedding.revision;
                view.embedding.embedding_text_processing_version = selected.embedding.processing;
                view.embedding.embedding_ollama_local_base_url = selected.embedding.local_url;
                view.embedding.embedding_ollama_remote_base_urls = selected.embedding.remote_urls;
                view.read_only = !owner->review_provider_->make_mutation();
                view.mounted.push_back(view.active);
            }
            for (auto const& mount : owner->detached_review_mounts_) {
                if (!owner->exact_review_mount(mount.provider, mount.membership))
                    return {};
                view.mounted.push_back(mount.provider);
            }
            std::ranges::sort(view.mounted);
            return view;
        }
        std::variant<ModelObservation, DialogueFault> inspect_model() const {
            return owner->effects_.inspect_model();
        }
        failure_observation::Window failures() const {
            return owner->failure_reports_.recent();
        }
        void failed_turn(TurnFailureEvidence evidence) const {
            if (!owner->failure_reports_.record(std::move(evidence))) {
                owner->report({{"event", "failure_report_identity_unavailable"}});
                return;
            }
            auto window = owner->failure_reports_.recent();
            auto const& report = window.reports.back();
            ir::Json event{{"failure_id", report.at("report_id")}};
            for (auto key : {"subsystem", "component", "failure_kind", "severity", "related_ids"})
                event[key] = report.at(key);
            owner->effects_.fire_core_event("failure.started", event);
            event["status"] = report.at("verification_status");
            owner->effects_.fire_core_event("failure.finished", std::move(event));
        }
        ObservationClaim peek_package() const {
            if (!owner->package_jobs_)
                return {};
            auto stamp = owner->package_jobs_->next_notice();
            if (!stamp)
                return {};
            return [port = owner->callback_,
                    key = std::move(*stamp)]() -> std::optional<ObservationOpening> {
                auto record = port->owner->package_jobs_->claim_notice(key);
                if (!record || record->message.parts.size() != 1)
                    return {};
                auto* text = std::get_if<ir::Text>(&record->message.parts.front());
                if (!text)
                    return {};
                return ObservationOpening{"package:" + key.job + ":completed",
                                          std::move(text->text), std::move(record->origin.route)};
            };
        }
        std::optional<core_observation::Snapshot> observe() const {
            if (!owner->resident_view_)
                return {};
            auto observed = owner->effects_.status();
            if (!std::holds_alternative<DialogueStatus>(observed))
                return {};
            core_observation::Snapshot value{
                owner->resident_view_(), {}, std::get<DialogueStatus>(std::move(observed))};
            if (owner->detached_modules_)
                value.detached = owner->detached_modules_();
            return value;
        }
        int change(lease::access::shared_access<LocalResidentTextChannel const> channel,
                   std::unique_ptr<TaskEventSource> source) const noexcept {
            if (owner->review_active_)
                return UV_EBUSY;
            bool attached = bool(source);
            int rc = channel->change_events(std::move(source));
            if (!rc)
                owner->bunshin_declared_ = attached;
            return rc;
        }
    };
    failure_observation::Owner failure_reports_;
    DialogueTextEffects effects_;
    ServicePort service_port_{lease::access::make_rw(*this)};
    lease::access::shared_access<ServicePort const> callback_ =
        lease::access::make_ro(std::as_const(service_port_));
    DiagnosticSink output_;
    std::uint64_t observation_id_{};
    std::string root_;
    std::optional<std::string> deployment_;
    channel::LocalMountMode mount_mode_;
    ExternalChannelFactory external_factory_;
    std::optional<LanguageComposition> language_;
    std::optional<InstalledComposition> installed_;
    std::unique_ptr<LanguagePortFactory> tool_language_ports_;
    std::unique_ptr<ToolFacetRetirement> tool_retirement_;
    bool enable_tools_ = false;
    std::vector<ReviewProviderRegistration> review_lineages_;
    std::unique_ptr<ReviewProviderFactory> review_provider_;
    std::optional<ReviewProviderSelection> review_selection_;
    std::optional<memory::ResidentL3Directory> review_directory_;
    std::optional<memory::ModuleReceipt> review_mount_;
    std::uint64_t next_review_payload_ = 1;
    struct DetachedReviewMount {
        std::string provider;
        memory::ModuleReceipt membership;
        std::unique_ptr<ReviewProviderFactory> factory;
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
        CommonTextService* owner;
        int fd;
    };
    uv_loop_t* configuration_loop_ = nullptr;
    std::array<std::unique_ptr<ConfigurationWatch>, 2> configuration_watches_;
    std::optional<ConfigurationReadWait> configuration_wait_;
    LocalConfigurationDone configuration_done_;
    std::optional<memory::l3_inventory::SwapStatusQuery> status_recheck_;
    bool attached_ = false;
    std::unique_ptr<DialogueTextSink> retired_sink_;
    bool review_active_ = false;
    bool bunshin_declared_ = false;
    bool bunshin_installed_ = false;
    ToolServiceProviders tool_services_;
    std::vector<std::string> default_disabled_tool_plugins_;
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
        lease::access::make_ro(std::as_const(inventory_slot_));
    std::optional<package_runtime::Service> package_jobs_;
    std::optional<package_activation::Binding> package_binding_;
    std::optional<package_publication::Flow> package_flow_;
    std::optional<package_removal::Flow> removal_flow_;
    bool package_shutdown_pending_{};
    plugin_rescan::Catalogue scan_catalogue_;
    std::optional<plugin_rescan::Attempt> scan_attempt_;
    void scan(ToolCallRequest req, NativeToolDone done) {
        auto request = plugin_rescan::validate(std::move(req), std::move(done));
        if (!request)
            return;
        if ((package_binding_ && package_binding_->reserved()) || scan_attempt_ ||
            configuration_done_ || !configuration_loop_ || !ticket_ || !host_) {
            request->done(
                Fault{FaultKind::unavailable, Extent::not_applied, "plugin scan unavailable"});
            return;
        }
        scan_attempt_.emplace(std::move(*request));
        auto code =
            plugin_inventory_work::submit(*configuration_loop_, inventory_port_, root_,
                                          [port = callback_](InstalledRegistryObservation value) {
                                              port->scanned(std::move(value));
                                          });
        if (code != Enqueue::queued)
            scanned(InstalledLanguageFailure{InstalledLanguageStage::work, 0, UV_EBUSY});
    }
    void finish_scan(bool committed) {
        auto completed = std::move(*scan_attempt_);
        scan_attempt_.reset();
        completed.finish(committed);
    }
    void scanned(InstalledRegistryObservation value) {
        auto prior = callback_->plugins();
        if (!prior || !host_->physical_admission_current()) {
            auto done = std::move(scan_attempt_->request.done);
            scan_attempt_.reset();
            done(Fault{FaultKind::stale, Extent::not_applied, "plugin host no longer available"});
            return;
        }
        auto step = plugin_rescan::publish(lease::access::make_rw(scan_catalogue_),
                                           lease::access::make_rw(*scan_attempt_),
                                           std::move(*prior), std::move(value), discover_plugins_);
        if (!step)
            return finish_scan(false);
        advance_scan(std::move(*step));
    }
    void advance_scan(plugin_rescan::batch::Step step) {
        if (plugin_rescan::advance(
                lease::access::make_rw(*scan_attempt_), std::move(step), attach_plugin_,
                [port = callback_](plugin_rescan::batch::Step target, ToolPluginReceipt receipt) {
                    port->attached(std::move(target), std::move(receipt));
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
        auto offer = schedule_service_(delay, [this](TimerReceipt receipt) noexcept {
            if (receipt.identity != service_timer_)
                return ReceiptDelivery::delivered;
            service_timer_ = 0;
            if (receipt.disposition == TimerDisposition::due)
                run_service();
            else if (receipt.disposition == TimerDisposition::unavailable)
                return ReceiptDelivery::refused;
            return ReceiptDelivery::delivered;
        });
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
            arm_service(delay < 0 ? 2000 : delay);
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
    std::array<uv_signal_t, 2> signals_{};
    std::array<bool, 2> signal_initialized_{};
    DialogueClose dialogue_{true, {}};

    static channel::HumanFrames terminal_frames(DialogueTurn value, std::string prefix) {
        std::vector<DisplayEvent> events;
        auto shown = present(
            [&events](DisplayKind kind, Json event) {
                // An unanswered common route may be terminated by the actual
                // domain settlement, not by re-materializing a successful answer
                // that the common Reply effect never admitted.
                if (kind == DisplayKind::reply) {
                    events.push_back({DisplayKind::failure,
                                      {{"event", "native_reply_effect_missing"},
                                       {"checkpoint", std::move(event["checkpoint"])}}});
                    return false;
                }
                events.push_back({kind, std::move(event)});
                return true;
            },
            HumanReply{std::move(value)});
        return human_frames(std::move(events), shown, std::move(prefix));
    }
    static std::optional<CompactProposalDraft> take_proposal(HumanReply& reply) {
        if (auto* compact = std::get_if<DialogueCompactReport>(&reply))
            return std::move(compact->proposal);
        if (auto* handoff = std::get_if<DialogueHandoffReport>(&reply); handoff && handoff->compact)
            return std::move(handoff->compact->proposal);
        return {};
    }
    static void cache_presentation(Json& value, bool mounted) {
        if (!mounted || !value.is_object() || !value.contains("state") ||
            !value["state"].is_object() || !value.contains("timer_owner"))
            return;
        auto mode = value["state"].value("mode", std::string{});
        if (mode == "reminder") {
            value["activation"] = "live";
            value["timer_owner"] = "estimated_reminder";
        } else if (mode == "keep-alive") {
            value["activation"] = "live";
            value["timer_owner"] = "paid_heartbeat_and_compact";
        }
    }
    static channel::HumanFrames control_frames(HumanResidentReply value, bool interactive,
                                               bool reset_interactive, bool cache_mounted = false) {
        auto menu = std::move(value.menu);
        std::optional<HumanModelChoice> card;
        std::string back_token;
        bool compact = false;
        std::optional<HumanResetOffered> reset;
        if (reset_interactive)
            if (auto* offer = std::get_if<HumanResetOffered>(&value.reply))
                reset = *offer;
        if (interactive)
            if (auto* advice = std::get_if<HumanAdvice>(&value.reply); advice && advice->card) {
                card = std::move(advice->card);
                back_token = std::move(advice->back_token);
                compact = advice->compact;
            }
        std::vector<DisplayEvent> events;
        auto output = [&events, cache_mounted](DisplayKind kind, Json body) {
            if (body.value("event", std::string{}) == "cache_policy")
                cache_presentation(body, cache_mounted);
            events.push_back({kind, std::move(body)});
            return true;
        };
        auto shown = present(output, std::move(value.reply));
        if (value.followup && present(output, std::move(*value.followup)) == DisplayResult::failed)
            shown = DisplayResult::failed;
        if (value.transport) {
            auto fault = std::move(*value.transport);
            output(DisplayKind::failure, {{"event", "catalogue_receipt_fault"},
                                          {"kind", static_cast<int>(fault.kind)},
                                          {"extent", static_cast<int>(fault.extent)},
                                          {"diagnostic", std::move(fault.diagnostic)}});
            shown = DisplayResult::failed;
        }
        auto frames = human_frames(std::move(events), shown, {});
        if (card && frames.size() == 2 &&
            std::holds_alternative<channel::Completed>(frames.back())) {
            if (auto* text = std::get_if<channel::ControlText>(&frames.front())) {
                auto label = compact ? "Compact and switch" : "Confirm switch";
                Json projection{
                    {"interaction_id", card->identity},
                    {"interaction_kind", "model_switch_confirmation"},
                    {"text", std::move(text->human)},
                    {"revision", card->identity},
                    {"expires_at", nullptr},
                    {"buttons", Json::array({Json::array(
                                    {Json{{"label", label}, {"token", std::move(card->token)}}})})},
                    {"items", Json::array()},
                    {"inputs", Json::array()}};
                if (!back_token.empty())
                    projection["buttons"].push_back(Json::array(
                        {Json{{"label", "Back to models"}, {"token", std::move(back_token)}}}));
                frames.front() =
                    channel::InteractiveCard{channel::InteractionMode::open, projection.dump()};
            }
        }
        if (reset && frames.size() == 2 &&
            std::holds_alternative<channel::Completed>(frames.back())) {
            if (auto* text = std::get_if<channel::TextDelta>(&frames.front())) {
                Json projection{
                    {"interaction_id", reset->request_id},
                    {"interaction_kind", "reset_confirmation"},
                    {"text", std::move(text->text)},
                    {"revision", "reset_card_" + reset->confirm_token},
                    {"expires_at", nullptr},
                    {"buttons",
                     Json::array(
                         {Json::array({Json{{"label", reset->clear_personal ? "Confirm Reset All"
                                                                            : "Confirm Reset"},
                                            {"token", std::move(reset->confirm_token)}}}),
                          Json::array({Json{{"label", "Cancel"},
                                            {"token", std::move(reset->cancel_token)}}})})},
                    {"items", Json::array()},
                    {"inputs", Json::array()}};
                frames.front() =
                    channel::InteractiveCard{channel::InteractionMode::open, projection.dump()};
            }
        }
        if (menu && frames.size() == 2 &&
            std::holds_alternative<channel::Completed>(frames.back())) {
            if (auto* text = std::get_if<channel::ControlText>(&frames.front())) {
                auto buttons = Json::array();
                for (auto& row : menu->buttons)
                    buttons.push_back(Json::array(
                        {Json{{"label", std::move(row.label)}, {"token", std::move(row.token)}}}));
                Json projection{{"interaction_id", menu->identity},
                                {"interaction_kind", menu->kind == HumanMenuKind::model
                                                         ? "model_menu"
                                                         : "control_panel"},
                                {"text", std::move(text->human)},
                                {"revision", menu->identity},
                                {"expires_at", nullptr},
                                {"buttons", std::move(buttons)},
                                {"items", Json::array()},
                                {"inputs", Json::array()}};
                frames.front() =
                    channel::InteractiveCard{channel::InteractionMode::open, projection.dump()};
            }
        }
        return frames;
    }
    channel::HumanFrames status(LocalStatusFacts facts) {
        auto observed = effects_.status();
        if (auto* failure = std::get_if<DialogueFault>(&observed))
            return {channel::PresentationFailure{channel::FailureKind::terminal,
                                                 fault_json(*failure).dump()}};
        auto value = std::get<DialogueStatus>(std::move(observed));
        // The dialogue observes native model/usage/record state. The common
        // Resident may already own an admitted turn whose domain Open has
        // not yet completed, or a file/profile control awaiting its lane.
        if (facts.memory_maintenance)
            value.activity = "memory_maintenance (sleeping)";
        else if (value.activity == "idle") {
            if (facts.finalizing)
                value.activity = "finalizing (finishing a turn)";
            else if (facts.running)
                value.activity = "in_turn (processing a turn)";
            else if (facts.control)
                value.activity = "control";
        }
        if (facts.running || facts.finalizing)
            value.active_turns = std::max<std::uint64_t>(value.active_turns, 1);
        value.queued_messages = facts.queued;
        return {control_text(status_json(std::move(value))),
                channel::Completed{channel::CompletionKind::control, channel::FinishReason::stop}};
    }
    Enqueue side_question(DialogueTextDelivery input, LocalSideDone done) noexcept {
        if (!done || side_active_ ||
            (resident_view_ && resident_view_().barriers.contains("memory_maintenance")))
            return Enqueue::invalid;
        side_active_ = true;
        auto accepted = effects_.begin_side(
            std::move(input), [this, done = std::move(done)](DialogueSideReceipt receipt) mutable {
                side_active_ = false;
                std::vector<DisplayEvent> events;
                DisplayResult shown;
                if (auto* fault = std::get_if<Fault>(&receipt)) {
                    events.push_back({DisplayKind::failure,
                                      {{"event", "side_receipt_fault"},
                                       {"kind", static_cast<int>(fault->kind)},
                                       {"extent", static_cast<int>(fault->extent)},
                                       {"diagnostic", std::move(fault->diagnostic)}}});
                    shown = DisplayResult::failed;
                } else {
                    shown = present(
                        [&events](DisplayKind kind, Json event) {
                            events.push_back({kind, std::move(event)});
                            return true;
                        },
                        std::holds_alternative<DialogueSideNoModel>(receipt)
                            ? HumanReply{HumanRefused{HumanRefusal::no_active_model}}
                            : human_text_result(std::get<DialogueStep>(std::move(receipt))));
                }
                // All domain and DSO-backed values are consumed above. The local
                // channel applies its own accepted prefix to these detached events.
                done([events = std::move(events), shown](std::string prefix) mutable {
                    return human_frames(std::move(events), shown, std::move(prefix));
                });
            });
        if (accepted != Enqueue::queued)
            side_active_ = false;
        return accepted;
    }
    void finish_deferred_close() noexcept {
        if (effect_close_deferred_) {
            auto receipt = std::exchange(effect_close_deferred_, {});
            join_host(std::move(*receipt));
        }
    }
    void finish_configuration(ConfigurationReply reply,
                              swap_work::GenerationBackground::Notice notice = {}) {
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
                        return advance_configuration(host_->begin_text_configuration(
                            *ticket_, inspection->query, {}, false, {}, {}, std::move(recheck)));
                }
        if (auto* inspection = std::get_if<MemoryInspectionReceipt>(&reply))
            if (auto* outcome = std::get_if<memory::l3_inventory::Outcome>(&inspection->outcome))
                if (auto* roster = std::get_if<memory::l3_inventory::ProviderSnapshot>(outcome)) {
                    if (language_)
                        for (auto const& entry : language_->reviews)
                            roster->declarations.push_back(entry.provider);
                    roster->mounted = review_bound() &&
                                      review_selection_->provider == roster->provider &&
                                      review_selection_->generation == roster->generation;
                    for (auto const& mount : detached_review_mounts_)
                        if (mount.provider != roster->provider &&
                            exact_review_mount(mount.provider, mount.membership))
                            roster->mounted_declarations.push_back(mount.provider);
                }
        if (auto* inventory = std::get_if<PluginInventoryReceipt>(&reply)) {
            // The declaration snapshot is cold. Only actual exact resident
            // membership joins may add live Memory provider bindings; a
            // configured or newly installed record alone is not a mount.
            auto append = [&](std::string provider, memory::ModuleReceipt membership,
                              bool selected) {
                if (!exact_review_mount(provider, membership))
                    return;
                auto lineage = std::ranges::find(review_lineages_, provider,
                                                 &ReviewProviderRegistration::provider);
                if (lineage == review_lineages_.end())
                    return;
                inventory->bindings.push_back({lineage->plugin, lineage->version, lineage->module,
                                               PluginFacet::memory_review, std::move(provider),
                                               membership.ticket, selected});
            };
            if (review_bound())
                append(review_selection_->provider, *review_mount_, true);
            for (auto const& mount : detached_review_mounts_)
                if (!review_selection_ || mount.provider != review_selection_->provider)
                    append(mount.provider, mount.membership, false);
        }
        if (cache_owner_)
            if (auto* observed = std::get_if<m::HostCacheConfigurationObservation>(&reply);
                observed && observed->configuration.storage &&
                observed->configuration.storage.extent == m::settings::Extent::committed &&
                observed->configuration.previous && observed->configuration.current)
                cache_owner_->changed(*observed->configuration.previous,
                                      *observed->configuration.current);
        auto done = std::exchange(configuration_done_, {});
        auto response = configuration_response(std::move(reply));
        if (response.value("ok", false) && response.contains("result"))
            cache_presentation(response["result"], bool(cache_owner_));
        if (notice && response.value("ok", false) && response.contains("result") &&
            response["result"].value("status", std::string{}) == "ok")
            response["result"]["message"] =
                "切换记忆后端将触发 Pal 睡眠。睡眠期间暂不接收新对话，完成切换后会恢复。";
        else if (notice) {
            auto refused = std::exchange(notice, {});
            refused(false);
        }
        if (done)
            done(std::move(response), std::move(notice));
        else if (notice)
            notice(false);
        finish_deferred_close();
    }
    void configuration_wake(ConfigurationReadWake wake) {
        if (!configuration_wait_ || *configuration_wait_ != wake.wait || !host_ || !ticket_)
            return;
        configuration_wait_.reset();
        advance_configuration(host_->resume_text_configuration(*ticket_, wake));
    }
    void watch_configuration(ConfigurationReadWait wait) {
        configuration_wait_ = wait;
        auto slot =
            std::find_if(configuration_watches_.begin(), configuration_watches_.end(),
                         [fd = wait.fd](auto const& value) { return value && value->fd == fd; });
        if (slot == configuration_watches_.end()) {
            slot = std::find_if(configuration_watches_.begin(), configuration_watches_.end(),
                                [](auto const& value) { return !value; });
            if (slot == configuration_watches_.end())
                return configuration_wake({wait, UV_ENOSPC});
            auto watch = std::unique_ptr<ConfigurationWatch>(new (std::nothrow) ConfigurationWatch);
            if (!watch)
                return configuration_wake({wait, UV_ENOMEM});
            watch->owner = this;
            watch->fd = wait.fd;
            if (auto status = uv_poll_init(configuration_loop_, &watch->handle, wait.fd))
                return configuration_wake({wait, status});
            watch->handle.data = watch.get();
            *slot = std::move(watch);
        }
        auto status =
            uv_poll_start(&(*slot)->handle, UV_READABLE, [](uv_poll_t* handle, int status, int) {
                auto* watch = static_cast<ConfigurationWatch*>(handle->data);
                auto* owner = watch->owner;
                auto stopped = uv_poll_stop(handle);
                if (owner->configuration_wait_ && owner->configuration_wait_->fd == watch->fd)
                    owner->configuration_wake(
                        {*owner->configuration_wait_, stopped ? stopped : status});
            });
        if (status)
            configuration_wake({wait, status});
    }
    void advance_configuration(ConfigurationStep step) {
        if (auto* reply = std::get_if<ConfigurationReply>(&step))
            return finish_configuration(std::move(*reply));
        if (auto* wait = std::get_if<ConfigurationReadWait>(&step))
            return watch_configuration(*wait);
        auto command = std::get<m::cache_configuration::Command>(std::move(step));
        auto admitted = effects_.catalogue(
            CatalogueControlInput{std::move(command)},
            [this](CatalogueControlResult result, DialogueEpochResult) -> CatalogueControlProgress {
                auto reply = host_->finish_text_cache(*ticket_, std::move(result));
                // Cache settings are on-start policy; no model recipe change.
                return DialogueControlPublication{
                    KeepDialogueRecipe{},
                    {},
                    [this, reply = std::move(reply)](std::optional<DialogueCode> failed) mutable {
                        if (failed)
                            finish_configuration(ConfigurationUnavailable{});
                        else
                            finish_configuration(std::move(reply));
                    }};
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
        auto registered = review_directory_->lookup(std::move(provider));
        return registered.code == memory::ModuleCode::ok &&
               registered.ticket == membership.ticket && registered.payload == membership.payload;
    }
    memory::ModuleReceipt claim_review_mount(std::string provider) {
        if (!review_directory_ || next_review_payload_ == std::numeric_limits<std::uint64_t>::max())
            return {memory::ModuleCode::exhausted};
        return review_directory_->claim({std::move(provider), next_review_payload_++});
    }
    bool retire_review_mount(std::string provider, memory::ModuleReceipt membership) {
        if (!exact_review_mount(provider, membership))
            return false;
        auto retired = review_directory_->release({std::move(provider), membership.ticket});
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
            {pin, success, std::move(proof.provider), std::move(proof.generation),
             std::move(proof.repository_generation), review_catalogue(), proof.ready});
        return success && settled.code == memory::BindingCode::ok &&
               settled.operation == pin.operation && settled.mount == pin.mount &&
               settled.payload == pin.payload && settled.provider == pin.provider &&
               settled.generation == pin.generation;
    }
    std::unique_ptr<memory::swap_facet::Operation> generation_facet(std::string provider) {
        if (!review_bound())
            return {};
        memory::swap_facet::Source source{root_, review_selection_->provider,
                                          review_selection_->generation};
        if (provider == source.provider)
            return review_provider_->make_swap_generation(std::move(source));
        auto target =
            std::ranges::find(detached_review_mounts_, provider, &DetachedReviewMount::provider);
        if (target == detached_review_mounts_.end() ||
            !exact_review_mount(provider, target->membership))
            return {};
        return target->factory->make_swap_generation(std::move(source));
    }
    bool mount_generation(memory::swap_generation::Result const& value) {
        auto row = memory::swap::detail::decode_job(value.job);
        if (!row || !value.publication ||
            value.publication->settlement.extent != memory::swap::Extent::committed ||
            !review_bound() || !language_ || !language_->ports ||
            row->source_provider != review_selection_->provider ||
            row->source != review_selection_->generation ||
            value.stage != memory::swap_generation::Stage::published || !value.physical ||
            !memory::swap_generation::detail::physical_ok(*value.physical, row->target_provider,
                                                          row->candidate))
            return false;
        auto selected = *review_selection_;
        selected.generation = row->candidate;
        selected.provider = row->target_provider;
        auto registration = language_->review(selected.provider);
        if (!registration)
            return false;
        auto replacement = language_->ports->create_review(registration->module, selected,
                                                           registration->index_refresh);
        if (!replacement)
            return false;
        auto target_mount = *review_mount_;
        auto detached = detached_review_mounts_.end();
        std::optional<DetachedReviewMount> retired_source;
        if (row->target_provider != row->source_provider) {
            detached = std::ranges::find(detached_review_mounts_, row->target_provider,
                                         &DetachedReviewMount::provider);
            if (detached == detached_review_mounts_.end() ||
                !exact_review_mount(detached->provider, detached->membership))
                return false;
            target_mount = detached->membership;
            auto source_registration = language_->review(row->source_provider);
            if (!source_registration)
                return false;
            // The source's exact membership remains attached, but loses its
            // retired generation authority. Prepare every factory before
            // committing the selection; the vector already has one target slot.
            auto old = *review_selection_;
            old.generation.clear();
            auto unbound = language_->ports->create_review(
                source_registration->module, std::move(old), source_registration->index_refresh);
            if (!unbound)
                return false;
            retired_source.emplace(
                DetachedReviewMount{row->source_provider, *review_mount_, std::move(unbound)});
        }
        // Final work already joined the exact physical target bind effect.
        auto pin = begin_review_binding(selected, target_mount);
        if (!settle_review_binding(std::move(pin), {ReviewBindingCode::complete,
                                                    value.physical->provider,
                                                    value.physical->generation,
                                                    value.physical->generation,
                                                    true,
                                                    {}}))
            return false;
        if (retired_source) {
            detached_review_mounts_.erase(detached);
            detached_review_mounts_.push_back(std::move(*retired_source));
        }
        review_provider_ = std::move(replacement);
        review_selection_ = std::move(selected);
        review_mount_ = target_mount;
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
            std::move(handoff));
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
        auto const& e = review_selection_->embedding;
        auto profile =
            ir::Json::array({e.model, e.revision, e.processing, e.keep_alive, e.local_url,
                             e.remote_urls, e.local_timeout, e.remote_timeout, e.cooldown})
                .dump();
        auto launch = [port = callback_, run, start = std::move(start),
                       profile = std::move(profile)](std::uint64_t ticket) mutable {
            return start(std::move(profile), [port, run, ticket](ControlReviewReply result) {
                Background::ReviewReply reply = Background::Unchanged{};
                if (auto* failure = std::get_if<ControlTextFault>(&result))
                    reply = Background::ReviewFailure{std::move(failure->diagnostic)};
                if (auto* item = std::get_if<ControlReviewEvidence>(&result))
                    reply = Background::Candidate{std::move(item->generation),
                                                  {run, std::move(item->report),
                                                   std::move(item->before), std::move(item->after),
                                                   item->cursor}};
                port->reviewed(ticket, run, std::move(reply));
            });
        };
        auto finish = [port = callback_, run,
                       done = std::move(done)](Background::ReviewResult result) mutable {
            port->finish(std::move(run), std::move(done), std::move(result));
        };
        return generation_background_->schedule_review({std::move(run), std::move(source),
                                                        std::move(facet), std::move(launch),
                                                        std::move(finish)});
    }
    void review_finished(std::string run, ControlTextJoin done,
                         swap_work::GenerationBackground::ReviewResult result) {
        using Background = swap_work::GenerationBackground;
        std::optional<ControlTextFault> failure;
        if (auto* fault = std::get_if<Background::ReviewFailure>(&result.outcome))
            failure = ControlTextFault{std::move(fault->diagnostic)};
        if (auto* published = std::get_if<memory::swap_generation::Result>(&result.outcome)) {
            auto job = memory::swap::detail::decode_job(published->job);
            if (!result.mounted || !result.released || !job || result.work_error)
                failure =
                    ControlTextFault{"Review publication not confirmed. " + published->diagnostic};
            generation_final(job ? job->id : std::string{}, std::move(*published), result.mounted,
                             result.released, false);
        }
        if (result.claimed && !result.released) {
            if (!failure)
                failure = ControlTextFault{"Review maintenance release not confirmed."};
            if (stop_)
                stop_();
        }
        if (failure)
            report({{"event", "memory_review_failed"},
                    {"run", run},
                    {"work_error", result.work_error},
                    {"released", result.released}});
        done(std::move(failure));
    }
    void start_generation(ConfigurationQuery query, swap_work::Command command,
                          std::string id = {}) {
        auto admitted =
            generation_background_
                ? generation_background_->start(
                      std::move(command), std::move(id),
                      [this, query](swap_work::Receipt receipt,
                                    swap_work::GenerationBackground::Notice notice) {
                          finish_configuration(
                              host_->finish_text_memory_effect(
                                  *ticket_,
                                  MemoryInspectionReceipt{
                                      query,
                                      swap_work::generation_admission_outcome(std::move(receipt))}),
                              std::move(notice));
                      })
                : Enqueue::closed;
        if (admitted != Enqueue::queued)
            background_reply(query, memory::l3_inventory::Fault{
                                        memory::l3_inventory::Stage::swap_job, SQLITE_BUSY});
    }

    void background_reply(ConfigurationQuery query, memory::l3_inventory::Outcome outcome) {
        finish_configuration(host_->finish_text_memory_effect(
            *ticket_, MemoryInspectionReceipt{query, std::move(outcome)}));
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
            status_recheck_ = swap;
            return advance_configuration(host_->begin_text_configuration(
                *ticket_, query, {}, cache_idle, {}, {}, std::move(swap)));
        }
        const bool joined_pause = !resume && !create && (same_generation || same_index);
        const bool idle = (cache_idle || joined_pause) && !review_active_ && swap_background_ &&
                          (!swap_busy() || joined_pause);
        if (auto refusal =
                host_->begin_text_memory_effect(*ticket_, query, idle, joined_pause && idle))
            return finish_configuration(std::move(*refusal));
        if (create) {
            auto facet = generation_facet(swap.provider);
            if (!facet)
                return background_reply(
                    query, l3::SwapWorkerFault{"Native migration target provider unavailable"});
            return start_generation(
                query, swap_work::AdmitNewGeneration{{root_, review_selection_->generation,
                                                      review_selection_->provider,
                                                      std::move(swap.provider), std::move(facet)}});
        }
        auto done = [this, query, resume](swap_work::Receipt receipt) {
            background_reply(query, resume ? swap_work::launch_outcome(std::move(receipt))
                                           : swap_work::pause_outcome(std::move(receipt)));
        };
        if (resume) {
            auto id = std::move(swap.job_id);
            auto request = id;
            auto submitted = swap_work::submit(
                *configuration_loop_, swap_work::Probe{root_, std::move(request)},
                [this, query, id = std::move(id),
                 done = std::move(done)](swap_work::Receipt receipt) mutable {
                    auto* status = receipt.status
                                       ? std::get_if<l3::SwapStatusSnapshot>(&*receipt.status)
                                       : nullptr;
                    if (!status)
                        return background_reply(
                            query, receipt.status
                                       ? std::move(*receipt.status)
                                       : l3::Outcome{l3::Fault{l3::Stage::swap_job, SQLITE_IOERR}});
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
                            query, swap_work::AdmitGeneration{{root_, id, std::move(facet)}}, id);
                    }
                    auto admitted = swap_background_->start(
                        std::move(id),
                        review_bound() ? review_provider_->make_swap_index() : nullptr,
                        std::move(done));
                    if (admitted != Enqueue::queued)
                        background_reply(query, l3::Fault{l3::Stage::swap_job, SQLITE_BUSY});
                });
            if (submitted != Enqueue::queued)
                background_reply(query, l3::Fault{l3::Stage::swap_job, SQLITE_BUSY});
            return;
        }
        auto admitted = same_generation
                            ? generation_background_->pause(std::move(swap.job_id), std::move(done))
                            : swap_background_->pause(std::move(swap.job_id), std::move(done));
        if (admitted != Enqueue::queued)
            background_reply(query, l3::Fault{l3::Stage::swap_job, SQLITE_BUSY});
    }
    void lifecycle_reply(ProviderLifecycleReceipt receipt) {
        finish_configuration(host_->finish_text_memory_effect(*ticket_, std::move(receipt)));
    }
    void lifecycle_refused(std::string provider, std::string diagnostic,
                           ProviderLifecycleCode code = ProviderLifecycleCode::refused) {
        lifecycle_reply({code, std::move(provider), false, std::move(diagnostic)});
    }
    void failed_review_retirement(std::string provider) {
        review_retirement_failed_ = true;
        lifecycle_refused(std::move(provider), "Exact Memory provider retirement unconfirmed",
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
            return ProviderLifecycleReceipt{ProviderLifecycleCode::refused, std::move(provider),
                                            false,
                                            "Unknown or unavailable Memory provider declaration"};
        auto selection = *review_selection_;
        selection.provider = provider;
        selection.generation.clear();
        auto factory = language_->ports->create_review(registration->module, selection,
                                                       registration->index_refresh);
        if (!factory)
            return ProviderLifecycleReceipt{ProviderLifecycleCode::refused, std::move(provider),
                                            false,
                                            "Native Memory provider declaration open refused"};
        auto membership = claim_review_mount(provider);
        if (membership.code != memory::ModuleCode::ok)
            return ProviderLifecycleReceipt{ProviderLifecycleCode::refused, std::move(provider),
                                            false, "Native Memory provider claim refused"};
        auto operation = factory->make_binding();
        pending_review_mount_.emplace(
            DetachedReviewMount{std::move(provider), membership, std::move(factory)});
        return swap_work::BindReview{std::move(selection), std::move(operation), std::move(anchor)};
    }
    bool valid_detached_mount(swap_work::Receipt const& receipt) const {
        if (!pending_review_mount_)
            return false;
        return !receipt.work_error && receipt.binding &&
               receipt.binding->code == ReviewBindingCode::complete &&
               receipt.binding->provider == pending_review_mount_->provider &&
               receipt.binding->generation.empty() &&
               receipt.binding->repository_generation.empty() && !receipt.binding->ready &&
               receipt.binding->diagnostic.empty() &&
               exact_review_mount(pending_review_mount_->provider,
                                  pending_review_mount_->membership);
    }
    ProviderLifecycleReceipt settle_detached_mount(swap_work::Receipt receipt) {
        auto unconfirmed = [this](std::string provider) {
            review_retirement_failed_ = true;
            return ProviderLifecycleReceipt{ProviderLifecycleCode::unconfirmed, std::move(provider),
                                            false, "Exact Memory provider retirement unconfirmed"};
        };
        if (!pending_review_mount_)
            return unconfirmed({});
        auto provider = pending_review_mount_->provider;
        auto membership = pending_review_mount_->membership;
        if (!valid_detached_mount(receipt)) {
            if (!retire_review_mount(provider, membership))
                return unconfirmed(std::move(provider));
            pending_review_mount_.reset();
            auto diagnostic =
                receipt.binding ? std::move(receipt.binding->diagnostic) : std::string{};
            return {ProviderLifecycleCode::refused, std::move(provider), false,
                    diagnostic.empty() ? "Native Memory provider attachment refused"
                                       : std::move(diagnostic)};
        }
        detached_review_mounts_.push_back(std::move(*pending_review_mount_));
        pending_review_mount_.reset();
        return {ProviderLifecycleCode::complete, std::move(provider), true};
    }
    void finish_detached_attach(swap_work::Receipt receipt) {
        auto result = settle_detached_mount(std::move(receipt));
        auto fatal = result.code == ProviderLifecycleCode::unconfirmed;
        lifecycle_reply(std::move(result));
        if (fatal && stop_)
            stop_();
    }
    struct ColdTargetRestoration {
        std::unique_ptr<memory::swap_facet::Operation> facet;
        std::string diagnostic;
    };
    ColdTargetRestoration restore_cold_target(ColdDialogueJoiner& cold, std::string provider) {
        auto anchor = memory::index_refresh::Binding{root_, review_selection_->provider,
                                                     review_selection_->generation};
        auto admission = begin_detached_mount(std::move(provider), anchor);
        if (auto* refused = std::get_if<ProviderLifecycleReceipt>(&admission)) {
            return {{}, std::move(refused->diagnostic)};
        }
        auto joined = cold.memory_work(std::get<swap_work::BindReview>(std::move(admission)));
        auto receipt = joined ? std::move(*joined) : swap_work::Receipt{};
        std::unique_ptr<memory::swap_facet::Operation> facet;
        if (valid_detached_mount(receipt)) {
            facet = pending_review_mount_->factory->make_swap_generation(
                {anchor.root, anchor.provider, anchor.generation});
            if (!facet)
                receipt.binding = ReviewBindingProof{
                    ReviewBindingCode::refused,
                    {},
                    {},
                    {},
                    false,
                    "Native cold target generation/index capability unavailable"};
        }
        auto result = settle_detached_mount(std::move(receipt));
        if (result.code != ProviderLifecycleCode::complete) {
            return {{}, std::move(result.diagnostic)};
        }
        return {std::move(facet), {}};
    }
    void provider_lifecycle(ConfigurationQuery query, ProviderLifecycleRequest request,
                            bool cache_idle) {
        const bool idle = cache_idle && !review_active_ && !side_active_ && !continuation_ &&
                          !swap_busy() && !pending_review_mount_;
        if (auto refusal = host_->begin_text_memory_effect(*ticket_, query, idle))
            return finish_configuration(std::move(*refusal));
        if (installed_ && request.action == ProviderLifecycleAction::attach && review_bound() &&
            language_ && language_->ports) {
            if (!host_->physical_admission_current())
                return lifecycle_refused(std::move(request.provider),
                                         "Native installed Memory root admission changed");
            auto done = [this, request = std::move(request)](swap_work::Receipt receipt) mutable {
                if (!resident_view_ || resident_view_().quiescing)
                    return lifecycle_refused(
                        std::move(request.provider),
                        "Native Resident closing before installed Memory attachment");
                if (!host_->physical_admission_current())
                    return lifecycle_refused(std::move(request.provider),
                                             "Native installed Memory root admission changed");
                auto* observed = receipt.declarations
                                     ? std::get_if<std::vector<ReviewProviderRegistration>>(
                                           &*receipt.declarations)
                                     : nullptr;
                if (receipt.work_error || !observed)
                    return lifecycle_refused(
                        std::move(request.provider),
                        "Native installed Memory declaration observation refused");
                if (!reconcile_review_declarations(std::move(*observed)))
                    return lifecycle_refused(
                        std::move(request.provider),
                        "Native installed Memory declaration lineage changed or mounted provider missing");
                provider_lifecycle_admitted(std::move(request));
            };
            auto admitted = swap_work::submit(*configuration_loop_,
                                              swap_work::ObserveReviewRegistry{root_}, done);
            if (admitted != Enqueue::queued)
                done({{}, {}, UV_EBUSY});
            return;
        }
        return provider_lifecycle_admitted(std::move(request));
    }
    bool reconcile_review_declarations(std::vector<ReviewProviderRegistration> declared) {
        if (!language_ || !review_bound())
            return false;
        auto same_mounted = [&](std::string_view provider) {
            auto old = language_->review(provider);
            auto now = std::ranges::find(declared, provider, &ReviewProviderRegistration::provider);
            return old && now != declared.end() && *now == *old;
        };
        if (!same_mounted(review_selection_->provider))
            return false;
        for (auto const& mount : detached_review_mounts_)
            if (!same_mounted(mount.provider))
                return false;
        auto next = review_lineages_;
        for (auto const& entry : declared) {
            auto prior =
                std::ranges::find(next, entry.provider, &ReviewProviderRegistration::provider);
            if (prior != next.end()) {
                if (*prior != entry)
                    return false;
                continue;
            }
            // New declarations may add a new module, but cannot relabel an
            // already observed interpreter module as a new owner/version.
            if (next.size() >= installed_review_limit ||
                std::ranges::any_of(next, [&](auto const& old) {
                    return old.module == entry.module || old.plugin == entry.plugin;
                }))
                return false;
            next.push_back(entry);
        }
        review_lineages_ = std::move(next);
        language_->reviews = std::move(declared);
        return true;
    }
    void provider_lifecycle_admitted(ProviderLifecycleRequest request) {
        auto registration = language_ ? language_->review(request.provider) : std::nullopt;
        if (!registration || !review_bound() || !language_->ports)
            return lifecycle_refused(std::move(request.provider),
                                     "Unknown or unavailable Memory provider declaration");
        bool attaching = request.action == ProviderLifecycleAction::attach;
        auto anchor = memory::index_refresh::Binding{root_, review_selection_->provider,
                                                     review_selection_->generation};
        if (request.provider == anchor.provider) {
            if (!attaching)
                return lifecycle_refused(
                    std::move(request.provider),
                    "Complete a managed memory swap before detaching the active backend");
            // Active attach is an exact read-only re-observation, not a
            // replacement or a second provider generation.
            auto pin = begin_review_binding(*review_selection_, *review_mount_);
            if (pin.code != memory::BindingCode::ok || !pin.operation)
                return lifecycle_refused(std::move(request.provider),
                                         "Native active Memory binding unavailable");
            auto checked = [this, pin](swap_work::Receipt receipt) mutable {
                auto provider = pin.provider;
                auto proof = !receipt.work_error && receipt.binding ? std::move(*receipt.binding)
                                                                    : ReviewBindingProof{};
                if (!settle_review_binding(std::move(pin), std::move(proof))) {
                    auto remaining = review_directory_->binding();
                    if (remaining.code != memory::BindingCode::ok || remaining.operation)
                        return failed_review_retirement(std::move(provider));
                    return lifecycle_refused(std::move(provider),
                                             "Native active Memory binding observation refused");
                }
                lifecycle_reply({ProviderLifecycleCode::complete, std::move(provider), true});
            };
            auto admitted = swap_work::submit(
                *configuration_loop_,
                swap_work::BindReview{*review_selection_, review_provider_->make_binding()},
                checked);
            if (admitted != Enqueue::queued)
                checked({{}, {}, UV_EBUSY});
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
                expected = found->membership;
            auto finish = [this, request = std::move(request), expected,
                           anchor](swap_work::Receipt receipt) mutable {
                if (receipt.work_error || receipt.catalogue_binding != anchor)
                    return lifecycle_refused(std::move(request.provider),
                                             "Native committed Memory binding changed");
                auto at = std::ranges::find(detached_review_mounts_, request.provider,
                                            &DetachedReviewMount::provider);
                if (expected) {
                    if (at == detached_review_mounts_.end() ||
                        at->membership.ticket != expected->ticket ||
                        at->membership.payload != expected->payload ||
                        !exact_review_mount(request.provider, *expected))
                        return failed_review_retirement(std::move(request.provider));
                } else if (at != detached_review_mounts_.end())
                    return failed_review_retirement(std::move(request.provider));
                if (request.action == ProviderLifecycleAction::attach)
                    return lifecycle_reply(
                        {ProviderLifecycleCode::complete, std::move(request.provider), true});
                if (expected) {
                    if (!retire_review_mount(request.provider, *expected))
                        return failed_review_retirement(std::move(request.provider));
                    detached_review_mounts_.erase(at);
                }
                lifecycle_reply(
                    {ProviderLifecycleCode::complete, std::move(request.provider), false});
            };
            auto admitted =
                swap_work::submit(*configuration_loop_, swap_work::CheckReview{anchor}, finish);
            if (admitted != Enqueue::queued)
                finish({{}, {}, UV_EBUSY});
            return;
        }
        auto admission = begin_detached_mount(std::move(request.provider), std::move(anchor));
        if (auto* refused = std::get_if<ProviderLifecycleReceipt>(&admission))
            return lifecycle_reply(std::move(*refused));
        auto admitted = swap_work::submit(
            *configuration_loop_, std::get<swap_work::BindReview>(std::move(admission)),
            [this](swap_work::Receipt receipt) { finish_detached_attach(std::move(receipt)); });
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
        configuration_done_ = std::move(done);
        if (query == ConfigurationQuery::plugins_inspect) {
            if (provider || patch || refresh || swap) {
                finish_configuration(ConfigurationUnavailable{});
                return Enqueue::queued;
            }
            if (auto refusal = host_->begin_text_plugin_inspection(*ticket_)) {
                finish_configuration(std::move(*refusal));
                return Enqueue::queued;
            }
            auto joined = [port = callback_](InstalledRegistryObservation value) {
                port->inspected(std::move(value));
            };
            auto admitted =
                plugin_inventory_work::submit(*configuration_loop_, inventory_port_, root_, joined);
            if (admitted != Enqueue::queued)
                joined(InstalledLanguageFailure{InstalledLanguageStage::work, 0, UV_EBUSY});
            return Enqueue::queued;
        }
        if (provider || memory_provider_query(query)) {
            if (!provider || patch || refresh || swap || query != provider_method(provider->action))
                finish_configuration(ConfigurationUnavailable{});
            else
                provider_lifecycle(query, std::move(*provider), cache_idle);
            return Enqueue::queued;
        }
        if (swap && (query == ConfigurationQuery::memory_swap_resume ||
                     query == ConfigurationQuery::memory_swap_start ||
                     (query == ConfigurationQuery::memory_swap_cancel && swap_busy()))) {
            if (patch || refresh || swap_method(swap->action) != query)
                finish_configuration(ConfigurationUnavailable{});
            else
                background_control(query, std::move(*swap), cache_idle);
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
        auto operation = refresh && review_bound() && cache_idle && !review_active_ && !swap_busy()
                             ? review_provider_->make_refresh()
                             : nullptr;
        auto owner_idle = cache_idle && (!refresh || !swap_busy());
        if (swap && query == ConfigurationQuery::memory_swap_status &&
            swap->action == memory::l3_inventory::SwapControl::inspect &&
            swap_running(swap->job_id))
            status_recheck_ = *swap;
        advance_configuration(host_->begin_text_configuration(
            *ticket_, query, std::move(patch), owner_idle, std::move(refresh), std::move(operation),
            std::move(swap)));
        return Enqueue::queued;
    }
    Enqueue catalogue(HumanLine line, LocalCatalogueDone done) noexcept {
        if (!host_ || !ticket_ || !done)
            return Enqueue::closed;
        if (continuation_ || configuration_done_ || (cache_owner_ && cache_owner_->observing()) ||
            (resident_view_ && resident_view_().barriers.contains("memory_maintenance")))
            return Enqueue::full;
        auto interactive = line.capabilities.model_confirmation;
        auto reset_interactive = line.capabilities.reset_confirmation;
        auto step = host_->begin_text_control(*ticket_, std::move(line));
        if (auto* reply = std::get_if<HumanResidentReply>(&step)) {
            // A command panel consumes any pending human draft just as the
            // ordinary control dispatcher does. Retire the domain reset offer
            // before publishing the synchronous reply as well.
            if (std::holds_alternative<HumanCommandCatalog>(reply->reply) &&
                !effects_.retire_reset_offer()) {
                reply->menu.reset();
                reply->reply = HumanFailed{HumanError::reset_prepare};
            }
            if (auto* log = std::get_if<HumanLogRequest>(&reply->reply)) {
                if (effects_.retire_reset_offer()) {
                    if (auto enabled = effects_.prompt_log(log->setting)) {
                        if (reply->menu && reply->menu->buttons.size() == 3)
                            reply->menu->buttons[*enabled ? 0 : 1].label.insert(0, "> ");
                        reply->reply = HumanLogState{*enabled};
                    } else
                        reply->reply = HumanFailed{HumanError::not_ready};
                } else
                    reply->reply = HumanFailed{HumanError::reset_prepare};
            }
            auto proposal = take_proposal(reply->reply);
            done({control_frames(std::move(*reply), interactive, reset_interactive,
                                 bool(cache_owner_)),
                  std::move(proposal)});
            return Enqueue::queued;
        }
        auto query = std::get<HumanResidentQuery>(std::move(step));
        continuation_.emplace(std::move(query.next));
        auto admitted = effects_.catalogue(
            std::move(query.input),
            [this, done = std::move(done), interactive,
             reset_interactive](CatalogueControlResult result,
                                DialogueEpochResult observed) mutable -> CatalogueControlProgress {
                auto next = std::exchange(continuation_, {});
                if (!next)
                    return DialogueControlPublication{DropDialogueRecipe{}, {}};
                auto advanced = host_->resume_text_control(*ticket_, std::move(*next),
                                                           std::move(result), std::move(observed));
                if (auto* work = std::get_if<HumanResidentQuery>(&advanced)) {
                    continuation_.emplace(std::move(work->next));
                    return std::move(work->input);
                }
                auto final = std::get<HumanResidentReply>(std::move(advanced));
                auto recipe = std::move(final.recipe);
                auto generation = final.catalogue_generation;
                auto proposal = take_proposal(final.reply);
                if (cache_owner_)
                    if (auto* observed =
                            std::get_if<m::HostCacheConfigurationObservation>(&final.reply);
                        observed && observed->configuration.storage &&
                        observed->configuration.storage.extent == m::settings::Extent::committed &&
                        observed->configuration.previous && observed->configuration.current)
                        cache_owner_->changed(*observed->configuration.previous,
                                              *observed->configuration.current);
                auto frames = control_frames(std::move(final), interactive, reset_interactive,
                                             bool(cache_owner_));
                return DialogueControlPublication{
                    std::move(recipe), generation,
                    [done = std::move(done), frames = std::move(frames),
                     proposal = std::move(proposal)](std::optional<DialogueCode> failed) mutable {
                        if (failed) {
                            Json diagnostic{{"event", "native_recipe_publication_failed"},
                                            {"code", static_cast<int>(*failed)}};
                            if (!frames.empty()) {
                                if (auto* prior =
                                        std::get_if<channel::PresentationFailure>(&frames.back()))
                                    diagnostic["prior_error"] = std::move(prior->diagnostic);
                                frames.pop_back(); // replace the single terminal
                            }
                            frames.emplace_back(channel::PresentationFailure{
                                channel::FailureKind::terminal, diagnostic.dump()});
                        }
                        done({std::move(frames), std::move(proposal)});
                    }};
            });
        if (admitted != Enqueue::queued) {
            continuation_.reset();
            if (!host_->abandon_text_control(*ticket_))
                return Enqueue::closed;
        }
        return admitted;
    }

    bool cache_ready() noexcept {
        if (!resident_view_ || side_active_ || review_active_ || continuation_ ||
            configuration_done_ || swap_busy())
            return false;
        auto view = resident_view_();
        return view.serving && !view.quiescing && !view.pending_users &&
               admission(view, TurnKind::chat) == Admission::eligible;
    }
    Enqueue
    cache_observe(std::function<void(std::optional<m::HostCacheConfigurationObservation>)> done) {
        if (!cache_ready() || !done)
            return Enqueue::full;
        return effects_.catalogue(
            CatalogueControlInput{m::cache_configuration::Command{}},
            [done = std::move(done)](CatalogueControlResult result,
                                     DialogueEpochResult) mutable -> CatalogueControlProgress {
                std::optional<m::HostCacheConfigurationObservation> value;
                if (auto* step = std::get_if<DialogueStep>(&result))
                    if (auto* receipt = std::get_if<DialogueControlReceipt>(step))
                        if (auto* observed =
                                std::get_if<m::HostCacheConfigurationObservation>(&receipt->value))
                            value.emplace(std::move(*observed));
                return DialogueControlPublication{
                    KeepDialogueRecipe{},
                    {},
                    [done = std::move(done),
                     value = std::move(value)](std::optional<DialogueCode> failed) mutable {
                        done(failed ? std::nullopt : std::move(value));
                    }};
            });
    }
    Enqueue cache_heartbeat(m::PaidHeartbeat input, cache_paid::Owner::Done done) {
        if (!cache_ready() || !done)
            return Enqueue::full;
        return effects_.catalogue(
            std::move(input),
            [done = std::move(done)](CatalogueControlResult result,
                                     DialogueEpochResult) mutable -> CatalogueControlProgress {
                std::optional<m::PaidHeartbeatReceipt> value;
                if (auto* step = std::get_if<DialogueStep>(&result))
                    if (auto* receipt = std::get_if<m::PaidHeartbeatReceipt>(step))
                        value.emplace(std::move(*receipt));
                return DialogueControlPublication{
                    KeepDialogueRecipe{},
                    {},
                    [done = std::move(done),
                     value = std::move(value)](std::optional<DialogueCode> failed) mutable {
                        done(failed ? std::nullopt : std::move(value));
                    }};
            });
    }
    cache_paid::Owner::HotReceipt hot_result(HumanResidentReply value) {
        cache_paid::Owner::HotReceipt result{
            CacheHotOutcome::unavailable, false, !value.transport && !value.followup, {}};
        if (auto* compact = std::get_if<DialogueCompactReport>(&value.reply)) {
            bool complete = compact_complete(*compact);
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
            if (complete)
                result.proposal = std::move(compact->proposal);
        } else if (value.transport) {
            result.outcome = CacheHotOutcome::failed;
        }
        // Keep the real typed domain diagnostic, not a fabricated successful
        // user-control reply. Presentation never contains the proposal body.
        auto diagnostic = [this](DisplayKind, Json event) {
            report({{"event", "native_paid_hot_compact"}, {"receipt", std::move(event)}});
            return true;
        };
        (void)present(diagnostic, std::move(value.reply));
        if (value.followup)
            (void)present(diagnostic, std::move(*value.followup));
        return result;
    }
    Enqueue cache_hot_compact(m::budget::PaidHotCompact input, cache_paid::Owner::HotDone done) {
        if (!cache_ready() || !done || !host_ || !ticket_ || active_hot_)
            return Enqueue::full;
        auto step = host_->begin_text_hot_compact(*ticket_, input);
        if (auto* refused = std::get_if<HumanResidentReply>(&step)) {
            done(hot_result(std::move(*refused)));
            return Enqueue::queued;
        }
        auto query = std::get<HumanResidentQuery>(std::move(step));
        active_hot_ = std::move(input);
        continuation_.emplace(std::move(query.next));
        auto admitted = effects_.catalogue(
            std::move(query.input),
            [this, done = std::move(done)](
                CatalogueControlResult result,
                DialogueEpochResult observed) mutable -> CatalogueControlProgress {
                auto next = std::exchange(continuation_, {});
                if (!next)
                    return DialogueControlPublication{
                        DropDialogueRecipe{},
                        {},
                        [this, done = std::move(done)](std::optional<DialogueCode>) {
                            active_hot_.reset();
                            done({});
                        }};
                auto advanced = host_->resume_text_control(*ticket_, std::move(*next),
                                                           std::move(result), std::move(observed));
                if (auto* work = std::get_if<HumanResidentQuery>(&advanced)) {
                    continuation_.emplace(std::move(work->next));
                    return std::move(work->input);
                }
                auto final = std::get<HumanResidentReply>(std::move(advanced));
                auto recipe = std::move(final.recipe);
                auto generation = final.catalogue_generation;
                auto receipt = hot_result(std::move(final));
                return DialogueControlPublication{
                    std::move(recipe), generation,
                    [this, done = std::move(done),
                     receipt = std::move(receipt)](std::optional<DialogueCode> failed) mutable {
                        active_hot_.reset();
                        if (failed)
                            receipt.clean = false;
                        done(std::move(receipt));
                    }};
            });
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
                return profile->cancel_hot(std::move(permit)) ? DialogueHotCancel::accepted
                                                              : DialogueHotCancel::stale;
            if (std::holds_alternative<HumanRecipeRebind>(*continuation_))
                return DialogueHotCancel::too_late;
        }
        return effects_.cancel_hot_compact(std::move(permit));
    }
    void cache_tick(bool idle, bool demand = false) {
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
        auto claim = cache_owner_->claim(std::move(route), std::move(selection.id),
                                         std::move(selection.token));
        if (!claim)
            return Enqueue::invalid;
        if (!host_ || !ticket_ || !host_->retire_text_advice(*ticket_, scope) ||
            !effects_.retire_reset_offer())
            return Enqueue::invalid;
        if (*claim == cache_notice::Action::compact)
            return catalogue(HumanLine{"/compact", scope}, std::move(done));
        if (*claim == cache_notice::Action::dismiss) {
            done({{channel::TextDelta{"Cache reminder dismissed."},
                   channel::Completed{channel::CompletionKind::control,
                                      channel::FinishReason::stop}},
                  {}});
            return Enqueue::queued;
        }
        m::cache_configuration::Patch patch;
        patch.enabled = false;
        return configuration(
            ConfigurationQuery::cache_configure, std::move(patch), {}, {}, {}, true,
            [done = std::move(done)](Json response, std::function<void(bool)> notice) mutable {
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
            });
    }
    void start_cold_recovery(std::optional<swap_work::Receipt> observed,
                             std::unique_ptr<memory::index_refresh::Operation> facet,
                             std::unique_ptr<memory::swap_facet::Operation> generation_facet,
                             std::string unavailable) {
        if (!observed || !observed->scanned_jobs)
            return;
        namespace swap = memory::swap;
        namespace runner = memory::swap_runner;
        auto& storage = observed->result.storage;
        if (observed->work_error || storage.stage != swap::Stage::complete || storage.system ||
            storage.sqlite || storage.cleanup || storage.extent == swap::Extent::unknown ||
            !storage.recovery) {
            report({{"event", "memory_swap_recovery_refused"},
                    {"stage", static_cast<int>(storage.stage)},
                    {"system", storage.system},
                    {"sqlite", storage.sqlite},
                    {"cleanup", storage.cleanup},
                    {"extent", static_cast<int>(storage.extent)},
                    {"work_error", observed->work_error}});
            return;
        }
        auto plan = std::move(*storage.recovery);
        if (!plan.superseded.empty() || !plan.deferred.empty() || plan.selected) {
            Json deferred = Json::array();
            for (auto& entry : plan.deferred) {
                auto reason = entry.reason == swap::RecoveryReason::prepublication
                                  ? "prepublication_not_mounted"
                              : entry.reason == swap::RecoveryReason::foreign_owner
                                  ? "foreign_prepublication_owner"
                              : entry.reason == swap::RecoveryReason::notice_required
                                  ? "prepublication_notice_required"
                              : entry.reason == swap::RecoveryReason::index_unmounted
                                  ? "committed_index_not_mounted"
                                  : "target_binding_changed";
                deferred.push_back({{"job_id", std::move(entry.id)}, {"reason", reason}});
            }
            report({{"event", "memory_swap_recovery"},
                    {"selected", plan.selected ? Json(plan.selected->id) : Json(nullptr)},
                    {"superseded", std::move(plan.superseded)},
                    {"deferred", std::move(deferred)},
                    {"extent", static_cast<int>(storage.extent)}});
        }
        if (!plan.selected)
            return;
        auto id = plan.selected->id;
        if (plan.selected->needs_source) {
            auto admitted = generation_background_->start(
                swap_work::AdmitGeneration{{root_, id, std::move(generation_facet), false,
                                            std::move(plan.selected), std::move(unavailable)}},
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
                            auto const& r = *result->failure;
                            diagnostic["error_record"] = {{"stage", static_cast<int>(r.stage)},
                                                          {"sqlite", r.sqlite},
                                                          {"extent", static_cast<int>(r.extent)}};
                        }
                        report(std::move(diagnostic));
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
            id, std::move(facet),
            [this, id](swap_work::Receipt receipt) {
                auto const& result = receipt.result;
                if (receipt.work_error ||
                    (result.code != runner::Code::batch && result.code != runner::Code::terminal) ||
                    result.physical == memory::index_refresh::Code::unconfirmed) {
                    Json diagnostic{{"event", "memory_swap_recovery_launch_refused"},
                                    {"job_id", id},
                                    {"diagnostic", result.diagnostic},
                                    {"stage", static_cast<int>(result.storage.stage)},
                                    {"system", result.storage.system},
                                    {"sqlite", result.storage.sqlite},
                                    {"cleanup", result.storage.cleanup},
                                    {"extent", static_cast<int>(result.storage.extent)},
                                    {"launch_extent", static_cast<int>(result.launch)},
                                    {"physical", static_cast<int>(result.physical)},
                                    {"work_error", receipt.work_error}};
                    if (result.recovery_error) {
                        auto const& record = *result.recovery_error;
                        diagnostic["error_record"] = {{"stage", static_cast<int>(record.stage)},
                                                      {"system", record.system},
                                                      {"sqlite", record.sqlite},
                                                      {"cleanup", record.cleanup},
                                                      {"extent", static_cast<int>(record.extent)}};
                    }
                    report(std::move(diagnostic));
                }
            },
            std::move(plan.selected));
        if (admitted != Enqueue::queued)
            report({{"event", "memory_swap_recovery_launch_refused"},
                    {"job_id", std::move(id)},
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
                      ExternalChannelFactory factory, std::optional<LanguageComposition> language,
                      std::optional<InstalledComposition> installed, bool enable_tools)
        : output_(std::move(output)), root_(std::move(root)), deployment_(std::move(deployment)),
          mount_mode_(mode), external_factory_(std::move(factory)), language_(std::move(language)),
          installed_(std::move(installed)), enable_tools_(enable_tools) {
        if (language_)
            external_factory_.kinds = std::move(language_->kinds);
    }
    // The Resident ABI borrows this exact stable port until stop_and_join.
    EffectPort& effect_port() noexcept {
        return effects_;
    }
    bool report(Json value) {
        return output_ && output_(std::move(value));
    }
    bool attach(uv_loop_s&) noexcept override {
        return false;
    }
    bool attach(uv_loop_s& loop, HumanLoopIngress ingress,
                BackgroundIngress background) noexcept override {
        // Cold startup only: the same existing native host composition and
        // its actual identity/settings/checkpoint joins. No independent turn
        // consumer survives this startup scope.
        // Own stop signals before any plugin can launch a child. A signal
        // arriving during attach is delivered when this loop starts pumping.
        stop_ = ingress.stop;
        for (std::size_t i = 0; i < signals_.size(); ++i) {
            auto status = uv_signal_init(&loop, &signals_[i]);
            if (status)
                return false;
            signal_initialized_[i] = true;
            signals_[i].data = this;
            if (uv_signal_start(
                    &signals_[i],
                    [](uv_signal_t* h, int) {
                        auto* service = static_cast<CommonTextService*>(h->data);
                        if (service->stop_)
                            service->stop_();
                    },
                    i ? SIGTERM : SIGINT))
                return false;
        }
        ColdDialogueJoiner cold;
        const bool installed = installed_.has_value();
        std::optional<RuntimeRootLease> admitted;
        std::optional<InstalledOwnerRoster> owners;
        std::optional<bool> dreaming_enabled;
        if (installed) {
            std::error_code ec;
            auto canonical = std::filesystem::canonical(root_, ec);
            if (ec || !std::filesystem::is_directory(canonical, ec) || ec) {
                report({{"event", "error"},
                        {"stage", "installed_language_root"},
                        {"system", ec.value()}});
                return false;
            }
            root_ = canonical.string();
            auto leased = RuntimeRootLease::acquire(root_);
            if (auto* fault = std::get_if<RuntimeLeaseFailure>(&leased)) {
                report({{"event", "error"},
                        {"stage", "installed_language_root_lock"},
                        {"code", static_cast<int>(fault->code)},
                        {"system", fault->system}});
                return false;
            }
            admitted.emplace(std::get<RuntimeRootLease>(std::move(leased)));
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
            auto plan = installed_language_plan(root_, *admitted, std::move(installed_->ports));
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
            auto ready = std::get<InstalledLanguageReady>(std::move(plan));
            owners.emplace(std::move(ready.owners));
            // Exact installed first-party producer declaration, not a claim of
            // a live Manager. The read-only RPC independently proves its ABI.
            for (auto const& row : owners->declarations.rows) {
                auto const& m = row.manifest;
                if (!m.enabled_default)
                    default_disabled_tool_plugins_.push_back(m.id);
                // Declaration eligibility only. The language host independently requires
                // an explicit local binding before importing a community observer.
                if (m.source == config::plugins::Source::third_party && !row.removal_pending &&
                    m.id == m.module && !m.native_memory && m.channel_types.empty() &&
                    (m.requires_ports.empty() ||
                     (m.requires_ports == std::vector<std::string>{"emotion:emotion"} &&
                      std::ranges::find(m.requires_plugins, "emotion") !=
                          m.requires_plugins.end()))) {
                    tool_services_.candidates.push_back(
                        {m.id, m.version, row.enabled, m.requires_plugins, false, true});
                    continue;
                }
                if (!row.removal_pending && m.source == config::plugins::Source::first_party &&
                    m.id == "bunshin" && m.module == "bunshin" && m.version == "0.1.0" &&
                    m.requires_plugins.empty() &&
                    m.requires_ports == std::vector<std::string>{"core:control"} &&
                    m.channel_types.empty() && !m.native_memory) {
                    bunshin_installed_ = true;
                    bunshin_declared_ = row.enabled;
                    tool_services_.candidates.push_back({m.id, m.version, row.enabled, {}, true});
                    continue;
                }
                if (!row.removal_pending && m.source == config::plugins::Source::first_party &&
                    m.id == "dreaming" && m.module == "memory.dreaming" && m.version == "1.0.0" &&
                    m.requires_plugins == std::vector<std::string>{"sqlite_vec_l3"} &&
                    m.requires_ports ==
                        std::vector<std::string>{"core:control", "memory:memory", "llm:llm",
                                                 "l3.sqlite_vec_l3:provider:sqlite_vec_l3"} &&
                    m.channel_types.empty() && !m.native_memory) {
                    dreaming_enabled = row.enabled;
                    continue;
                }
                if (m.id == "dreaming" || row.removal_pending ||
                    m.source != config::plugins::Source::first_party || m.id != m.module ||
                    (!m.requires_ports.empty() &&
                     m.requires_ports != std::vector<std::string>{"core:control"}) ||
                    !m.channel_types.empty() || m.native_memory)
                    continue;
                tool_services_.candidates.push_back(
                    {m.id, m.version, row.enabled, m.requires_plugins, !m.requires_ports.empty()});
            }
            // The roster already validated cycles and produced a dependency-first order.
            auto const& order = owners->declarations.dependency_order;
            std::ranges::sort(tool_services_.candidates, {}, [&](auto const& c) {
                return std::ranges::find(order, c.id) - order.begin();
            });
            if (ready.language) {
                language_.emplace(std::move(*ready.language));
                external_factory_.kinds = std::move(language_->kinds);
                review_lineages_ = language_->reviews;
            }
            if (ready.tool_ports)
                tool_language_ports_ = std::move(ready.tool_ports);
        }
        const bool cache_selected =
            owners && owners->cache_control == CacheControlMount::configured;
        auto startup = HumanDialogueHost::open(
            root_, std::move(deployment_), cold, true, mount_mode_, external_factory_.kinds,
            external_factory_.source, true, std::move(admitted), std::move(owners),
            [port = callback_] { return port->owner->effects_.tool_guidance(); });
        if (auto* failure = std::get_if<HumanStartupFailure>(&startup)) {
            (void)startup_error(std::move(*failure), output_);
            return false;
        }
        auto ready = std::get<HumanHostReady>(std::move(startup));
        host_ = std::move(ready.host);
        // Normal configured startup never writes the endpoint roster. The
        // explicit recovery path keeps its existing wizard transaction.
        root_ = ready.root;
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
                             ? std::move(*joined->binding)
                             : ReviewBindingProof{};
            auto diagnostic = proof.diagnostic;
            if (!settle_review_binding(std::move(pin), std::move(proof))) {
                auto retired = review_directory_->release({selected->provider, mount.ticket});
                report({{"event", "error"},
                        {"stage", "review_provider_binding"},
                        {"diagnostic", std::move(diagnostic)},
                        {"retired", retired.code == memory::ModuleCode::ok &&
                                        retired.ticket == mount.ticket}});
                return false;
            }
            review_mount_ = mount;
            review_selection_ = std::move(*selected);
            review_provider_ = std::move(factory);
        }
        auto recovery_facet = review_bound() ? review_provider_->make_swap_index() : nullptr;
        auto generation_recovery_facet =
            review_bound() ? generation_facet(review_selection_->provider) : nullptr;
        std::optional<memory::index_refresh::Binding> recovery_anchor;
        std::vector<std::string> generation_targets;
        if (review_bound()) {
            recovery_anchor = memory::index_refresh::Binding{root_, review_selection_->provider,
                                                             review_selection_->generation};
            if (recovery_facet && recovery_facet->binding() != *recovery_anchor) {
                report({{"event", "error"}, {"stage", "memory_recovery_binding"}});
                return false;
            }
            if (generation_recovery_facet)
                generation_targets.push_back(review_selection_->provider);
            // A unique durable job may authorize restoration of an inactive
            // declared target. This is not a claim that its physical capability
            // is mounted; import and binding occur only after selection.
            for (auto const& declaration : language_->reviews)
                if (declaration.provider != review_selection_->provider &&
                    declaration.index_refresh)
                    generation_targets.push_back(declaration.provider);
        }
        auto recovery_scan =
            review_provider_ ? cold.memory_work(swap_work::Scan{root_, std::move(recovery_anchor),
                                                                bool(recovery_facet),
                                                                std::move(generation_targets)})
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
                auto const& f = *recovery_scan->recovered_fence;
                diagnostic["receipt"] = {{"stage", static_cast<int>(f.stage)},
                                         {"system", f.system},
                                         {"sqlite", f.sqlite},
                                         {"cleanup", f.cleanup},
                                         {"guard", static_cast<int>(f.guard)},
                                         {"catalogue", static_cast<int>(f.catalogue)}};
            }
            report(std::move(diagnostic));
            return false;
        }
        std::string recovery_target_refusal;
        if (recovery_scan && recovery_scan->result.storage.recovery &&
            recovery_scan->result.storage.recovery->selected &&
            recovery_scan->result.storage.recovery->selected->needs_source) {
            auto const& selection = *recovery_scan->result.storage.recovery->selected;
            auto job = memory::swap::detail::decode_job(selection.row);
            if (!job || !review_bound() || job->source_provider != review_selection_->provider ||
                job->source != review_selection_->generation) {
                generation_recovery_facet.reset();
                recovery_target_refusal = "Native cold generation source binding unavailable";
            } else if (job->target_provider != review_selection_->provider) {
                auto restored = restore_cold_target(cold, std::move(job->target_provider));
                generation_recovery_facet = std::move(restored.facet);
                recovery_target_refusal = std::move(restored.diagnostic);
                if (review_retirement_failed_) {
                    report({{"event", "error"},
                            {"stage", "memory_recovery_target_retirement"},
                            {"diagnostic", recovery_target_refusal}});
                    return false;
                }
            }
        }
        channel::ConfiguredChannelPlan declarations;
        if (mount_mode_ == channel::LocalMountMode::configured) {
            if (!ready.configured_channel)
                return false;
            declarations = std::move(*ready.configured_channel);
        } else {
            auto configured = channel::ensure_recovery_endpoint(std::move(ready.root));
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
                std::get<channel::LocalSocketDeclaration>(std::move(configured)));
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
        for (auto const& declaration : declarations.sockets)
            if (declaration.opens())
                channel_ids.push_back(declaration.endpoint);
        for (auto const& declaration : declarations.sinks) {
            if (!declaration.opens())
                continue;
            channel_ids.push_back(declaration.endpoint);
            sink_ids.push_back(declaration.endpoint);
        }
        for (auto const& declaration : declarations.external)
            if (declaration.opens())
                channel_ids.push_back(declaration.endpoint);
        auto graph = host_->transfer_text_graph(cold);
        auto* transferred = std::get_if<HumanHostTextGraph>(&graph);
        if (!transferred) {
            report({{"event", "error"}, {"stage", "common_text_prepare"}});
            return false;
        }
        ticket_ = transferred->ticket;
        std::unique_ptr<TaskEventSource> events, observations;
        auto sink = std::make_unique<LocalResidentTextChannel>();
        auto* socket = sink.get(); // synchronous startup-only borrow
        if (!effects_.attach(loop, std::move(transferred->owner), transferred->generation,
                             std::move(transferred->recipe), std::move(sink))) {
            dialogue_ = {false, DialogueFault{DialogueCode::invariant}};
            return false;
        }
        attached_ = true;
        if (!effects_.bind_auto_profile([this](AutoProfileInput input) {
                return host_->text_auto_profile(*ticket_, std::move(input));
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
                for (auto const& sink : declarations.sinks)
                    if (!sink.installed_version.empty())
                        tool_options.channel_plugins.providers.try_emplace(
                            std::string(sink.provider),
                            ChannelProvider{sink.installed_version, sink.enabled,
                                            ChannelOrigin::builtin, sink.default_enabled});
                for (auto const& binding : declarations.external) {
                    auto& ids = tool_options.channel_plugins.providers;
                    if (std::ranges::any_of(external_factory_.kinds, [&](auto const& kind) {
                            return kind.provider == binding.provider &&
                                   kind.module == "pal.channel.native_installed_provider";
                        }))
                        ids.try_emplace(binding.provider,
                                        ChannelProvider{binding.version, binding.enabled});
                }
                auto target = lease::access::make_ro(std::as_const(*socket));
                service_routes_ = [target] { return target->task_destinations(); };
                if (!tool_options.channel_plugins.providers.empty())
                    tool_options.channel_plugins.change = [target](std::string name,
                                                                   ToolPluginAction action,
                                                                   PluginChangeDone finish) {
                        target->change_provider(std::move(name), action, std::move(finish));
                    };
                tool_options.publish_controls = [this, target](PluginCommands group,
                                                               PluginPublishBarrier barrier) {
                    if (!host_ || !ticket_)
                        return PluginCommandReceipt{execution::GateCode::closed};
                    auto published = host_->publish_text_commands(*ticket_, std::move(group),
                                                                  std::move(barrier));
                    // Startup passes the completed snapshot to the factory below. A live
                    // menu notification is a presentation effect after route commit.
                    if (published.code == execution::GateCode::ok && configuration_loop_) {
                        auto menu = host_->text_command_menu(*ticket_);
                        if (!menu || !target->refresh_menu(std::move(*menu)))
                            report({{"event", "channel_menu_refresh_refused"},
                                    {"routes_committed", true}});
                    }
                    return published;
                };
                tool_options.resolve_action =
                    [this](PluginActionQuery query) -> PluginActionResolution {
                    if (!host_ || !ticket_ || !resident_view_)
                        return execution::GateCode::closed;
                    auto view = resident_view_();
                    if (!view.serving || view.quiescing)
                        return execution::GateCode::closed;
                    auto result = host_->resolve_text_action(*ticket_, std::move(query));
                    if (auto* action = std::get_if<PluginActionDeclaration>(&result);
                        action && view.barriers.contains("memory_maintenance") &&
                        !action->allow_during_maintenance)
                        return execution::GateCode::busy;
                    return result;
                };
                tool_options.preference_database =
                    (std::filesystem::path(root_) / "pal.sqlite3").string();
                tool_options.default_disabled_tool_plugins =
                    std::move(default_disabled_tool_plugins_);
                // Memory dependencies are proven by the committed mount, outside the
                // tool dependency graph. Never manufacture a sqlite_vec_l3 tool owner.
                if (dreaming_enabled && review_bound() &&
                    review_selection_->provider == "sqlite_vec_l3") {
                    auto registration = language_->review(review_selection_->provider);
                    if (registration && registration->plugin == "sqlite_vec_l3" &&
                        registration->module == "pal.plugins.l3.native_review_facade" &&
                        registration->version == "0.1.1" && registration->index_refresh) {
                        tool_services_.candidates.push_back(
                            {"dreaming", "1.0.0", *dreaming_enabled, {}, true});
                        tool_options.control_reviews.emplace(
                            "dreaming",
                            ControlReviewBinding{
                                "memory_dreaming",
                                [port = callback_](std::string run, std::string source,
                                                   ControlReviewStart start, ControlTextJoin done) {
                                    return port->schedule(std::move(run), std::move(source),
                                                          std::move(start), std::move(done));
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
                                    *configuration_loop_, input.reader, std::move(port),
                                    lease::access::make_rw(effects_), std::move(grants),
                                    [joined = std::move(joined)](TextExchangeJoin result) {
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
                                    {std::move(preferred)},
                                    [done = std::move(done)](TextCaptureResult result) {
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
                                        auto receipt =
                                            std::get<m::HostTextEndpointReceipt>(std::move(result));
                                        if (receipt.code == m::HostCatalogCode::invalid)
                                            return done(ControlTextMissing{});
                                        if (receipt.code != m::HostCatalogCode::ok ||
                                            !receipt.endpoint)
                                            return done(ControlTextFault{
                                                "Model catalogue unavailable (" +
                                                std::to_string(static_cast<int>(receipt.code)) +
                                                ")."});
                                        done(ControlTextEndpoint{
                                            std::move(receipt.endpoint->binding),
                                            std::move(receipt.endpoint->public_metadata)});
                                    });
                            });
                    }
                }
                std::set<std::string> available;
                for (auto& candidate : tool_services_.candidates) {
                    tool_options.installed_tool_plugins.push_back(candidate.id);
                    if (candidate.community_observer)
                        tool_options.community_observers.emplace(candidate.id, candidate.version);
                    if (!candidate.enabled)
                        tool_options.disabled_tool_plugins.push_back(candidate.id);
                    tool_options.tool_dependencies.emplace(candidate.id, candidate.dependencies);
                    // The adapter gets mount permission only. Keep the actual setting
                    // separate so a suspended dependent can be restored automatically.
                    candidate.enabled =
                        candidate.enabled &&
                        std::ranges::all_of(candidate.dependencies,
                                            [&](auto const& id) { return available.contains(id); });
                    if (candidate.enabled)
                        available.insert(candidate.id);
                }
                if (bunshin_installed_) {
                    struct EventSink final : TaskEventSink {
                        lease::access::shared_access<ServicePort const> app;
                        lease::access::shared_access<LocalResidentTextChannel const> channel;
                        EventSink(decltype(app) owner, decltype(channel) target)
                            : app(std::move(owner)), channel(std::move(target)) {}
                        int change(std::unique_ptr<TaskEventSource> source) noexcept override {
                            return app->change(channel, std::move(source));
                        }
                    };
                    tool_options.task_events.plugin = "bunshin";
                    tool_options.task_events.sink.reset(new (std::nothrow)
                                                            EventSink(callback_, target));
                    if (!tool_options.task_events.sink) {
                        report({{"event", "error"}, {"stage", "native_event_sink_allocation"}});
                        return false;
                    }
                }
                auto scope = ports->create_tool_facet(
                    root_, ToolFacetMount{
                               bunshin_installed_ ? "pal.plugins_builtin.bunshin.native_tools" : "",
                               std::move(tool_services_)});
                if (!scope.facet || !scope.retirement) {
                    report({{"event", "error"}, {"stage", "native_tool_facet_open"}});
                    return false;
                }
                observe_language = true;
                events = std::move(scope.events);
                observations = std::move(scope.observations);
                tool_options.facet = std::move(scope.facet);
                if (installed) {
                    tool_options.native_tools.push_back(channel_observation::endpoint_declaration(
                        [target](std::string name) {
                            return target->channel_inventory(std::move(name));
                        },
                        root_));
                    tool_options.native_tools.push_back(
                        channel_send::declaration([target](channel::ActiveMessage message) {
                            return target->send_message(std::move(message));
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
                            auto& self = port->owner;
                            if (!self->review_port_ || !self->review_bound() ||
                                self->review_selection_->provider != "sqlite_vec_l3")
                                return Enqueue::closed;
                            if (self->swap_busy())
                                return Enqueue::full;
                            return self->review_port_(std::move(owner), std::move(args),
                                                      std::move(done), std::move(preview));
                        },
                        [port = callback_](PluginControlReply result) {
                            port->owner->report(
                                {{"event", "dreaming_preview_finished"}, {"ok", result.ok}});
                        }));
                    tool_options.native_tools.push_back(memory_commit::declaration(
                        [port = callback_](std::string batch, CommitDone done) {
                            return port->owner->commit_authorized(std::move(batch),
                                                                  std::move(done));
                        }));
                    tool_options.native_tools.push_back(memory_history::declaration(
                        [port = callback_] { return port->history_binding(); }));
                    tool_options.native_tools.push_back(memory_observation::declaration(
                        [port = callback_] { return port->inspect_memory(); }, root_));
                    tool_options.native_tools.push_back(core_observation::declaration(
                        [port = callback_] { return port->observe(); }));
                    tool_options.native_tools.push_back(model_observation::declaration(
                        [port = callback_] { return port->inspect_model(); }));
                    for (auto query :
                         {plugin_observation::Query::list, plugin_observation::Query::inspect})
                        tool_options.native_tools.push_back(plugin_observation::declaration(
                            query, [port = callback_] { return port->plugins(); }, root_));
                    package_jobs_.emplace(package_runtime::Ports{
                        [port = callback_](auto slot, auto jobs, auto active, auto done) {
                            return port->read_packages(std::move(slot), std::move(jobs),
                                                       std::move(active), std::move(done));
                        },
                        [port = callback_](auto slot, auto write, auto done) {
                            return port->write_job(std::move(slot), std::move(write),
                                                   std::move(done));
                        },
                        ingress.cache_timer, ingress.cancel_cache_timer,
                        [port = callback_](auto failure) {
                            port->package_failure(std::move(failure));
                        },
                        [port = callback_] { port->package_idle(); }});
                    tool_options.native_tools.push_back(package_observation::declaration(
                        [port = callback_](auto query, auto done) {
                            port->package_status(std::move(query), std::move(done));
                        },
                        [port = callback_](auto stamp, auto scope) {
                            port->package_delivered(std::move(stamp), std::move(scope));
                        }));
                    if (!installed_->source_root.empty())
                        for (auto action : {package_operation::Action::prepare,
                                            package_operation::Action::install,
                                            package_operation::Action::uninstall})
                            tool_options.native_tools.push_back(package_operation::declaration(
                                action, [port = callback_, target](
                                            std::string turn, package_operation::Request request,
                                            package_runtime::Done done) {
                                    return port->start_package(std::move(turn), std::move(request),
                                                               std::move(done), target);
                                }));
                    tool_options.native_tools.push_back(plugin_rescan::declaration(
                        [port = callback_](ToolCallRequest req, NativeToolDone done) {
                            port->scan(std::move(req), std::move(done));
                        }));
                }
                // Resolve on the owner loop for each invocation. The FF worker
                // receives an owning operation, never this or the mutable directory.
                tool_options.bind_recall = [this]() -> RecallBinding {
                    if (!review_bound() || swap_busy())
                        return {};
                    return {review_selection_->provider, review_provider_->make_recall()};
                };
                tool_options.bind_mutation = [this]() -> memory::mutation::Binding {
                    if (!review_bound() || swap_busy() || review_active_)
                        return {};
                    auto forget = [root = root_, provider = review_selection_->provider,
                                   generation = review_selection_->generation](
                                      std::string ref) -> memory::mutation::Tombstones {
                        namespace archive = memory::revision_archive;
                        using Evidence = memory::mutation::Evidence;
                        auto now = dialogue_timestamp();
                        if (!now)
                            return {Evidence::not_started, {}};
                        auto r =
                            archive::run(root, static_cast<unsigned>(archive::Operation::forget),
                                         generation, std::move(ref), std::move(*now), provider);
                        if (r.stage == archive::Stage::complete &&
                            r.extent == archive::Extent::committed)
                            return {Evidence::returned, std::move(r.rows)};
                        return {r.extent == archive::Extent::committed ? Evidence::applied
                                : r.extent == archive::Extent::unknown ? Evidence::unconfirmed
                                                                       : Evidence::not_started,
                                {}};
                    };
                    return {root_, review_selection_->provider, review_selection_->generation,
                            review_provider_->make_mutation(), std::move(forget)};
                };
                tool_options.snapshot_root =
                    (std::filesystem::path(root_) / "data/result-snapshots").string();
                if (installed)
                    tool_options.native_tools.push_back(failure_observation::declaration(
                        [port = callback_] { return port->failures(); },
                        tool_options.snapshot_root));
                tool_retirement_ = std::move(scope.retirement);
            }
            auto created_tools = NativeToolExecutionHost::create(&loop, std::move(tool_options));
            if (auto* err = std::get_if<ToolHostError>(&created_tools)) {
                report({{"event", "error"},
                        {"stage", "native_tool_host"},
                        {"code", static_cast<int>(err->code)},
                        {"diagnostic", err->diagnostic}});
                return false;
            }
            auto tool_host =
                std::get<std::unique_ptr<NativeToolExecutionHost>>(std::move(created_tools));
            if (tool_host->has_tools()) {
                review_port_ = tool_host->review_port();
                detached_modules_ = tool_host->detached_modules();
                memberships_ = tool_host->memberships();
                if (package_jobs_) {
                    package_binding_.emplace(package_activation::Ports{
                        tool_host->replacement(), memberships_,
                        [port = callback_](auto slot, auto kind, auto done) {
                            return port->package_scan(std::move(slot), kind, std::move(done));
                        },
                        [port = callback_](auto roster) {
                            port->package_catalogue(std::move(roster));
                        },
                        [port = callback_](auto error) {
                            port->package_failure(std::move(error));
                        }});
                    removal_flow_.emplace(package_removal::Ports{
                        [port = callback_](auto slot, auto work, auto done) {
                            return port->removal_work(std::move(slot), std::move(work),
                                                      std::move(done));
                        },
                        [port = callback_](auto request, auto id, auto done) {
                            return port->removal_change(std::move(request), std::move(id),
                                                        std::move(done));
                        },
                        [port = callback_](auto job) { port->package_release(std::move(job)); },
                        [port = callback_](auto error) {
                            port->package_failure(std::move(error));
                        }});
                    package_flow_.emplace(package_publication::Ports{
                        [port = callback_](auto slot, auto work, auto done) {
                            return port->package_work(std::move(slot), std::move(work),
                                                      std::move(done));
                        },
                        [port = callback_](auto request, auto done) {
                            return port->package_change(std::move(request), std::move(done));
                        },
                        [port = callback_](auto job) { port->package_release(std::move(job)); },
                        [port = callback_](auto error) {
                            port->package_failure(std::move(error));
                        }});
                }
                attach_plugin_ = tool_host->attacher();
                discover_plugins_ = tool_host->discoverer();
                socket->bind_plugin_control(tool_host->control_port());
                deadline_port_ = tool_host->bind_deadline([this](bool enabled) {
                    service_requested_ = enabled;
                    if (deadline_port_)
                        arm_service(enabled ? 1 : 0);
                });
                if (deadline_port_) {
                    schedule_service_ = ingress.cache_timer;
                    cancel_service_ = ingress.cancel_cache_timer;
                    if (!schedule_service_ || !cancel_service_)
                        return false;
                }
            }
            if (installed &&
                !effects_.bind_failure_observer([port = callback_](TurnFailureEvidence evidence) {
                    port->failed_turn(std::move(evidence));
                })) {
                report({{"event", "error"}, {"stage", "failure_observer_binding"}});
                return false;
            }
            if (tool_host->has_tools() && !effects_.bind_tool_port(std::move(tool_host))) {
                report({{"event", "error"}, {"stage", "native_tool_bind"}});
                return false;
            }
        }
        // Native channel factories can operate without a language image.
        auto* observation_ports =
            (language_ && language_->ports) ? language_->ports.get() : tool_language_ports_.get();
        if (observe_language && observation_ports) {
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
            external_factory_.port = make_registered_channel_factory(
                std::move(language_->registrations), lease::access::make_rw(*language_->ports),
                std::move(*menu));
            if (!external_factory_.port)
                return false;
        }
        configuration_loop_ = &loop;
        swap_background_ = std::make_unique<swap_work::Background>(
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
                        {"diagnostic", std::move(fault.diagnostic)}});
            });
        resident_view_ = ingress.view;
        LocalCacheReminderPort cache_port;
        if (cache_selected) {
            if (!ingress.cache_timer || !ingress.cancel_cache_timer)
                return false;
            cache_owner_ = std::make_unique<cache_notice::Owner>(
                ingress.cache_timer, ingress.cancel_cache_timer,
                [this](
                    std::function<void(std::optional<m::HostCacheConfigurationObservation>)> done) {
                    return cache_observe(std::move(done));
                },
                [this](channel::UserRoute route, CacheNoticeProjection value,
                       std::function<void(bool)> done) {
                    return effects_.cache_notice(std::move(route), std::move(value),
                                                 std::move(done));
                },
                [this](std::string diagnostic) {
                    report({{"event", "cache_reminder_diagnostic"},
                            {"diagnostic", std::move(diagnostic)}});
                },
                [this](m::PaidHeartbeat input, cache_paid::Owner::Done done) {
                    return cache_heartbeat(std::move(input), std::move(done));
                },
                [this](m::PaidHeartbeatCancel input, cache_paid::Owner::CancelDone done) {
                    return effects_.cancel_paid(std::move(input), std::move(done));
                },
                [this](m::budget::PaidHotCompact input, cache_paid::Owner::HotDone done) {
                    return cache_hot_compact(std::move(input), std::move(done));
                },
                [this](m::budget::PaidHotCompact input) {
                    return cache_hot_cancel(std::move(input));
                },
                [this](channel::UserRoute route, CacheHotResult result,
                       std::optional<CompactProposalDraft> proposal,
                       std::function<void(bool)> done) {
                    return effects_.cache_hot_result(std::move(route), std::move(result),
                                                     std::move(proposal), std::move(done));
                });
            cache_port = LocalCacheReminderPort{
                [this](bool idle, bool demand) { cache_tick(idle, demand); },
                [this] { return cache_owner_ && cache_owner_->observing(); },
                [this] { return cache_owner_ && cache_owner_->stopping(); },
                [this] {
                    if (cache_owner_)
                        cache_owner_->activity();
                },
                [this](channel::UserRoute route, std::string turn, bool hot_capable) {
                    if (cache_owner_)
                        cache_owner_->settled(std::move(route), std::move(turn), hot_capable);
                },
                [this](HumanInteractionSelection selection, channel::UserRoute route,
                       std::uint64_t scope, LocalCatalogueDone done) {
                    return cache_selection(std::move(selection), std::move(route), scope,
                                           std::move(done));
                }};
        }
        generation_background_ = std::make_unique<swap_work::GenerationBackground>(
            loop, root_, ingress.claim_memory, ingress.release_memory,
            [this] {
                return !side_active_ && !review_active_ && !continuation_ && !configuration_done_ &&
                       (!cache_owner_ || !cache_owner_->observing()) && resident_view_ &&
                       resident_view_().serving && !resident_view_().quiescing;
            },
            [this] { return !resident_view_ || resident_view_().quiescing; },
            [this](channel::UserRoute route, swap_work::GenerationBackground::Notice done) {
                return effects_.maintenance_notice(std::move(route), std::move(done));
            },
            [this](memory::swap_generation::Result const& value) {
                return mount_generation(value);
            },
            [this](std::string id, std::optional<memory::swap_generation::Result> value,
                   bool mounted, bool released, bool skip) {
                generation_final(std::move(id), std::move(value), mounted, released, skip);
            },
            [this] { finish_deferred_close(); },
            [this] {
                if (stop_)
                    stop_();
            },
            [this](std::string component, bool sleeping) {
                effects_.fire_core_event("memory.sleep", {{"subsystem", "memory"},
                                                          {"component", std::move(component)},
                                                          {"sleeping", sleeping}});
            });
        if (!generation_background_->valid())
            return false;
        channel_directory_.emplace();
        if (!socket->start(
                loop, root_, std::move(declarations), lease::access::make_rw(*channel_directory_),
                std::move(ingress),
                [this](HumanLine line, LocalCatalogueDone done) {
                    return catalogue(std::move(line), std::move(done));
                },
                [this](ReviewRequest request, channel::UserRoute route, LocalReviewDone done) {
                    return review(std::move(request), std::move(route), std::move(done));
                },
                [this](std::string text) {
                    return host_ && ticket_
                               ? host_->classify_text_control(*ticket_, std::move(text))
                               : HumanControlPlan{HumanControlRoute::unavailable, {}};
                },
                [this](std::uint64_t scope) {
                    return host_ && ticket_ && host_->retire_text_advice(*ticket_, scope) &&
                           effects_.retire_reset_offer();
                },
                [this](LocalStatusFacts facts) { return status(facts); },
                LocalSidePort{[this](DialogueTextDelivery input, LocalSideDone done) {
                                  return side_question(std::move(input), std::move(done));
                              },
                              [this](std::string binding, std::string message) {
                                  return effects_.stop_side(std::move(binding), std::move(message));
                              }},
                [this](ConfigurationQuery query, std::optional<m::cache_configuration::Patch> patch,
                       std::optional<memory::index_refresh::Request> refresh,
                       std::optional<memory::l3_inventory::SwapStatusQuery> swap,
                       std::optional<ProviderLifecycleRequest> provider, bool idle,
                       LocalConfigurationDone done) {
                    return configuration(query, std::move(patch), std::move(refresh),
                                         std::move(swap), std::move(provider), idle,
                                         std::move(done));
                },
                terminal_frames, std::move(external_factory_), std::move(cache_port),
                [this](HumanMenuChoice choice, std::uint64_t scope) -> LocalPanelResult {
                    auto selected =
                        host_ && ticket_
                            ? host_->select_text_panel(*ticket_, std::move(choice), scope)
                            : HumanPanelSelection{HumanFailed{HumanError::not_ready}};
                    if (auto* plan = std::get_if<HumanControlPlan>(&selected))
                        return std::move(*plan);
                    if (auto* refused = std::get_if<HumanRefused>(&selected))
                        return control_frames(HumanResidentReply{std::move(*refused)}, false,
                                              false);
                    return control_frames(
                        HumanResidentReply{std::get<HumanFailed>(std::move(selected))}, false,
                        false);
                },
                [this] {
                    auto reply = host_ && ticket_ ? host_->active_text_panel(*ticket_)
                                                  : HumanReply{HumanFailed{HumanError::not_ready}};
                    return control_frames(HumanResidentReply{std::move(reply)}, false, false,
                                          bool(cache_owner_));
                })) {
            report({{"event", "error"},
                    {"stage", socket->report().configuration_failure
                                  ? "common_configuration_socket_start"
                                  : "common_socket_start"}});
            return false;
        }
        if (package_jobs_ || observations)
            socket->bind_observations(std::move(background),
                                      [port = callback_] { return port->peek_package(); });
        if (observations) {
            if (int rc = socket->bind_tool_observations(std::move(observations))) {
                report({{"event", "error"}, {"stage", "tool_observation_source"}, {"system", rc}});
                return false;
            }
        }
        if (events) {
            if (int rc = socket->change_events(std::move(events))) {
                report(
                    {{"event", "error"}, {"stage", "native_event_source_start"}, {"system", rc}});
                return false;
            }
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
                     {"channel_endpoint", std::move(channel_id)},
                     {"channel_endpoints", std::move(channel_ids)},
                     {"passive_channel_endpoints", std::move(sink_ids)},
                     {"unmounted_channels", unmounted}}))
            return false;
        start_cold_recovery(std::move(recovery_scan), std::move(recovery_facet),
                            std::move(generation_recovery_facet),
                            std::move(recovery_target_refusal));
        return true;
    }
    Enqueue commit_authorized(std::string batch, CommitDone done) noexcept {
        if (!configuration_loop_ || !host_ || !ticket_ || review_active_ || swap_busy() || !done)
            return Enqueue::full;
        if (review_provider_ && !review_bound())
            return Enqueue::closed;
        auto provider =
            review_bound() ? review_provider_->make() : std::unique_ptr<ReviewProviderOperation>{};
        if (review_provider_ && !provider)
            return Enqueue::full;
        auto source = provider && bunshin_declared_ && language_
                          ? language_->ports->create_bunshin_review_source(root_)
                          : nullptr;
        review_active_ = true;
        auto accepted = run_authorized_commit(
            *configuration_loop_, root_, std::move(batch), std::move(provider), std::move(source),
            [this, done = std::move(done)](CommitReply reply) {
                review_active_ = false;
                done(std::move(reply));
                if (effect_close_deferred_) {
                    auto receipt = std::exchange(effect_close_deferred_, {});
                    join_host(std::move(*receipt));
                }
            });
        if (accepted != Enqueue::queued)
            review_active_ = false;
        return accepted;
    }
    Enqueue review(ReviewRequest request, channel::UserRoute route, LocalReviewDone done) noexcept {
        if (!configuration_loop_ || !host_ || !ticket_ || review_active_ || swap_busy() || !done)
            return Enqueue::full;
        if (review_provider_ && !review_bound())
            return Enqueue::closed;
        auto provider = !request.stage && review_bound()
                            ? review_provider_->make()
                            : std::unique_ptr<ReviewProviderOperation>{};
        if (!request.stage && review_provider_ && !provider)
            return Enqueue::full;
        auto source =
            provider && bunshin_declared_ && language_ && request.action &&
                    (request.action->decision == "submit" || request.action->decision == "retry")
                ? language_->ports->create_bunshin_review_source(root_)
                : nullptr;
        review_active_ = true;
        auto accepted = run_memory_review(
            *configuration_loop_, root_, std::move(request), std::move(route), std::move(provider),
            std::move(source), [this, done = std::move(done)](ReviewResponse response) mutable {
                review_active_ = false;
                done(std::move(response));
                if (effect_close_deferred_) {
                    auto receipt = std::exchange(effect_close_deferred_, {});
                    join_host(std::move(*receipt));
                }
            });
        if (accepted != Enqueue::queued)
            review_active_ = false;
        return accepted;
    }
    void join_host(LocalResidentChannelReport receipt) noexcept {
        // The scoped provider and configuration effects may still own the
        // root (and the physical language image) after a lost reply route.
        // Do not release either until the exact FF/owner receipt.
        if (review_active_ || configuration_done_ || configuration_wait_ || swap_busy() ||
            (package_jobs_ && package_jobs_->busy())) {
            effect_close_deferred_ = std::move(receipt);
            if (swap_background_)
                swap_background_->stop();
            if (generation_background_)
                generation_background_->stop();
            return;
        }
        channel_close = std::move(receipt);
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
        for (auto& watch : configuration_watches_) {
            if (!watch)
                continue;
            if (auto status = uv_poll_stop(&watch->handle))
                signal_cleanup = status;
            auto* retired = watch.release();
            uv_close(reinterpret_cast<uv_handle_t*>(&retired->handle), [](uv_handle_t* handle) {
                delete static_cast<ConfigurationWatch*>(handle->data);
            });
        }
        configuration_loop_ = nullptr;
        bool review_retired = !review_retirement_failed_ && !pending_review_mount_;
        if (review_retired) {
            for (auto const& mount : detached_review_mounts_)
                if (!retire_review_mount(mount.provider, mount.membership)) {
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
            if (ticket_ && !host_->join_text_graph(*ticket_, std::move(dialogue_))) {
                host_close = {false, {false, DialogueFault{DialogueCode::stale}}};
            } else
                host_close = host_->close();
            host_.reset();
        }
        cache_owner_.reset();
        // Keep signals owned through startup rollback and the last child join.
        for (std::size_t i = 0; i < signals_.size(); ++i)
            if (signal_initialized_[i]) {
                if (auto code = uv_signal_stop(&signals_[i]); code)
                    signal_cleanup = code;
                uv_close(reinterpret_cast<uv_handle_t*>(&signals_[i]), nullptr);
                signal_initialized_[i] = false;
            }
        joined = true;
    }
    void shutdown() noexcept override {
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
        detached_modules_ = {};
        memberships_ = {};
        attach_plugin_ = {};
        discover_plugins_ = {};
        deadline_port_ = {};
        service_routes_ = {};
        if (swap_background_)
            swap_background_->stop();
        if (generation_background_)
            generation_background_->stop();
        stop_ = {};
        if (attached_) {
            if (cache_owner_) {
                cache_owner_->stop();
                cache_stop_wait_ = true;
                cache_tick(false);
            } else
                effects_.quiesce([this] { finish_effect_shutdown(); });
            return;
        }
        join_host({});
    }
    void finish_effect_shutdown() noexcept {
        if (attached_) {
            auto detached = effects_.detach_sink();
            dialogue_ = std::move(detached.dialogue);
            unresolved_control = detached.unresolved_control;
            retired_sink_ = std::move(detached.sink);
            attached_ = false;
            if (retired_sink_) {
                // This composition installed exactly LocalResidentTextChannel.
                // The stable service retains it until the actual callback join.
                static_cast<LocalResidentTextChannel*>(retired_sink_.get())
                    ->begin_shutdown([this](LocalResidentChannelReport receipt) {
                        join_host(std::move(receipt));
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
                                          ExternalChannelFactory factory,
                                          std::optional<LanguageComposition> language,
                                          std::optional<InstalledComposition> installed,
                                          bool enable_tools) {
    if (!output)
        return ResidentBootstrapCode::output_failed;
    if (installed && (language || mode != channel::LocalMountMode::configured || factory.port ||
                      !factory.kinds.empty()))
        return ResidentBootstrapCode::startup_failed;
    if (language && (mode != channel::LocalMountMode::configured || !language->ports ||
                     factory.port || !factory.kinds.empty()))
        return ResidentBootstrapCode::startup_failed;
    if (!factory.kinds.empty() && (!factory.port || mode != channel::LocalMountMode::configured))
        return output({{"event", "error"}, {"stage", "external_channel_factory"}})
                   ? ResidentBootstrapCode::startup_failed
                   : ResidentBootstrapCode::output_failed;
    CommonTextTrace trace;
    CommonTextService service(std::move(root), std::move(deployment), std::move(output), mode,
                              std::move(factory), std::move(language), std::move(installed),
                              enable_tools);
    auto created = Resident::create({64, 128, 2}, service.effect_port(), trace, nullptr, &service);
    if (auto* failure = std::get_if<ResidentCreateFailure>(&created)) {
        service.report({{"event", "error"},
                        {"stage", "common_resident_start"},
                        {"code", static_cast<int>(failure->code)},
                        {"system", failure->system}});
        return ResidentBootstrapCode::startup_failed;
    }
    auto resident = std::get<std::unique_ptr<Resident>>(std::move(created));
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
        for (auto const& fault : drained.unresolved) {
            const char* extent = fault.extent == Extent::not_applied ? "not_applied"
                                 : fault.extent == Extent::applied   ? "applied"
                                                                     : "uncertain";
            unresolved.push_back({{"kind", static_cast<int>(fault.kind)}, {"extent", extent}});
        }
        service.report(
            {{"event", "error"},
             {"stage", "common_resident_close"},
             {"drain_clean", drained.clean},
             {"unresolved_effects", std::move(unresolved)},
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
