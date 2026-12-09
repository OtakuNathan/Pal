#include "dialogue.hpp"
#include "dialogue_ingress.hpp"
#include "dialogue_host.hpp"
#include "local_socket.hpp"
#ifdef PAL_NATIVE_COMMON_TEXT
#include "local_resident_text.hpp"
#include <atomic>
#endif
#include "memory_inspection_presentation.hpp"
#include "../identity/snapshot_json.hpp"
#include <functional>
#include <charconv>
#include <csignal>
#include <cstdio>
#include <unistd.h>
#include <uv.h>

namespace pal::native_v1::bootstrap {
namespace {
namespace m = model;
namespace p = persistence;
using Json = ir::Json;
bool emit(Json value) {
  auto text = value.dump(-1, ' ', false, Json::error_handler_t::replace);
  return std::fputs(text.c_str(), stdout) >= 0 && std::fputc('\n', stdout) != EOF && std::fflush(stdout) == 0;
}
bool delivery_diagnostic(LocalDeliveryAdmission admission) {
  return admission.accepted() || emit({{"event", admission.kind == LocalDeliveryKind::preview ? "presentation_failed" : "delivery_failed"},
                                       {"accepted", false},
                                       {"code", static_cast<int>(admission.code)},
                                       {"scope", admission.route.scope},
                                       {"request", admission.route.request},
                                       {"total", admission.total}});
}
bool delivery_diagnostic(LocalDeliveryReceipt receipt) {
  return receipt.code == LocalDeliveryCode::ok || emit({{"event", receipt.kind == LocalDeliveryKind::preview ? "presentation_failed" : "delivery_failed"},
                                                        {"accepted", true},
                                                        {"code", static_cast<int>(receipt.code)},
                                                        {"scope", receipt.route.scope},
                                                        {"request", receipt.route.request},
                                                        {"written", receipt.written},
                                                        {"total", receipt.total},
                                                        {"system", receipt.system},
                                                        {"cleanup", receipt.cleanup},
                                                        {"preview_bytes", receipt.preview_bytes}});
}
int error(std::string stage) {
  emit({{"event", "error"}, {"stage", std::move(stage)}});
  return 1;
}
int local_hub_error(std::string stage, LocalHubFailure failure) {
  Json value{{"event", "error"}, {"stage", std::move(stage)}, {"hub_stage", static_cast<unsigned>(failure.stage)}};
  if(failure.hub) value["hub_code"] = static_cast<unsigned>(*failure.hub);
  if(failure.compensation) value["hub_compensation"] = static_cast<unsigned>(*failure.compensation);
  emit(std::move(value));
  return 1;
}
Json fault_json(std::optional<DialogueFault> const& fault) {
  if(!fault) return nullptr;
  Json result = {{"code", static_cast<int>(fault->code)}};
  if(auto* usage = std::get_if<m::usage::Code>(&fault->evidence)) result["usage_code"] = static_cast<int>(*usage);
  if(auto* model = std::get_if<m::Failure>(&fault->evidence)) {
    result["model_kind"] = static_cast<int>(model->kind);
    result["model_extent"] = static_cast<int>(model->extent);
    if(model->http_status) result["http_status"] = *model->http_status;
  }
  if(auto* journal = std::get_if<p::Failure>(&fault->evidence)) {
    result["storage_code"] = static_cast<int>(journal->code);
    result["storage_extent"] = static_cast<int>(journal->extent);
    result["system"] = journal->system;
    result["storage_cleanup"] = journal->cleanup;
  }
  if(auto* admission = std::get_if<MemoryCheckpointAdmission>(&fault->evidence)) {
    result["checkpoint_code"] = static_cast<int>(admission->code);
    result["history_code"] = static_cast<int>(admission->history.code);
    result["cut_code"] = static_cast<int>(admission->cut);
    result["metadata_code"] = static_cast<int>(admission->metadata);
    result["storage_code"] = static_cast<int>(admission->storage.code);
    result["storage_extent"] = static_cast<int>(admission->storage.extent);
    if(admission->contribution_failure) {
      result["module"] = admission->contribution_failure->module;
      result["manifest_code"] = static_cast<int>(admission->contribution_failure->code);
    }
  }
  if(auto* recovery = std::get_if<RecoveryEvidence>(&fault->evidence)) {
    result["recovery_stage"] = cold_restore_stage(recovery->code);
    result["recovery_sequence"] = recovery->sequence;
    result["storage_code"] = static_cast<int>(recovery->journal.code);
    result["storage_extent"] = static_cast<int>(recovery->journal.extent);
    result["system"] = recovery->journal.system;
    result["storage_cleanup"] = recovery->journal.cleanup;
    result["manifest_recovery_code"] = static_cast<int>(recovery->manifest);
    result["manifest_code"] = static_cast<int>(recovery->manifest_detail.code);
    if(!recovery->manifest_detail.module.empty()) result["module"] = recovery->manifest_detail.module;
    if(!recovery->manifest_detail.missing.empty()) result["missing_modules"] = recovery->manifest_detail.missing;
    if(!recovery->manifest_detail.extra.empty()) result["extra_modules"] = recovery->manifest_detail.extra;
    if(!recovery->manifest_detail.duplicates.empty()) result["duplicate_modules"] = recovery->manifest_detail.duplicates;
    result["metadata_code"] = static_cast<int>(recovery->metadata);
    result["history_code"] = static_cast<int>(recovery->history.code);
    result["cut_code"] = static_cast<int>(recovery->cut);
  }
  if(auto* module = std::get_if<PassiveModuleFault>(&fault->evidence)) {
    result["module"] = module->module;
    result["module_stage"] = static_cast<int>(module->stage);
    if(auto* manifest = std::get_if<p::manifest::Code>(&module->evidence)) result["manifest_code"] = static_cast<int>(*manifest);
    if(auto* domain = std::get_if<PassiveDomainFailure>(&module->evidence)) {
      result["module_code"] = domain->code;
      result["module_item"] = domain->index;
      result["storage_code"] = static_cast<int>(domain->storage.code);
      result["storage_extent"] = static_cast<int>(domain->storage.extent);
      result["system"] = domain->storage.system;
      result["storage_cleanup"] = domain->storage.cleanup;
    }
    if(auto* storage = std::get_if<p::Failure>(&module->evidence)) {
      result["storage_code"] = static_cast<int>(storage->code);
      result["storage_extent"] = static_cast<int>(storage->extent);
      result["system"] = storage->system;
      result["storage_cleanup"] = storage->cleanup;
    }
    if(auto* transaction = std::get_if<p::snapshot_transaction::Code>(&module->evidence)) result["transaction_code"] = static_cast<int>(*transaction);
  }
  if(auto* archive = std::get_if<MemoryArchiveReconcileJoin>(&fault->evidence)) {
    result["archive_transport"] = static_cast<int>(archive->transport.code);
    result["archive_checkpoint"] = static_cast<int>(archive->checkpoint.code);
    if(archive->archive) {
      result["archive_stage"] = static_cast<int>(archive->archive->stage);
      result["archive_code"] = static_cast<int>(archive->archive->receipt.code);
      result["archive_extent"] = static_cast<int>(archive->archive->receipt.extent);
    }
  }
  return result;
}
Json usage_report(m::usage::Report value) {
  Json result = Json::object();
#define PAL_USAGE_TEXT(field) result[#field] = std::move(value.field);
#define PAL_USAGE_UINT(field) result[#field] = value.field;
#define PAL_USAGE_BOOL(field) result[#field] = value.field;
#define PAL_USAGE_DOUBLE(field) result[#field] = value.field;
#define PAL_USAGE_STRINGS(field) result[#field] = std::move(value.field);
#include "pal_native/model_usage_report.def"
#undef PAL_USAGE_TEXT
#undef PAL_USAGE_UINT
#undef PAL_USAGE_BOOL
#undef PAL_USAGE_DOUBLE
#undef PAL_USAGE_STRINGS
  return result;
}
Json usage_json(std::optional<m::usage::Snapshot> value) {
  if(!value) return nullptr;
  Json rows = Json::array();
  for(auto& row : value->by_endpoint) rows.push_back(usage_report(std::move(row)));
  return {{"scope", std::move(value->scope)},
          {"started_at", std::move(value->started_at)},
          {"total", usage_report(std::move(value->total))},
          {"by_endpoint", std::move(rows)}};
}
Json status_json(DialogueStatus value) {
  auto available = value.usage.has_value();
  return {{"event", "status"},
          {"activity", std::move(value.activity)},
          {"active_turns", value.active_turns},
          {"endpoint", value.endpoint ? Json(std::move(*value.endpoint)) : Json(nullptr)},
          {"effort", value.effort ? Json(std::move(*value.effort)) : Json(nullptr)},
          {"queued_messages", value.queued_messages ? Json(*value.queued_messages) : Json(nullptr)},
          {"queue_scope", value.queued_messages ? "buffered_local_messages" : "unobserved"},
          {"usage", usage_json(std::move(value.usage))},
          {"usage_status", available ? "joined_human_model_submissions" : "unavailable"}};
}
// This consumer registers only the exact outstanding native receipt fd.
// Stack ABI pointers are scoped to uv_run and physically joined by uv_close.
Json identity_response(identity::ServiceReply value) {
  auto failure = [](identity::StorageReply status) {
    return Json{{"type", "response"},
                {"ok", false},
                {"error",
                 {{"kind", "sidecar"},
                  {"message", "Native identity configuration refused"},
                  {"details",
                   {{"storage_code", static_cast<int>(status.code)},
                    {"sqlite_code", status.sqlite_code},
                    {"cleanup_code", status.cleanup_code},
                    {"extent", static_cast<int>(status.extent)}}}}}};
  };
  if(!value.storage) return failure(std::move(value.storage));
  auto representation_failure = [] {
    // The projection may already have been refreshed. Do not label loss
    // of an unrepresentable response as a failed or rolled-back refresh.
    return Json{{"type", "response"},
                {"ok", false},
                {"error",
                 {{"kind", "sidecar"},
                  {"message", "Native identity projection is available but its response cannot be represented"},
                  {"details", {{"projection_available", true}, {"prompt_activation", "next_committed_compact_epoch"}}}}}};
  };
  auto snapshot = identity::snapshot_json(std::move(value.snapshot));
  if(!snapshot) return representation_failure();
  auto parsed = ir::parse_json(*snapshot);
  auto* state = std::get_if<Json>(&parsed);
  // The existing MessagePack RPC cannot represent arbitrary JSON integers
  // beyond its int64/uint64 domain. Refuse rather than lose precision.
  if(!state || !state->is_object()) return representation_failure();
  return {{"type", "response"},
          {"ok", true},
          {"result",
           {{"status", "ok"},
            {"activation", "live"},
            {"refresh_scope", "resident_projection"},
            {"startup_pinned_fields", Json::array()},
            {"compact_pinned_fields", {"display_name", "core_policy", "language", "tone", "vibe", "preferences"}},
            {"prompt_activation", "next_committed_compact_epoch"},
            {"state", std::move(*state)}}}};
}
Json configuration_response(ConfigurationReply reply) {
  if(auto* failure = std::get_if<configuration::Fault>(&reply))
    return {{"type", "response"},
            {"ok", false},
            {"error",
             {{"kind", "sidecar"},
              {"message", "Native configuration route refused"},
              {"details",
               {{"stage", static_cast<int>(failure->stage)},
                {"module_code", static_cast<int>(failure->module)},
                {"port_code", static_cast<int>(failure->port)}}}}}};

  if(auto* identity_value = std::get_if<identity::ServiceReply>(&reply)) return identity_response(std::move(*identity_value));
  if(auto* failure = std::get_if<identity::ReadFailure>(&reply)) {
    Json details{{"transport_code", static_cast<int>(failure->transport.code)},
                 {"system", failure->transport.system},
                 {"cleanup", failure->transport.cleanup},
                 {"physical_joined", failure->joined.has_value()}};
    if(failure->joined) {
      details["storage_code"] = static_cast<int>(failure->joined->code);
      details["sqlite_code"] = failure->joined->sqlite_code;
      details["storage_cleanup"] = failure->joined->cleanup_code;
    }
    return {{"type", "response"},
            {"ok", false},
            {"error", {{"kind", "sidecar"}, {"message", "Native identity lane receipt failed"}, {"details", std::move(details)}}}};
  }
  if(auto* cache = std::get_if<m::cache_configuration::Receipt>(&reply)) {
    auto failure = [&](std::string_view message) -> Json {
      return {{"type", "response"},
              {"ok", false},
              {"error",
               {{"kind", "sidecar"},
                {"message", message},
                {"details",
                 {{"storage_code", static_cast<int>(cache->storage.code)},
                  {"sqlite_code", cache->storage.sqlite_code},
                  {"cleanup_code", cache->storage.cleanup_code},
                  {"extent", static_cast<int>(cache->storage.extent)}}}}}};
    };
    if(!cache->storage || !cache->current) return failure("Native cache configuration refused");
    auto view = std::move(*cache->current);
    auto number = [](std::string text) -> std::optional<std::uint64_t> {
      std::uint64_t result{};
      auto parsed = std::from_chars(text.data(), text.data() + text.size(), result);
      if(parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) return {};
      return result;
    };
    auto lead = number(std::move(view.lead_seconds)), minimum = number(std::move(view.min_prefix_tokens));
    if(!lead || !minimum) return failure("Cache configuration values exceed local presentation range");
    return {{"type", "response"},
            {"ok", true},
            {"result",
             {{"status", "ok"},
              {"activation", "on_start"},
              {"state",
               {{"mode", view.mode == m::cache_configuration::Mode::keep_alive ? "keep-alive" : "reminder"},
                {"enabled", view.enabled},
                {"lead_seconds", *lead},
                {"min_prefix_tokens", *minimum}}},
              {"timer_owner", "not_mounted"}}}};
  }
  if(auto* inspection = std::get_if<MemoryInspectionReceipt>(&reply)) {
    namespace l3 = memory::l3_inventory;
    auto refused = [](std::string message, Json details) -> Json {
      return {{"type", "response"}, {"ok", false}, {"error", {{"kind", "sidecar"}, {"message", std::move(message)}, {"details", std::move(details)}}}};
    };
    if(auto* failure = std::get_if<l3::InspectionFailure>(&inspection->outcome))
      return refused("Native memory inventory lane receipt failed", {{"transport_code", static_cast<int>(failure->transport.code)},
                                                                     {"system", failure->transport.system},
                                                                     {"cleanup", failure->transport.cleanup},
                                                                     {"physical_joined", failure->joined.has_value()}});
    auto outcome = std::get<l3::Outcome>(std::move(inspection->outcome));
    if(auto* fault = std::get_if<l3::Fault>(&outcome))
      return refused("Native memory inventory refused",
                     {{"stage", static_cast<int>(fault->stage)}, {"system", fault->system}, {"sqlite", fault->sqlite}, {"cleanup", fault->cleanup}});
    // This graph owns storage, not an embedding plugin instance. Never
    // invent health, a mounted provider, or an active model tool route.
    Json state;
    if(inspection->query == ConfigurationQuery::memory_providers) {
      if(!std::holds_alternative<l3::ProviderSnapshot>(outcome)) return refused("Native memory receipt kind mismatch", Json::object());
      state = {{"active_provider_id", nullptr},
               {"committed_provider_id", "sqlite_vec_l3"},
               {"items", Json::array({Json{{"provider_id", "sqlite_vec_l3"}, {"mounted", false}}})}};
    } else {
      auto* value = std::get_if<l3::Snapshot>(&outcome);
      if(!value) return refused("Native memory receipt kind mismatch", Json::object());
      auto snapshot = std::move(*value);
      auto migration = ir::parse_json(snapshot.migration);
      auto* view = std::get_if<Json>(&migration);
      if(!view || !view->is_object()) return refused("Memory migration diagnostics exceed local presentation range", Json::object());
      state = {{"provider_id", "sqlite_vec_l3"},
               {"mounted", false},
               {"read_only", true},
               {"source", "resident_storage"},
               {"generation_id", std::move(snapshot.generation)},
               {"embedding_identity", memory_presentation::embedding_identity(std::move(snapshot.embedding_identity))},
               {"inventory", memory_presentation::inventory(std::move(snapshot.counts))},
               {"migration", std::move(*view)}};
    }
    return {{"type", "response"}, {"ok", true}, {"result", {{"status", "ok"}, {"activation", "live"}, {"state", std::move(state)}}}};
  }
  if(auto* status = std::get_if<control::RegistryStatus>(&reply)) {
    if(status->code != execution::GateCode::ok)
      return {{"type", "response"},
              {"ok", false},
              {"error",
               {{"kind", "sidecar"},
                {"message", "Native control catalogue unavailable"},
                {"details", {{"code", static_cast<int>(status->code)}, {"generation", status->generation}}}}}};
    auto count = status->commands.size();
    return {{"type", "response"},
            {"ok", true},
            {"result",
             {{"status", "ok"},
              {"activation", "live"},
              {"state",
               {{"command_count", count},
                {"alias_count", status->alias_count},
                {"commands", std::move(status->commands)},
                {"source", "resident_control_registry"}}}}}};
  }
  return {{"type", "response"}, {"ok", false}, {"error", {{"kind", "sidecar"}, {"message", "Native configuration owner unavailable"}}}};
}
enum class SocketStartCode { ok, human_socket, configuration_socket, signals };
class Consumer final : public DialogueJoiner {
  uv_loop_t loop_{};
  bool ready_ = uv_loop_init(&loop_) == 0;
  std::optional<DialogueIngress> ingress_;
  std::unique_ptr<LocalHumanSocket> socket_;
  std::optional<LocalHubFailure> human_hub_start_, human_hub_close_;
  std::unique_ptr<LocalConfigurationSocket> configuration_;
  bool configuration_ok_ = true;
  struct StopWatch {
    uv_signal_t handle{};
    bool initialized = false, joined = false;
  };
  std::array<StopWatch, 2> signals_;
  bool stopping_ = false;
  std::optional<HumanReplyRoute> presentation_route_;
  std::string preview_prefix_;
  bool preview_paused_ = false, presentation_ok_ = true;
  struct SidePresentation {
    HumanReplyRoute route;
    std::string request;
    std::string prefix;
    bool paused = false;
    std::optional<DialogueWait> wait;
  };
  std::optional<SidePresentation> side_;
  void complete_side(HumanReply);

  void collect_socket_receipts() {
    if(!socket_) return;
    while(auto receipt = socket_->take_delivery()) presentation_ok_ = delivery_diagnostic(std::move(*receipt)) && presentation_ok_;
  }
  bool service_configuration(ConfigurationPort& owner) {
    if(!configuration_ || stopping_ || !configuration_ok_) return false;
    // Bounded work per owner-loop service opportunity. The separate
    // listener has no path into model, History or human command dispatch.
    for(unsigned i = 0; i < 8; ++i) {
      auto input = configuration_->take();
      if(auto* request = std::get_if<LocalConfigurationMessage>(&input)) {
        auto response =
            configuration_response(request->cache ? owner.cache_configuration(std::move(*request->cache), *this) : owner.configuration(request->query, *this));
        auto receipt = configuration_->deliver(request->route, std::move(request->request_id), std::move(response));
        configuration_ok_ = delivery_diagnostic(std::move(receipt)) && configuration_ok_;
      } else if(auto* received = std::get_if<LocalDeliveryReceipt>(&input)) {
        configuration_ok_ = delivery_diagnostic(std::move(*received)) && configuration_ok_;
      } else if(auto* admission = std::get_if<LocalDeliveryAdmission>(&input)) {
        configuration_ok_ = delivery_diagnostic(std::move(*admission)) && configuration_ok_;
      } else {
        auto code = std::get<LocalSocketError>(input);
        if(code == LocalSocketError::pending) return configuration_->ready();
        if(code == LocalSocketError::listener_failed || code == LocalSocketError::stopped) {
          configuration_ok_ = false;
          stopping_ = true;
          return false;
        }
      }
    }
    return true;
  }
  void preview_at(HumanReplyRoute route, std::string& prefix, bool& paused, std::string text) {
    if(!socket_ || paused || text.empty()) return;
    collect_socket_receipts();
    constexpr std::size_t limit = 16 * 1024 * 1024;
    if(text.size() > limit - prefix.size()) {
      paused = true;
      return;
    }
    auto admitted = socket_->present_delta(route, text);
    if(admitted.accepted()) prefix += text;
    // Optional previews stop at the first unavailable slice. The exact
    // canonical remainder is delivered only after the terminal.
    else paused = true;
  }
  void preview(std::string text, bool side) {
    if(side) {
      if(side_) preview_at(side_->route, side_->prefix, side_->paused, std::move(text));
    } else if(presentation_route_) preview_at(*presentation_route_, preview_prefix_, preview_paused_, std::move(text));
  }
  struct Waiter {
    int status = 0;
    bool closed = false;
  };
  bool service_immediate(DialogueOwner& owner, DialogueTicket ticket, HumanSideIngress* ingress, bool side_only) {
    if(stopping_ || !socket_ || (!presentation_route_ && !side_)) return false;
    auto interrupt_allowed = ticket.operation == DialogueOperation::preflight || ticket.operation == DialogueOperation::prepare ||
                             ticket.operation == DialogueOperation::submit_generation || ticket.operation == DialogueOperation::accept_draft ||
                             ticket.operation == DialogueOperation::open || ticket.operation == DialogueOperation::observe ||
                             ticket.operation == DialogueOperation::join;
    if(auto request = socket_->take_immediate(interrupt_allowed, ingress && !side_ && !side_only)) {
      if(request->command == HumanImmediateControl::side_question) {
        // The mailbox has admitted a distinct, exact peer route. Only
        // the scoped human text contract can start this operation.
        side_.emplace(SidePresentation{request->message.envelope.route, std::move(request->message.request_id)});
        auto opening = ingress->begin(owner, {std::move(request->message.envelope.text), side_->route.scope});
        if(auto* step = std::get_if<DialogueStep>(&opening)) {
          if(auto* wait = std::get_if<DialogueWait>(step)) side_->wait.emplace(std::move(*wait));
          else complete_side(human_text_result(std::move(*step)));
        } else if(auto* failure = std::get_if<HumanFailed>(&opening)) complete_side(std::move(*failure));
        else complete_side(std::get<HumanRefused>(std::move(opening)));
        return true;
      }
      std::vector<Json> frames;
      if(request->command == HumanImmediateControl::status) {
        auto result = owner.status();
        if(auto* refused = std::get_if<DialogueFault>(&result))
          frames.push_back({{"type", "error"}, {"finish_reason", "error"}, {"error_text", fault_json(*refused).dump()}});
        else {
          auto view = std::get<DialogueStatus>(std::move(result));
          view.queued_messages = socket_->buffered_messages();
          frames.push_back({{"type", "text_delta"}, {"text", status_json(std::move(view)).dump()}});
          frames.push_back({{"type", "done"}, {"finish_reason", "stop"}});
        }
      } else {
        auto stopped = owner.stop(ticket);
        if(stopped) frames.push_back({{"type", "error"}, {"finish_reason", "error"}, {"error_text", fault_json(stopped).dump()}});
        else {
          frames.push_back({{"type", "text_delta"}, {"text", "Interrupt requested for the current turn."}});
          frames.push_back({{"type", "done"}, {"finish_reason", "stop"}});
          if(side_only && side_) side_->paused = true;
          else preview_paused_ = true;
        }
      }
      auto admission = socket_->deliver_immediate(request->message.envelope.route, std::move(request->message.request_id), std::move(frames));
      presentation_ok_ = delivery_diagnostic(std::move(admission)) && presentation_ok_;
      return true;
    }
    return false;
  }
  static void receipt_closed(uv_handle_t* handle) noexcept { static_cast<Waiter*>(handle->data)->closed = true; }
  // One physical watch per independent exact receipt. Releasing a local
  // watch does not consume or cancel the owner ticket; a later join may
  // rearm it, including if its eventfd became readable in the meantime.
  class ReceiptWatch {
    uv_loop_t* loop_;
    uv_poll_t handle_{};
    Waiter waiter_{};
    bool initialized_ = false;

  public:
    explicit ReceiptWatch(uv_loop_t* loop) : loop_(loop) {}
    ReceiptWatch(ReceiptWatch const&) = delete;
    ~ReceiptWatch() {
      if(!initialized_) return;
      if(!uv_is_closing(reinterpret_cast<uv_handle_t*>(&handle_))) {
        if(uv_poll_stop(&handle_)) std::terminate();
        uv_close(reinterpret_cast<uv_handle_t*>(&handle_), receipt_closed);
      }
      while(!waiter_.closed)
        if(!uv_run(loop_, UV_RUN_ONCE) && !waiter_.closed) std::terminate();
    }
    [[nodiscard]] bool active() const noexcept { return initialized_; }
    [[nodiscard]] bool ready() const noexcept { return initialized_ && waiter_.closed; }
    [[nodiscard]] int arm(int fd) {
      if(initialized_ || fd < 0) return UV_EINVAL;
      waiter_ = {};
      if(auto code = uv_poll_init(loop_, &handle_, fd)) return code;
      initialized_ = true;
      handle_.data = &waiter_;
      auto code = uv_poll_start(&handle_, UV_READABLE, [](uv_poll_t* handle, int status, int) {
        auto* waiter = static_cast<Waiter*>(handle->data);
        auto stopped = uv_poll_stop(handle);
        waiter->status = status ? status : stopped;
        uv_close(reinterpret_cast<uv_handle_t*>(handle), receipt_closed);
      });
      if(code) {
        waiter_.status = code;
        uv_close(reinterpret_cast<uv_handle_t*>(&handle_), receipt_closed);
      }
      return code;
    }
    [[nodiscard]] int take() {
      if(!ready()) return UV_EINVAL;
      initialized_ = false;
      return waiter_.status;
    }
  };

public:
  Consumer() = default;
  Consumer(Consumer const&) = delete;
  ~Consumer() {
    if(!close_input()) std::fputs("native dialogue input cleanup failed\n", stderr);
    if(ready_ && uv_loop_close(&loop_)) {
      std::fputs("native dialogue libuv loop not physically closed\n", stderr);
      std::terminate();
    }
  }
  bool start_input() {
    if(!ready_ || ingress_) return false;
    ingress_.emplace(&loop_);
    return ingress_->start(STDIN_FILENO);
  }
  bool close_input() noexcept {
    bool ok = configuration_ok_ && !human_hub_close_;
    if(configuration_) {
      ok = configuration_->close() && ok;
      configuration_.reset();
    }
    if(socket_) {
      human_hub_close_ = socket_->close();
      ok = !human_hub_close_ && ok;
      socket_.reset();
    }
    if(ingress_) {
      ok = ingress_->close() && ok;
      ingress_.reset();
    }
    for(auto& signal : signals_) {
      if(!signal.initialized) continue;
      if(uv_signal_stop(&signal.handle)) ok = false;
      signal.handle.data = &signal;
      uv_close(reinterpret_cast<uv_handle_t*>(&signal.handle), [](uv_handle_t* h) { static_cast<StopWatch*>(h->data)->joined = true; });
    }
    for(auto& signal : signals_) {
      if(!signal.initialized) continue;
      while(!signal.joined)
        if(!uv_run(&loop_, UV_RUN_ONCE) && !signal.joined) std::terminate();
      signal.initialized = false;
    }
    return ok;
  }
  SocketStartCode start_socket(std::string root) {
    if(!ready_ || ingress_ || socket_) return SocketStartCode::human_socket;
    socket_ = std::make_unique<LocalHumanSocket>(&loop_);
    human_hub_start_ = socket_->start(root);
    if(human_hub_start_) return SocketStartCode::human_socket;
    configuration_ = std::make_unique<LocalConfigurationSocket>(&loop_);
    if(!configuration_->start(std::move(root))) return SocketStartCode::configuration_socket;
    constexpr std::array<int, 2> kinds{SIGINT, SIGTERM};
    for(std::size_t i = 0; i < signals_.size(); ++i) {
      auto& signal = signals_[i];
      if(uv_signal_init(&loop_, &signal.handle)) return SocketStartCode::signals;
      signal.initialized = true;
      signal.handle.data = this;
      if(uv_signal_start(&signal.handle, [](uv_signal_t* h, int) { static_cast<Consumer*>(h->data)->stopping_ = true; }, kinds[i]))
        return SocketStartCode::signals;
    }
    return SocketStartCode::ok;
  }
  [[nodiscard]] std::optional<LocalHubFailure> human_hub_start() const noexcept { return human_hub_start_; }
  [[nodiscard]] std::optional<LocalHubFailure> human_hub_close() const noexcept { return human_hub_close_; }
  LocalSocketInput next_socket(ConfigurationPort& owner) {
    if(!socket_) return LocalSocketError::listener_failed;
    for(;;) {
      if(stopping_) return configuration_ok_ ? LocalSocketError::stopped : LocalSocketError::listener_failed;
      auto more_configuration = service_configuration(owner);
      if(!configuration_ok_) return LocalSocketError::listener_failed;
      if(stopping_) return LocalSocketError::stopped;
      auto next = socket_->take();
      auto* status = std::get_if<LocalSocketError>(&next);
      if(!status || *status == LocalSocketError::listener_failed) return next;
      if(*status == LocalSocketError::again || more_configuration || socket_->ready() || (configuration_ && configuration_->ready())) {
        // Buffered administrative frames must not starve physical
        // outbox or stop callbacks while the adapter has more work.
        uv_run(&loop_, UV_RUN_NOWAIT);
        continue;
      }
      // The listener callback can pause the last active watcher. Retry
      // the owner-side accept before interpreting loop idleness.
      if(!uv_run(&loop_, UV_RUN_ONCE) && !uv_loop_alive(&loop_)) {
        auto after = socket_->take();
        if(auto* code = std::get_if<LocalSocketError>(&after); code && *code == LocalSocketError::pending && !uv_loop_alive(&loop_))
          return LocalSocketError::listener_failed;
        if(!std::holds_alternative<LocalSocketError>(after) || std::get<LocalSocketError>(after) == LocalSocketError::listener_failed) return after;
      }
    }
  }
  std::optional<std::size_t> buffered_messages() const { return socket_ ? std::optional<std::size_t>(socket_->buffered_messages()) : std::nullopt; }
  bool begin_presentation(HumanReplyRoute route) {
    if(!socket_ || presentation_route_ || !route.scope || !route.request) return false;
    presentation_route_ = route;
    preview_prefix_.clear();
    preview_paused_ = false;
    presentation_ok_ = true;
    return true;
  }
  std::pair<std::string, bool> finish_presentation() {
    collect_socket_receipts();
    presentation_route_.reset();
    return {std::move(preview_prefix_), presentation_ok_};
  }
  LocalDeliveryAdmission deliver(HumanReplyRoute route, std::string request, std::vector<Json> frames) {
    return socket_ ? socket_->deliver(route, std::move(request), std::move(frames)) : LocalDeliveryAdmission{LocalDeliveryCode::wrong_route, route};
  }
  bool drain_socket() {
    if(!socket_) return true;
    bool ok = configuration_ok_;
    auto collect = [&] {
      while(auto receipt = socket_->take_delivery()) ok = delivery_diagnostic(std::move(*receipt)) && ok;
      if(configuration_)
        while(auto receipt = configuration_->take_delivery()) ok = delivery_diagnostic(std::move(*receipt)) && ok;
    };
    auto pending = [&] { return socket_->output_pending() || (configuration_ && configuration_->output_pending()); };
    for(;;) {
      collect();
      if(!pending()) return ok;
      if(!uv_run(&loop_, UV_RUN_ONCE)) {
        collect();
        if(pending()) return false;
      }
    }
  }
  InputLine next_input() {
    if(!ingress_) return InputEnd::invalid;
    for(;;) {
      auto value = ingress_->take();
      if(!std::holds_alternative<InputPending>(value)) return value;
      if(!uv_run(&loop_, UV_RUN_ONCE)) {
        auto terminal = ingress_->take();
        return std::holds_alternative<InputPending>(terminal) ? InputLine(InputEnd::invalid) : terminal;
      }
    }
  }
  int wait_identity(int fd) override {
    if(!ready_ || fd < 0) return UV_EINVAL;
    ReceiptWatch watch(&loop_);
    if(auto code = watch.arm(fd)) return code;
    // The storage domain owns its SQLite lane. Only join its physical
    // wake; do not reenter that owner or consume another receipt here.
    while(!watch.ready()) {
      if(!uv_run(&loop_, UV_RUN_ONCE) && !watch.ready()) std::terminate();
      collect_socket_receipts();
    }
    return watch.take();
  }
  std::optional<DialogueStep> finish(DialogueOwner& owner, DialogueStep step) override { return join(owner, std::move(step), {}); }
  std::optional<DialogueStep> finish_with_configuration(DialogueOwner& owner, DialogueStep step, ConfigurationPort& configuration) override {
    return join(owner, std::move(step), std::ref(configuration));
  }
  std::optional<DialogueStep> finish_text_with_configuration(DialogueOwner& owner, DialogueStep step, HumanSideIngress& ingress,
                                                             ConfigurationPort& configuration) override {
    return join(owner, std::move(step), std::ref(configuration), socket_ ? &ingress : nullptr);
  }
  std::optional<DialogueStep> finish_side_with_configuration(DialogueOwner& owner, DialogueStep step, ConfigurationPort& configuration) override {
    return join(owner, std::move(step), std::ref(configuration), nullptr, true);
  }
  // After a durable ordinary terminal, the remaining side ticket is
  // still owned by DialogueOwner, not by its now-finished human call.
  bool drain_side(HumanDialogueHost& host) {
    if(!side_) return true;
    if(!side_->wait) return false;
    auto wait = std::move(*side_->wait);
    side_->wait.reset();
    auto result = host.finish_side(*this, std::move(wait));
    complete_side(std::move(result));
    return presentation_ok_;
  }
  std::optional<DialogueStep> join(DialogueOwner& owner, DialogueStep step, std::optional<std::reference_wrapper<ConfigurationPort>> configuration,
                                   HumanSideIngress* ingress = nullptr, bool side_only = false) {
    if(!ready_) return {};
    ReceiptWatch main_watch(&loop_), side_watch(&loop_);
    for(;;) {
      if(auto* opened = std::get_if<DialogueOpened>(&step)) {
        if(!side_only) (void)service_immediate(owner, opened->ticket, nullptr, false);
        step = owner.preflight(opened->ticket);
        continue;
      }
      if(auto* prepared = std::get_if<DialoguePrepared>(&step)) {
        // Preparation is a joined read-only operation. At this explicit
        // boundary the enclosing human turn may latch one already-buffered
        // interrupt before consuming its own submission receipt.
        if(!side_only) (void)service_immediate(owner, prepared->ticket, ingress, false);
        step = owner.submit(prepared->ticket);
        continue;
      }
      if(auto* draft = std::get_if<DialogueDraft>(&step)) {
        if(!side_only) (void)service_immediate(owner, draft->ticket, ingress, false);
        step = owner.accept(draft->ticket);
        continue;
      }
      if(auto* closing = std::get_if<DialogueCloseReady>(&step)) {
        step = owner.close_turn(closing->ticket);
        continue;
      }
      auto* wait = std::get_if<DialogueWait>(&step);
      if(!wait) break;
      if(!main_watch.active()) {
        if(wait->delta) {
          preview(std::move(wait->delta->text), side_only);
          wait->delta.reset();
        }
        if(main_watch.arm(wait->fd)) return {};
      }
      bool side_progress = false;
      if(!side_only && side_ && side_->wait) {
        auto* pending = &*side_->wait;
        if(!side_watch.active()) {
          if(pending->delta) {
            preview(std::move(pending->delta->text), true);
            pending->delta.reset();
          }
          if(side_watch.arm(pending->fd)) return {};
        }
        if(side_watch.ready()) {
          if(side_watch.take()) return {};
          side_progress = true;
          auto next = owner.advance(pending->ticket);
          if(auto* wait = std::get_if<DialogueWait>(&next)) side_->wait.emplace(std::move(*wait));
          else complete_side(human_text_result(std::move(next)));
        }
      }
      if(main_watch.ready()) {
        if(main_watch.take()) return {};
        step = owner.advance(wait->ticket);
        continue;
      }
      if(side_progress) continue;
      // The callbacks only mark physical readiness; owner steps are
      // consumed here. Configuration may itself drive libuv, so
      // recheck both watches before sleeping.
      auto more_configuration = configuration && service_configuration(configuration->get());
      if(main_watch.ready() || side_watch.ready()) continue;
      auto more_human = service_immediate(owner, wait->ticket, ingress, side_only);
      if(main_watch.ready() || side_watch.ready() || more_human) {
        uv_run(&loop_, UV_RUN_NOWAIT);
        collect_socket_receipts();
        continue;
      }
      if(!uv_run(&loop_, more_configuration ? UV_RUN_NOWAIT : UV_RUN_ONCE) && !main_watch.ready() && !side_watch.ready()) {
        std::fputs("native dialogue receipt watch not joined\n", stderr);
        std::terminate();
      }
      collect_socket_receipts();
    }
    return step;
  }
};
enum class DisplayKind { reply, control, reset_offer, model_advice, interrupted, failure };
struct DisplayEvent {
  DisplayKind kind;
  Json body;
};
using EventSink = std::function<bool(DisplayKind, Json)>;
bool turn_result(EventSink const& output, DialogueTurn value) {
  if(value.transient) {
    const bool clean = !value.cleanup && !value.persistence && !value.outstanding_stream && !value.memory_closed && !value.checkpoint;
    if(clean && value.cancelled && !value.failure && (value.joined || value.extent == m::Extent::not_submitted))
      return output(DisplayKind::interrupted, {{"event", "side_interrupted"}, {"extent", static_cast<int>(value.extent)}});
    if(clean && !value.failure && !value.cancelled && value.joined && value.response && value.extent == m::Extent::submitted) {
      std::string text;
      for(auto const& part : value.response->message.parts)
        if(auto* body = std::get_if<ir::Text>(&part)) text += body->text;
      return output(DisplayKind::reply, {{"event", "side_reply"}, {"text", std::move(text)}, {"checkpoint", nullptr}});
    }
    auto reported = output(DisplayKind::failure, {{"event", "side_failed"},
                                                  {"extent", static_cast<int>(value.extent)},
                                                  {"cancelled", value.cancelled},
                                                  {"failure", fault_json(value.failure)},
                                                  {"cleanup", fault_json(value.cleanup)}});
    return reported && clean;
  }
  if(value.cancelled && !value.failure && !value.cleanup && !value.persistence && value.memory_closed && !value.outstanding_stream && value.checkpoint &&
     (value.joined || value.extent == m::Extent::not_submitted))
    return output(DisplayKind::interrupted,
                  {{"event", "turn_interrupted"}, {"extent", static_cast<int>(value.extent)}, {"checkpoint", value.checkpoint->sequence}});
  if(value.failure || value.cleanup || value.persistence || value.cancelled || !value.memory_closed || !value.joined || value.outstanding_stream ||
     !value.checkpoint || !value.response || !value.history_accepted || value.extent != m::Extent::submitted) {
    auto reported =
        output(DisplayKind::failure, {{"event", "turn_failed"},
                                      {"extent", static_cast<int>(value.extent)},
                                      {"cancelled", value.cancelled},
                                      {"history_accepted", value.history_accepted},
                                      {"failure", fault_json(value.failure)},
                                      {"cleanup", fault_json(value.cleanup)},
                                      {"persistence", fault_json(value.persistence)},
                                      {"accounting_code", value.accounting_failure ? Json(static_cast<int>(*value.accounting_failure)) : Json(nullptr)},
                                      {"checkpoint", value.checkpoint ? Json(value.checkpoint->sequence) : Json(nullptr)}});
    return reported && !value.cleanup && !value.persistence && value.memory_closed && !value.outstanding_stream && value.checkpoint.has_value();
  }
  std::string text;
  for(auto const& part : value.response->message.parts)
    if(auto* body = std::get_if<ir::Text>(&part)) text += body->text;
  return output(DisplayKind::reply, {{"event", "reply"}, {"text", std::move(text)}, {"checkpoint", value.checkpoint->sequence}});
}
bool compact_result(EventSink const& output, DialogueCompactReport value) {
  auto sequence =
      value.checkpoint && value.checkpoint->transport.ok() && value.checkpoint->reply.failure.ok() ? Json(value.checkpoint->reply.sequence) : Json(nullptr);
  bool complete = compact_complete(value);
  Json event{{"event", complete ? "compacted" : "compact_failed"},
             {"checkpoint", std::move(sequence)},
             {"installed", value.installed},
             {"extent", static_cast<int>(value.extent)},
             {"ready", value.ready}};
  if(value.opaque_joins) event["opaque_joins"] = value.opaque_joins;
  if(!complete) {
    if(value.opaque_refusal) {
      event["opaque_refusal"] = {{"action", static_cast<int>(value.opaque_refusal->action)},
                                 {"target", value.opaque_refusal->target},
                                 {"diagnostic", value.opaque_refusal->diagnostic}};
    }
    if(value.opaque_budget) event["opaque_budget_code"] = static_cast<int>(value.opaque_budget->code);
    if(value.opaque_settlement) event["opaque_settlement"] = static_cast<int>(*value.opaque_settlement);
    if(value.outstanding_attempt) event["opaque_unsettled"] = true;
    event["failure"] = fault_json(value.failure);
    event["cleanup"] = fault_json(value.cleanup);
    if(value.accounting_failure) event["accounting_code"] = static_cast<int>(*value.accounting_failure);
    if(value.candidate_failure) event["candidate_code"] = static_cast<int>(value.candidate_failure->code);
    if(value.stage && value.stage->storage) {
      event["archive_code"] = static_cast<int>(value.stage->storage->code);
      event["archive_extent"] = static_cast<int>(value.stage->storage->extent);
    }
    if(value.reconciliation && value.reconciliation->archive) {
      event["reconciliation_stage"] = static_cast<int>(value.reconciliation->archive->stage);
      event["reconciliation_code"] = static_cast<int>(value.reconciliation->archive->receipt.code);
      event["reconciliation_extent"] = static_cast<int>(value.reconciliation->archive->receipt.extent);
    }
  }
  return output(complete ? DisplayKind::control : DisplayKind::failure, std::move(event)) && value.ready;
}
bool handoff_result(EventSink const& output, DialogueHandoffReport value) {
  auto checkpoint = value.compact && value.compact->checkpoint && value.compact->checkpoint->transport.ok() && value.compact->checkpoint->reply.failure.ok()
                        ? Json(value.compact->checkpoint->reply.sequence)
                        : Json(nullptr);
  auto* selection = value.selection ? &*value.selection : nullptr;
  if(value.ready && !value.failure && selection && selection->code == m::HostSelectionCode::ok && selection->settings_committed && selection->published &&
     selection->setting.view && checkpoint.is_number())
    return output(DisplayKind::control, {{"event", "selected"},
                                         {"endpoint", selection->setting.view->active.value_or("")},
                                         {"effort", selection->setting.view->effort},
                                         {"compact_checkpoint", std::move(checkpoint)}});
  Json result{{"event", "handoff_failed"}, {"ready", value.ready}, {"compact_checkpoint", std::move(checkpoint)}, {"failure", fault_json(value.failure)}};
  if(value.compact) {
    result["compact_installed"] = value.compact->installed;
    result["compact_extent"] = static_cast<int>(value.compact->extent);
    result["compact_failure"] = fault_json(value.compact->failure);
    result["compact_cleanup"] = fault_json(value.compact->cleanup);
    if(value.compact->candidate_failure) result["candidate_code"] = static_cast<int>(value.compact->candidate_failure->code);
  }
  if(value.reassessment && value.reassessment->assessment) result["still_requires_compact"] = value.reassessment->assessment->advice.compact_required;
  if(selection) {
    result["selection_code"] = static_cast<int>(selection->code);
    result["settings_committed"] = selection->settings_committed;
    result["settings_extent"] = static_cast<int>(selection->setting.storage.extent);
  }
  return output(DisplayKind::failure, std::move(result)) && value.ready;
}
bool reset_result(EventSink const& output, DialogueResetReport value) {
  Json event{{"event", value.ready ? "reset" : "reset_failed"},
             {"ready", value.ready},
             {"published", value.published},
             {"already_empty", value.already_empty},
             {"checkpoint", value.checkpoint ? Json(*value.checkpoint) : Json(nullptr)}};
  if(!value.ready) {
    event["fault"] = fault_json(value.failure);
    if(value.storage) {
      auto& storage = *value.storage;
      event["storage_phase"] = static_cast<int>(storage.phase);
      event["source_guard"] = static_cast<int>(storage.source_guard.code);
      event["source_release"] = static_cast<int>(storage.source_release.code);
      event["target_guard"] = static_cast<int>(storage.target_guard.code);
      event["target_release"] = static_cast<int>(storage.target_release.code);
      if(storage.prior) event["prior_archive_code"] = static_cast<int>(storage.prior->receipt.code);
      if(storage.staged) {
        event["archive_stage_code"] = static_cast<int>(storage.staged->code);
        event["archive_stage_extent"] = static_cast<int>(storage.staged->extent);
      }
      if(storage.targeted) {
        event["archive_target_code"] = static_cast<int>(storage.targeted->code);
        event["archive_target_extent"] = static_cast<int>(storage.targeted->extent);
      }
      if(storage.saved) {
        event["save_code"] = static_cast<int>(storage.saved->failure.code);
        event["save_extent"] = static_cast<int>(storage.saved->failure.extent);
      }
      if(storage.reconciled) {
        event["archive_code"] = static_cast<int>(storage.reconciled->receipt.code);
        event["archive_stage"] = static_cast<int>(storage.reconciled->stage);
        event["archive_extent"] = static_cast<int>(storage.reconciled->receipt.extent);
      }
    }
  }
  return output(value.ready ? DisplayKind::control : DisplayKind::failure, std::move(event)) && value.ready;
}
// CLI presentation is deliberately separate from the typed human
// session. No model/control admission or identity selection lives here.
enum class DisplayResult { more, quit, failed };
std::string_view refusal_name(HumanRefusal value) noexcept {
  switch(value) {
  case HumanRefusal::unknown_command:
    return "unknown_command";
  case HumanRefusal::no_confirmation:
    return "no_confirmation";
  case HumanRefusal::identity_profile:
    return "identity_profile";
  case HumanRefusal::effort:
    return "effort";
  case HumanRefusal::unknown_endpoint:
    return "unknown_endpoint";
  case HumanRefusal::switch_advice:
    return "switch_advice";
  case HumanRefusal::no_active_model:
    return "no_active_model";
  }
  std::terminate();
}
std::string_view error_stage(HumanError value) noexcept {
  switch(value) {
  case HumanError::status:
    return "status";
  case HumanError::not_ready:
    return "control_routes";
  case HumanError::invalid_input:
    return "stdin";
  case HumanError::timestamp:
    return "timestamp";
  case HumanError::handoff_prepare:
    return "handoff_prepare";
  case HumanError::selection_wait:
    return "selection_wait";
  case HumanError::selection_commit:
    return "selection_commit";
  case HumanError::compact_prepare:
    return "compact_prepare";
  case HumanError::compact_wait:
    return "compact_wait";
  case HumanError::compact_result:
    return "compact";
  case HumanError::effort_read:
    return "effort_read";
  case HumanError::catalogue_view:
    return "catalogue_view";
  case HumanError::epoch:
    return "epoch";
  case HumanError::fixed_prompt:
    return "fixed_prompt";
  case HumanError::turn_prepare:
    return "turn_prepare";
  case HumanError::turn_wait:
    return "turn_wait";
  case HumanError::turn:
    return "turn";
  case HumanError::reset_prepare:
    return "reset_prepare";
  case HumanError::reset_wait:
    return "reset_wait";
  case HumanError::refresh_wait:
    return "refresh_wait";
  case HumanError::pending_control:
    return "pending_control";
  }
  std::terminate();
}
DisplayResult rendered(bool ok) noexcept { return ok ? DisplayResult::more : DisplayResult::failed; }
bool render_control_fault(EventSink const& output, HumanControlEvidence const& evidence) {
  return !evidence.fault || output(DisplayKind::failure, {{"event", "control_fault"}, {"fault", fault_json(*evidence.fault)}});
}
DisplayResult present(EventSink const& output, HumanReply value) {
  return std::visit(
      [&output](auto item) -> DisplayResult {
        using T = decltype(item);
        if constexpr(std::is_same_v<T, HumanEmpty>) return DisplayResult::more;
        else if constexpr(std::is_same_v<T, HumanQuit>) return DisplayResult::quit;
        else if constexpr(std::is_same_v<T, DialogueStatus>) return rendered(output(DisplayKind::control, status_json(std::move(item))));
        else if constexpr(std::is_same_v<T, HumanCommandCatalog>) {
          Json commands = Json::array();
          for(auto& command : item.commands)
            commands.push_back({{"name", std::move(command.name)}, {"usage", std::move(command.usage)}, {"description", std::move(command.description)}});
          return rendered(output(DisplayKind::control, {{"event", "control_panel"}, {"commands", std::move(commands)}}));
        } else if constexpr(std::is_same_v<T, HumanInterruptIdle>)
          return rendered(output(DisplayKind::control, {{"event", "interrupt_idle"}, {"message", "No active turn to interrupt."}}));
        else if constexpr(std::is_same_v<T, HumanRefused>) {
          Json refusal{{"event", "refused"}, {"reason", refusal_name(item.reason)}};
          if(item.reason == HumanRefusal::no_active_model) refusal["message"] = "No active model. Select one with /model.";
          if(item.identity) {
            Json facts{{"invalid_profile", item.identity->invalid_profile}};
            if(item.identity->storage) facts["storage_code"] = static_cast<int>(*item.identity->storage);
            if(item.identity->extent) facts["storage_extent"] = static_cast<int>(*item.identity->extent);
            if(item.identity->sqlite) facts["sqlite_code"] = item.identity->sqlite;
            if(item.identity->cleanup) facts["cleanup_code"] = item.identity->cleanup;
            if(item.identity->transport) {
              auto failure = *item.identity->transport;
              facts["transport"] = {{"code", static_cast<int>(failure.code)},
                                    {"extent", static_cast<int>(failure.extent)},
                                    {"system", failure.system},
                                    {"cleanup", failure.cleanup}};
            }
            refusal["identity"] = std::move(facts);
          }
          return rendered(render_control_fault(output, item.evidence) && output(DisplayKind::failure, std::move(refusal)));
        } else if constexpr(std::is_same_v<T, HumanFailed>) {
          if(item.stage != HumanError::selection_commit && !render_control_fault(output, item.control)) return DisplayResult::failed;
          Json failure{{"event", "error"}, {"stage", error_stage(item.stage)}};
          if(item.fault) failure["fault"] = fault_json(item.fault);
          if(item.pending) failure["pending_code"] = static_cast<unsigned>(*item.pending);
          output(DisplayKind::failure, std::move(failure));
          return DisplayResult::failed;
        } else if constexpr(std::is_same_v<T, HumanCompactRefused>) {
          return rendered(output(DisplayKind::failure, {{"event", "compact_refused"}, {"fault", fault_json(item.fault)}}));
        } else if constexpr(std::is_same_v<T, HumanResetOffered>) {
          return rendered(output(DisplayKind::reset_offer, {{"event", "reset_confirmation"},
                                                            {"request_id", item.request_id},
                                                            {"checkpoint", item.sequence},
                                                            {"expires_in", 60},
                                                            {"confirm", "/reset confirm " + item.request_id},
                                                            {"message", "Reset working dialogue? Searchable history is preserved in the archive."}}));
        } else if constexpr(std::is_same_v<T, HumanResetRefused>) {
          return rendered(output(DisplayKind::failure, {{"event", "reset_refused"}, {"fault", fault_json(item.fault)}}));
        } else if constexpr(std::is_same_v<T, HumanRefreshSourceRefused>) {
          return rendered(output(DisplayKind::failure, {{"event", "model_refresh_refused"}, {"source_code", static_cast<int>(item.reason)}}));
        } else if constexpr(std::is_same_v<T, m::HostCatalogueRefreshReceipt>) {
          Json event{{"event", item.code == m::HostCatalogueRefreshCode::ok ? "model_refreshed" : "model_refresh_failed"},
                     {"code", static_cast<int>(item.code)},
                     {"generation", item.generation},
                     {"ready", item.ready},
                     {"published", item.published}};
          if(item.catalogue) {
            if(auto* published = std::get_if<m::HostCatalogReceipt>(&*item.catalogue)) {
              event["catalogue_code"] = static_cast<int>(published->code);
              event["added"] = std::move(published->added);
              event["removed"] = std::move(published->removed);
              event["refused"] = std::move(published->refused);
              event["transports_retired"] = published->transports_retired;
              event["keepalive_cleared"] = published->keepalive_cleared;
              if(published->failure) {
                event["effect_kind"] = static_cast<int>(published->failure->kind);
                event["effect_extent"] = static_cast<int>(published->failure->extent);
              }
            } else if(auto* refused = std::get_if<m::HostEndpointPolicyInventory>(&*item.catalogue)) {
              event["policy_code"] = static_cast<int>(refused->code);
              event["diagnostic"] = std::move(refused->diagnostic);
              event["field"] = static_cast<int>(refused->field);
              event["refused"] = std::move(refused->refused);
            }
          }
          if(item.storage) {
            event["storage_code"] = static_cast<int>(item.storage->code);
            event["storage_extent"] = static_cast<int>(item.storage->extent);
            event["storage_system"] = item.storage->sqlite_code;
            event["storage_cleanup"] = item.storage->cleanup_code;
          }
          if(item.selection) {
            event["endpoint"] = item.selection->active.value_or("");
            event["effort"] = item.selection->effort;
          }
          return rendered(output(item.code == m::HostCatalogueRefreshCode::ok ? DisplayKind::control : DisplayKind::failure, std::move(event)) && item.ready);
        } else if constexpr(std::is_same_v<T, HumanAdvice>) {
          auto* result = std::get_if<m::HostCatalogueSwitchReceipt>(&item.receipt.value);
          if(!result || !result->assessment) return DisplayResult::failed;
          Json advice{{"event", "advice"},
                      {"confirmable", item.direct},
                      {"compact_required", result->assessment->advice.compact_required},
                      {"fixed_fits", result->assessment->advice.fixed_fits}};
          if(item.compact) advice["compact_confirmable"] = true;
          return rendered(output(DisplayKind::model_advice, std::move(advice)));
        } else if constexpr(std::is_same_v<T, m::HostCatalogueEffortReadReceipt>) {
          Json entries = Json::array();
          for(auto const& entry : item.entries)
            entries.push_back({{"endpoint", entry.endpoint}, {"levels", entry.levels}, {"level", entry.effective.value_or("")}, {"updates", entry.updates}});
          return rendered(output(DisplayKind::control, {{"event", "effort_view"}, {"entries", std::move(entries)}}));
        } else if constexpr(std::is_same_v<T, m::HostCatalogueEffortReceipt>) {
          return rendered(output(DisplayKind::control, {{"event", "effort"}, {"level", item.setting.view->effort}}));
        } else if constexpr(std::is_same_v<T, m::HostCatalogueViewReceipt>) {
          Json entries = Json::array();
          for(auto const& entry : item.entries) entries.push_back({{"endpoint", entry.endpoint}, {"model", entry.model}, {"shape", entry.shape}});
          return rendered(output(DisplayKind::control, {{"event", "models"}, {"entries", std::move(entries)}, {"selected", item.selected.value_or("")}}));
        } else if constexpr(std::is_same_v<T, m::HostSelectionReceipt>) {
          return rendered(output(DisplayKind::control,
                                 {{"event", "selected"}, {"endpoint", item.setting.view->active.value_or("")}, {"effort", item.setting.view->effort}}));
        } else if constexpr(std::is_same_v<T, DialogueCompactReport>) return rendered(compact_result(output, std::move(item)));
        else if constexpr(std::is_same_v<T, DialogueHandoffReport>) return rendered(handoff_result(output, std::move(item)));
        else if constexpr(std::is_same_v<T, DialogueTurn>) return rendered(turn_result(output, std::move(item)));
        else if constexpr(std::is_same_v<T, DialogueResetReport>) return rendered(reset_result(output, std::move(item)));
      },
      std::move(value));
}
// Adapt presentation only. Native receipts and admission stay exactly
// the same for stdin and local TTY; the socket protocol sees no owner metadata.
std::vector<Json> socket_frames(std::vector<DisplayEvent> events, DisplayResult result, std::string prefix) {
  std::vector<Json> frames;
  bool failed = result == DisplayResult::failed, generated = false, interrupted = false;
  Json diagnostics = Json::array();
  for(auto& item : events) {
    auto& event = item.body;
    auto kind = item.kind;
    if(kind == DisplayKind::reply) {
      generated = true;
      auto text = std::move(event["text"].get_ref<std::string&>());
      if(!text.starts_with(prefix)) {
        failed = true;
        diagnostics.push_back({{"event", "presentation_prefix_mismatch"}});
      } else if(text.size() > prefix.size()) {
        text.erase(0, prefix.size());
        frames.push_back({{"type", "text_delta"}, {"text", std::move(text)}});
      }
      prefix.clear();
    } else if(kind == DisplayKind::reset_offer) {
      frames.push_back({{"type", "text_delta"}, {"text", event["message"].get<std::string>() + "\n" + event["confirm"].get<std::string>()}});
    } else if(kind == DisplayKind::model_advice) {
      auto text = event.dump();
      if(event.value("confirmable", false) || event.value("compact_confirmable", false)) text += "\nConfirm with /confirm.";
      frames.push_back({{"type", "text_delta"}, {"text", std::move(text)}});
    } else if(kind == DisplayKind::interrupted) {
      // The historical TTY protocol ends a clean interruption with
      // llm_error + llm_done(interrupted), never with a successful stop.
      interrupted = true;
      prefix.clear();
      frames.push_back({{"type", "llm_error"}, {"error_text", "interrupted"}});
    } else if(kind == DisplayKind::failure) {
      failed = true;
      diagnostics.push_back(std::move(event));
    } else {
      frames.push_back({{"type", "text_delta"}, {"text", event.dump()}});
    }
  }
  if(!prefix.empty() && !failed) {
    failed = true;
    diagnostics.push_back({{"event", "presentation_without_terminal"}});
  }
  if(failed)
    frames.push_back(
        {{"type", "error"}, {"finish_reason", "error"}, {"error_text", diagnostics.empty() ? "Native human request failed." : diagnostics.dump()}});
  else frames.push_back({{"type", generated || interrupted ? "llm_done" : "done"}, {"finish_reason", interrupted ? "interrupted" : "stop"}});
  return frames;
}
void Consumer::complete_side(HumanReply reply) {
  if(!side_) std::terminate();
  collect_socket_receipts();
  auto local = std::move(*side_);
  side_.reset();
  std::vector<DisplayEvent> events;
  auto shown = present(
      [&events](DisplayKind kind, Json event) {
        events.push_back({kind, std::move(event)});
        return true;
      },
      std::move(reply));
  auto admitted = socket_->deliver_immediate(local.route, std::move(local.request), socket_frames(std::move(events), shown, std::move(local.prefix)));
  presentation_ok_ = delivery_diagnostic(std::move(admitted)) && presentation_ok_;
}
int startup_error(HumanStartupFailure failure) {
  using Stage = HumanStartupStage;
  static constexpr std::string_view stages[] = {"root",
                                                "root_lock",
                                                "database",
                                                "deployment",
                                                "configuration",
                                                "identity",
                                                "identity_profile",
                                                "key",
                                                "restore_wait",
                                                "restore",
                                                "epoch",
                                                "secret_store",
                                                "settings",
                                                "catalogue",
                                                "timestamp",
                                                "selection",
                                                "control_routes",
                                                "endpoint_migration",
                                                "memory_inspection",
                                                "configuration_directory"};
  Json diagnostic{{"event", "error"}, {"stage", stages[static_cast<unsigned>(failure.stage)]}};
  if(auto* route = std::get_if<configuration::Fault>(&failure.evidence)) {
    diagnostic["configuration_stage"] = static_cast<int>(route->stage);
    diagnostic["module_code"] = static_cast<int>(route->module);
    diagnostic["port_code"] = static_cast<int>(route->port);
  } else if(auto* lock = std::get_if<RuntimeLeaseFailure>(&failure.evidence)) {
    diagnostic["lease_code"] = static_cast<int>(lock->code);
    diagnostic["system"] = lock->system;
    diagnostic["directory_cleanup"] = lock->directory_cleanup;
    diagnostic["package_cleanup"] = lock->cleanup.package;
    diagnostic["root_cleanup"] = lock->cleanup.root;
  } else if(auto* bundle = std::get_if<BundleFailure>(&failure.evidence)) {
    diagnostic["bundle_code"] = static_cast<int>(bundle->code);
    diagnostic["system"] = bundle->system;
    diagnostic["image"] = std::move(bundle->identity);
    diagnostic["image_cleanup"] = bundle->image_cleanup;
    diagnostic["directory_cleanup"] = bundle->directory_cleanup;
  } else if(auto* migration = std::get_if<EndpointMigrationFenceFailure>(&failure.evidence)) {
    diagnostic["migration_code"] = static_cast<int>(migration->code);
    diagnostic["system"] = migration->system;
  } else if(auto* cfg = std::get_if<config::DialogueConfigFailure>(&failure.evidence)) {
    Json fields = Json::array();
    for(auto const& item : cfg->diagnostics) fields.push_back({{"field", item.field}, {"code", static_cast<int>(item.code)}});
    diagnostic["config_code"] = static_cast<int>(cfg->code);
    diagnostic["load_code"] = static_cast<int>(cfg->source);
    diagnostic["line"] = cfg->line;
    diagnostic["column"] = cfg->column;
    diagnostic["fields"] = std::move(fields);
  } else if(auto* fault = std::get_if<DialogueFault>(&failure.evidence)) {
    if(failure.stage == Stage::settings || failure.stage == Stage::selection) emit({{"event", "control_fault"}, {"fault", fault_json(*fault)}});
    else diagnostic["fault"] = fault_json(*fault);
  } else if(auto* catalogue = std::get_if<m::HostPersistedCatalogueReceipt>(&failure.evidence)) {
    if(auto* refused = std::get_if<m::HostEndpointPolicyInventory>(catalogue)) {
      diagnostic["policy_code"] = static_cast<int>(refused->code);
      diagnostic["diagnostic"] = refused->diagnostic;
      diagnostic["refused"] = refused->refused;
      diagnostic["field"] = static_cast<int>(refused->field);
    } else if(auto* published = std::get_if<m::HostCatalogReceipt>(catalogue)) {
      diagnostic["catalogue_code"] = static_cast<int>(published->code);
      diagnostic["refused"] = published->refused;
    }
  }
  emit(std::move(diagnostic));
  if(failure.cleanup.configuration_directory) {
    auto route = *failure.cleanup.configuration_directory;
    emit({{"event", "error"},
          {"stage", "configuration_close"},
          {"configuration_stage", static_cast<int>(route.stage)},
          {"module_code", static_cast<int>(route.module)},
          {"port_code", static_cast<int>(route.port)}});
  }
  if(!failure.cleanup.controls_closed) error("control_close");
  if(!failure.cleanup.lease.ok())
    emit({{"event", "error"}, {"stage", "lease_close"}, {"package_cleanup", failure.cleanup.lease.package}, {"root_cleanup", failure.cleanup.lease.root}});
  if(!failure.cleanup.memory_inspection.ok())
    emit({{"event", "error"},
          {"stage", "memory_inspection_close"},
          {"system", failure.cleanup.memory_inspection.system},
          {"cleanup", failure.cleanup.memory_inspection.cleanup}});
  if(!failure.cleanup.dialogue.closed) emit({{"event", "error"}, {"stage", "close"}, {"fault", fault_json(failure.cleanup.dialogue.failure)}});
  return 1;
}
} // namespace

int run_dialogue(std::string root, std::optional<std::string> manifest, bool socket) {
  Consumer consumer;
  auto startup = HumanDialogueHost::open(root, std::move(manifest), consumer, socket);
  if(auto* failure = std::get_if<HumanStartupFailure>(&startup)) return startup_error(std::move(*failure));
  auto ready = std::get<HumanHostReady>(std::move(startup));
  auto session = [&]() -> int {
    if(socket) {
      switch(consumer.start_socket(std::move(root))) {
      case SocketStartCode::ok:
        break;
      case SocketStartCode::human_socket:
        if(auto fault = consumer.human_hub_start()) return local_hub_error("socket", *fault);
        return error("socket");
      case SocketStartCode::configuration_socket:
        return error("configuration_socket");
      case SocketStartCode::signals:
        return error("socket_signals");
      }
    }
    if(!emit({{"event", "ready"},
              {"restored", ready.restored.restored},
              {"checkpoint", ready.restored.sequence},
              {"endpoint", ready.selection.setting.view->active.value_or("")},
              {"effort", ready.selection.setting.view->effort}}))
      return 1;
    if(socket) {
      for(;;) {
        auto input = consumer.next_socket(*ready.host);
        if(auto* receipt = std::get_if<LocalDeliveryReceipt>(&input)) {
          if(!delivery_diagnostic(std::move(*receipt))) return 1;
          continue;
        }
        if(auto* admission = std::get_if<LocalDeliveryAdmission>(&input)) {
          if(!delivery_diagnostic(std::move(*admission))) return 1;
          continue;
        }
        auto* message = std::get_if<LocalSocketMessage>(&input);
        if(!message) return std::get<LocalSocketError>(input) == LocalSocketError::stopped ? 0 : error("socket_receive");
        if(!consumer.begin_presentation(message->envelope.route)) return error("socket_presentation");
        auto delivery = ready.host->consume(consumer, std::move(message->envelope));
        auto [prefix, presentation_ok] = consumer.finish_presentation();
        if(auto* status = std::get_if<DialogueStatus>(&delivery.reply)) status->queued_messages = consumer.buffered_messages();
        std::vector<DisplayEvent> events;
        auto shown = present(
            [&events](DisplayKind kind, Json event) {
              events.push_back({kind, std::move(event)});
              return true;
            },
            std::move(delivery.reply));
        auto admitted = consumer.deliver(delivery.route, std::move(message->request_id), socket_frames(std::move(events), shown, std::move(prefix)));
        auto delivered = delivery_diagnostic(std::move(admitted));
        auto side_drained = consumer.drain_side(*ready.host);
        if(!delivered || !presentation_ok || !side_drained) return 1;
        if(shown == DisplayResult::failed) return 1;
        if(shown == DisplayResult::quit) return 0;
      }
    }
    if(!consumer.start_input()) return error("stdin");
    // stdin is one admitted actor scope for this process. Correlation is
    // assigned by the adapter, not parsed out of human/model text.
    std::uint64_t request = 0;
    for(;;) {
      auto next = consumer.next_input();
      if(auto* end = std::get_if<InputEnd>(&next)) {
        if(*end == InputEnd::invalid) return error("stdin");
        break;
      }
      auto* text = std::get_if<std::string>(&next);
      if(!text) return error("stdin");
      HumanReplyRoute route{1, ++request};
      if(!route.request) return error("stdin_correlation");
      auto delivery = ready.host->consume(consumer, {route, std::move(*text)});
      if(delivery.route != route) return error("stdin_correlation");
      auto shown = present([](DisplayKind, Json value) { return emit(std::move(value)); }, std::move(delivery.reply));
      if(shown == DisplayResult::failed) return 1;
      if(shown == DisplayResult::quit) break;
    }
    return 0;
  }();
  auto output_drained = consumer.drain_socket();
  auto input_closed = consumer.close_input();
  auto closed = ready.host->close();
  if(closed.configuration_directory) {
    auto route = *closed.configuration_directory;
    emit({{"event", "error"},
          {"stage", "configuration_close"},
          {"configuration_stage", static_cast<int>(route.stage)},
          {"module_code", static_cast<int>(route.module)},
          {"port_code", static_cast<int>(route.port)}});
    return 1;
  }
  if(!closed.controls_closed) return error("control_close");
  if(!closed.memory_inspection.ok()) {
    emit(
        {{"event", "error"}, {"stage", "memory_inspection_close"}, {"system", closed.memory_inspection.system}, {"cleanup", closed.memory_inspection.cleanup}});
    return 1;
  }
  if(!closed.dialogue.closed) {
    emit({{"event", "error"}, {"stage", "close"}, {"fault", fault_json(closed.dialogue.failure)}});
    return 1;
  }
  if(!closed.lease.ok()) {
    emit({{"event", "error"}, {"stage", "lease_close"}, {"package_cleanup", closed.lease.package}, {"root_cleanup", closed.lease.root}});
    return 1;
  }
  if(!input_closed) {
    if(auto fault = consumer.human_hub_close()) return local_hub_error("socket_close", *fault);
    return error(socket ? "socket_close" : "stdin_close");
  }
  if(!output_drained) return error("socket_output_join");
  if(session != 0) return session;
  return emit({{"event", "closed"}}) ? 0 : 1;
}
#ifdef PAL_NATIVE_COMMON_TEXT
namespace {
class CommonTextTrace final : public Observer {
  std::atomic<bool> done_{false};

public:
  void observe(Trace const&) noexcept override {}
  void stopped() noexcept override {
    done_.store(true, std::memory_order_release);
    done_.notify_all();
  }
  void wait() noexcept { done_.wait(false, std::memory_order_acquire); }
};
class CommonTextService final : public LoopService {
  DialogueTextEffects& effects_;
  std::string root_;
  std::optional<std::string> deployment_;
  std::unique_ptr<HumanDialogueHost> host_;
  std::optional<std::uint64_t> ticket_;
  std::optional<HumanResidentContinuation> continuation_;
  struct ConfigurationWatch {
    uv_poll_t handle{};
    CommonTextService* owner;
    int fd;
  };
  uv_loop_t* configuration_loop_ = nullptr;
  std::array<std::unique_ptr<ConfigurationWatch>, 2> configuration_watches_;
  std::optional<ConfigurationReadWait> configuration_wait_;
  LocalConfigurationDone configuration_done_;
  bool attached_ = false;
  std::unique_ptr<DialogueTextSink> retired_sink_;
  std::function<void()> stop_;
  std::array<uv_signal_t, 2> signals_{};
  std::array<bool, 2> signal_initialized_{};
  DialogueClose dialogue_{true, {}};

  static std::vector<Json> terminal_frames(DialogueTurn value, std::string prefix) {
    std::vector<DisplayEvent> events;
    auto shown = present(
        [&events](DisplayKind kind, Json event) {
          // An unanswered common route may be terminated by the actual
          // domain settlement, not by re-materializing a successful answer
          // that the common Reply effect never admitted.
          if(kind == DisplayKind::reply) {
            events.push_back({DisplayKind::failure, {{"event", "native_reply_effect_missing"}, {"checkpoint", std::move(event["checkpoint"])}}});
            return false;
          }
          events.push_back({kind, std::move(event)});
          return true;
        },
        HumanReply{std::move(value)});
    return socket_frames(std::move(events), shown, std::move(prefix));
  }
  static std::vector<Json> control_frames(HumanResidentReply value) {
    std::vector<DisplayEvent> events;
    auto output = [&events](DisplayKind kind, Json body) {
      events.push_back({kind, std::move(body)});
      return true;
    };
    auto shown = present(output, std::move(value.reply));
    if(value.followup && present(output, std::move(*value.followup)) == DisplayResult::failed) shown = DisplayResult::failed;
    if(value.transport) {
      auto fault = std::move(*value.transport);
      output(DisplayKind::failure, {{"event", "catalogue_receipt_fault"},
                                    {"kind", static_cast<int>(fault.kind)},
                                    {"extent", static_cast<int>(fault.extent)},
                                    {"diagnostic", std::move(fault.diagnostic)}});
      shown = DisplayResult::failed;
    }
    return socket_frames(std::move(events), shown, {});
  }
  std::vector<Json> status(LocalStatusFacts facts) {
    auto observed = effects_.status();
    if(auto* failure = std::get_if<DialogueFault>(&observed))
      return {{{"type", "error"}, {"finish_reason", "error"}, {"error_text", fault_json(*failure).dump()}}};
    auto value = std::get<DialogueStatus>(std::move(observed));
    // The dialogue observes native model/usage/record state. The common
    // Resident may already own an admitted turn whose domain Open has
    // not yet completed, or a file/profile control awaiting its lane.
    if(value.activity == "idle") {
      if(facts.finalizing) value.activity = "finalizing (finishing a turn)";
      else if(facts.running) value.activity = "in_turn (processing a turn)";
      else if(facts.control) value.activity = "control";
    }
    if(facts.running || facts.finalizing) value.active_turns = std::max<std::uint64_t>(value.active_turns, 1);
    value.queued_messages = facts.queued;
    return {{{"type", "text_delta"}, {"text", status_json(std::move(value)).dump()}}, {{"type", "done"}, {"finish_reason", "stop"}}};
  }
  Enqueue side_question(DialogueTextDelivery input, LocalSideDone done) noexcept {
    if(!done) return Enqueue::invalid;
    return effects_.begin_side(std::move(input), [done = std::move(done)](DialogueSideReceipt receipt) mutable {
      std::vector<DisplayEvent> events;
      DisplayResult shown;
      if(auto* fault = std::get_if<Fault>(&receipt)) {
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
            std::holds_alternative<DialogueSideNoModel>(receipt) ? HumanReply{HumanRefused{HumanRefusal::no_active_model}}
                                                                 : human_text_result(std::get<DialogueStep>(std::move(receipt))));
      }
      // All domain and DSO-backed values are consumed above. The local
      // channel applies its own accepted prefix to these detached events.
      done([events = std::move(events), shown](std::string prefix) mutable { return socket_frames(std::move(events), shown, std::move(prefix)); });
    });
  }
  void finish_configuration(ConfigurationReply reply) {
    configuration_wait_.reset();
    auto done = std::exchange(configuration_done_, {});
    if(done) done(configuration_response(std::move(reply)));
  }
  void configuration_wake(ConfigurationReadWake wake) {
    if(!configuration_wait_ || *configuration_wait_ != wake.wait || !host_ || !ticket_) return;
    configuration_wait_.reset();
    advance_configuration(host_->resume_text_configuration(*ticket_, wake));
  }
  void watch_configuration(ConfigurationReadWait wait) {
    configuration_wait_ = wait;
    auto slot =
        std::find_if(configuration_watches_.begin(), configuration_watches_.end(), [fd = wait.fd](auto const& value) { return value && value->fd == fd; });
    if(slot == configuration_watches_.end()) {
      slot = std::find_if(configuration_watches_.begin(), configuration_watches_.end(), [](auto const& value) { return !value; });
      if(slot == configuration_watches_.end()) return configuration_wake({wait, UV_ENOSPC});
      auto watch = std::unique_ptr<ConfigurationWatch>(new(std::nothrow) ConfigurationWatch);
      if(!watch) return configuration_wake({wait, UV_ENOMEM});
      watch->owner = this;
      watch->fd = wait.fd;
      if(auto status = uv_poll_init(configuration_loop_, &watch->handle, wait.fd)) return configuration_wake({wait, status});
      watch->handle.data = watch.get();
      *slot = std::move(watch);
    }
    auto status = uv_poll_start(&(*slot)->handle, UV_READABLE, [](uv_poll_t* handle, int status, int) {
      auto* watch = static_cast<ConfigurationWatch*>(handle->data);
      auto* owner = watch->owner;
      auto stopped = uv_poll_stop(handle);
      if(owner->configuration_wait_ && owner->configuration_wait_->fd == watch->fd)
        owner->configuration_wake({*owner->configuration_wait_, stopped ? stopped : status});
    });
    if(status) configuration_wake({wait, status});
  }
  void advance_configuration(ConfigurationStep step) {
    if(auto* reply = std::get_if<ConfigurationReply>(&step)) return finish_configuration(std::move(*reply));
    if(auto* wait = std::get_if<ConfigurationReadWait>(&step)) return watch_configuration(*wait);
    auto command = std::get<m::cache_configuration::Command>(std::move(step));
    auto admitted =
        effects_.catalogue(CatalogueControlInput{std::move(command)}, [this](CatalogueControlResult result, DialogueEpochResult) -> CatalogueControlProgress {
          auto reply = host_->finish_text_cache(*ticket_, std::move(result));
          // Cache settings are on-start policy; no model recipe change.
          return DialogueControlPublication{KeepDialogueRecipe{}, {}, [this, reply = std::move(reply)](std::optional<DialogueCode> failed) mutable {
                                              if(failed) finish_configuration(ConfigurationUnavailable{});
                                              else finish_configuration(std::move(reply));
                                            }};
        });
    if(admitted != Enqueue::queued)
      finish_configuration(host_->finish_text_cache(*ticket_, Fault{FaultKind::unavailable, Extent::not_applied, "native cache admission refused"}));
  }
  Enqueue configuration(ConfigurationQuery query, std::optional<m::cache_configuration::Patch> patch, bool cache_idle, LocalConfigurationDone done) noexcept {
    if(!host_ || !ticket_ || !configuration_loop_ || !done) return Enqueue::closed;
    if(configuration_done_) return Enqueue::full;
    configuration_done_ = std::move(done);
    advance_configuration(host_->begin_text_configuration(*ticket_, query, std::move(patch), cache_idle));
    return Enqueue::queued;
  }
  Enqueue catalogue(HumanLine line, LocalCatalogueFrames done) noexcept {
    if(!host_ || !ticket_ || !done) return Enqueue::closed;
    if(continuation_) return Enqueue::full;
    auto step = host_->begin_text_control(*ticket_, std::move(line));
    if(auto* reply = std::get_if<HumanResidentReply>(&step)) {
      // A command panel consumes any pending human draft just as the
      // ordinary control dispatcher does. Retire the domain reset offer
      // before publishing the synchronous reply as well.
      if(std::holds_alternative<HumanCommandCatalog>(reply->reply) && !effects_.retire_reset_offer()) reply->reply = HumanFailed{HumanError::reset_prepare};
      done(control_frames(std::move(*reply)));
      return Enqueue::queued;
    }
    auto query = std::get<HumanResidentQuery>(std::move(step));
    continuation_.emplace(std::move(query.next));
    auto admitted = effects_.catalogue(
        std::move(query.input),
        [this, done = std::move(done)](CatalogueControlResult result, DialogueEpochResult observed) mutable -> CatalogueControlProgress {
          auto next = std::exchange(continuation_, {});
          if(!next) return DialogueControlPublication{DropDialogueRecipe{}, {}};
          auto advanced = host_->resume_text_control(*ticket_, std::move(*next), std::move(result), std::move(observed));
          if(auto* work = std::get_if<HumanResidentQuery>(&advanced)) {
            continuation_.emplace(std::move(work->next));
            return std::move(work->input);
          }
          auto final = std::get<HumanResidentReply>(std::move(advanced));
          auto recipe = std::move(final.recipe);
          auto generation = final.catalogue_generation;
          auto frames = control_frames(std::move(final));
          return DialogueControlPublication{std::move(recipe), generation,
                                            [done = std::move(done), frames = std::move(frames)](std::optional<DialogueCode> failed) mutable {
                                              if(failed) {
                                                Json diagnostic{{"event", "native_recipe_publication_failed"}, {"code", static_cast<int>(*failed)}};
                                                if(!frames.empty()) {
                                                  if(frames.back().contains("error_text")) diagnostic["prior_error"] = std::move(frames.back()["error_text"]);
                                                  frames.pop_back(); // replace the single terminal
                                                }
                                                frames.push_back({{"type", "error"}, {"finish_reason", "error"}, {"error_text", diagnostic.dump()}});
                                              }
                                              done(std::move(frames));
                                            }};
        });
    if(admitted != Enqueue::queued) {
      continuation_.reset();
      if(!host_->abandon_text_control(*ticket_)) return Enqueue::closed;
    }
    return admitted;
  }

public:
  HumanHostClose host_close;
  LocalResidentChannelReport channel_close;
  bool joined = false;
  int signal_cleanup = 0;
  std::optional<DialogueCode> unresolved_control;
  CommonTextService(DialogueTextEffects& effects, std::string root, std::optional<std::string> deployment)
      : effects_(effects), root_(std::move(root)), deployment_(std::move(deployment)) {}
  bool attach(uv_loop_s&) noexcept override { return false; }
  bool attach(uv_loop_s& loop, HumanLoopIngress ingress) noexcept override {
    // Cold startup only: the same existing native host composition and
    // its actual identity/settings/checkpoint joins. No independent turn
    // consumer survives this startup scope.
    Consumer cold;
    auto startup = HumanDialogueHost::open(root_, std::move(deployment_), cold, true);
    if(auto* failure = std::get_if<HumanStartupFailure>(&startup)) {
      (void)startup_error(std::move(*failure));
      return false;
    }
    auto ready = std::get<HumanHostReady>(std::move(startup));
    host_ = std::move(ready.host);
    // The host retains the exclusive runtime lease during this cold
    // configuration transaction. No provider is contacted here.
    auto configured = channel::ensure_recovery_endpoint(std::move(ready.root));
    if(auto* failure = std::get_if<channel::RecoveryConfigFailure>(&configured)) {
      emit({{"event", "error"},
            {"stage", "common_channel_configuration"},
            {"code", static_cast<int>(failure->stage)},
            {"sqlite", failure->sqlite_code},
            {"cleanup", failure->cleanup_code},
            {"extent", static_cast<int>(failure->extent)}});
      return false;
    }
    auto recovery = std::get<channel::RecoveryEndpoint>(std::move(configured));
    root_ = recovery.root;
    auto channel_id = recovery.endpoint;
    auto unmounted = recovery.unmounted;
    auto graph = host_->transfer_text_graph(cold);
    auto* transferred = std::get_if<HumanHostTextGraph>(&graph);
    if(!transferred) {
      emit({{"event", "error"}, {"stage", "common_text_prepare"}});
      return false;
    }
    ticket_ = transferred->ticket;
    auto sink = std::make_unique<LocalResidentTextChannel>();
    auto* socket = sink.get(); // synchronous startup-only borrow
    if(!effects_.attach(loop, std::move(transferred->owner), transferred->generation, std::move(transferred->recipe), std::move(sink))) {
      dialogue_ = {false, DialogueFault{DialogueCode::invariant}};
      return false;
    }
    attached_ = true;
    if(!effects_.bind_auto_profile([this](AutoProfileInput input) { return host_->text_auto_profile(*ticket_, std::move(input)); })) return false;
    configuration_loop_ = &loop;
    stop_ = ingress.stop;
    for(std::size_t i = 0; i < signals_.size(); ++i) {
      auto status = uv_signal_init(&loop, &signals_[i]);
      if(status) return false;
      signal_initialized_[i] = true;
      signals_[i].data = this;
      if(uv_signal_start(&signals_[i], [](uv_signal_t* h, int) { static_cast<CommonTextService*>(h->data)->stop_(); }, i ? SIGTERM : SIGINT)) return false;
    }
    if(!socket->start(
           loop, root_, std::move(recovery), std::move(ingress),
           [this](HumanLine line, LocalCatalogueFrames done) { return catalogue(std::move(line), std::move(done)); },
           [this](std::string text) {
             return host_ && ticket_ ? host_->classify_text_control(*ticket_, std::move(text)) : HumanControlPlan{HumanControlRoute::unavailable, {}};
           },
           [this](std::uint64_t scope) { return host_ && ticket_ && host_->retire_text_advice(*ticket_, scope) && effects_.retire_reset_offer(); },
           [this](LocalStatusFacts facts) { return status(facts); },
           LocalSidePort{[this](DialogueTextDelivery input, LocalSideDone done) { return side_question(std::move(input), std::move(done)); },
                         [this](std::string binding, std::string message) { return effects_.stop_side(std::move(binding), std::move(message)); }},
           [this](ConfigurationQuery query, std::optional<m::cache_configuration::Patch> patch, bool idle, LocalConfigurationDone done) {
             return configuration(query, std::move(patch), idle, std::move(done));
           },
           terminal_frames)) {
      emit({{"event", "error"}, {"stage", socket->report().configuration_failure ? "common_configuration_socket_start" : "common_socket_start"}});
      return false;
    }
    return emit({{"event", "ready"},
                 {"restored", ready.restored.restored},
                 {"checkpoint", ready.restored.sequence},
                 {"endpoint", ready.selection.setting.view->active.value_or("")},
                 {"effort", ready.selection.setting.view->effort},
                 {"common_resident", true},
                 {"channel_endpoint", std::move(channel_id)},
                 {"unmounted_channels", unmounted}});
  }
  void join_host(LocalResidentChannelReport receipt) noexcept {
    channel_close = std::move(receipt);
    for(auto& watch : configuration_watches_) {
      if(!watch) continue;
      if(auto status = uv_poll_stop(&watch->handle)) signal_cleanup = status;
      auto* retired = watch.release();
      uv_close(reinterpret_cast<uv_handle_t*>(&retired->handle), [](uv_handle_t* handle) { delete static_cast<ConfigurationWatch*>(handle->data); });
    }
    configuration_loop_ = nullptr;
    if(host_) {
      if(ticket_ && !host_->join_text_graph(*ticket_, std::move(dialogue_))) {
        host_close = {false, {false, DialogueFault{DialogueCode::stale}}};
      } else host_close = host_->close();
      host_.reset();
    }
    joined = true;
  }
  void shutdown() noexcept override {
    for(std::size_t i = 0; i < signals_.size(); ++i)
      if(signal_initialized_[i]) {
        if(auto code = uv_signal_stop(&signals_[i]); code) signal_cleanup = code;
        uv_close(reinterpret_cast<uv_handle_t*>(&signals_[i]), nullptr);
        signal_initialized_[i] = false;
      }
    stop_ = {};
    if(attached_) {
      effects_.quiesce([this] { finish_effect_shutdown(); });
      return;
    }
    join_host({});
  }
  void finish_effect_shutdown() noexcept {
    if(attached_) {
      auto detached = effects_.detach_sink();
      dialogue_ = std::move(detached.dialogue);
      unresolved_control = detached.unresolved_control;
      retired_sink_ = std::move(detached.sink);
      attached_ = false;
      if(retired_sink_) {
        // This composition installed exactly LocalResidentTextChannel.
        // The stable service retains it until the actual callback join.
        static_cast<LocalResidentTextChannel*>(retired_sink_.get())->begin_shutdown([this](LocalResidentChannelReport receipt) {
          join_host(std::move(receipt));
        });
        return;
      }
    }
    join_host({});
  }
};
}
int run_common_dialogue(std::string root, std::optional<std::string> deployment) {
  DialogueTextEffects effects;
  CommonTextTrace trace;
  CommonTextService service(effects, std::move(root), std::move(deployment));
  auto created = Resident::create({64, 128, 2}, effects, trace, nullptr, &service);
  if(auto* failure = std::get_if<ResidentCreateFailure>(&created)) {
    emit({{"event", "error"}, {"stage", "common_resident_start"}, {"code", static_cast<int>(failure->code)}, {"system", failure->system}});
    return 1;
  }
  auto resident = std::get<std::unique_ptr<Resident>>(std::move(created));
  trace.wait();
  auto drained = resident->stop_and_join();
  if(!service.joined || !drained.clean || !service.channel_close.closed || !service.host_close.controls_closed || !service.host_close.dialogue.closed ||
     service.signal_cleanup || !service.host_close.lease.ok() || !service.host_close.memory_inspection.ok() || service.host_close.configuration_directory ||
     service.unresolved_control) {
    emit({{"event", "error"},
          {"stage", "common_resident_close"},
          {"drain_clean", drained.clean},
          {"channel_closed", service.channel_close.closed},
          {"configuration_closed", service.channel_close.configuration_closed},
          {"configuration_failure", service.channel_close.configuration_failure},
          {"signal_cleanup", service.signal_cleanup},
          {"unresolved_control", service.unresolved_control ? Json(static_cast<int>(*service.unresolved_control)) : Json(nullptr)}});
    return 1;
  }
  return emit({{"event", "closed"},
               {"common_resident", true},
               {"offered", service.channel_close.offered},
               {"outbox_accepted", service.channel_close.outbox_accepted},
               {"delivered", service.channel_close.delivered},
               {"delivery_failed", service.channel_close.delivery_failed},
               {"preview_accepted", service.channel_close.preview_accepted},
               {"preview_delivered", service.channel_close.preview_delivered},
               {"preview_failed", service.channel_close.preview_failed},
               {"preview_refused", service.channel_close.preview_refused},
               {"configuration_closed", service.channel_close.configuration_closed},
               {"configuration_accepted", service.channel_close.configuration_accepted},
               {"configuration_delivered", service.channel_close.configuration_delivered},
               {"configuration_failed", service.channel_close.configuration_failed}})
             ? 0
             : 1;
}
#endif

}
