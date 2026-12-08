#include "dialogue.hpp"
#include "dialogue_ingress.hpp"
#include "dialogue_session.hpp"
#include "../persistence/runtime_key.hpp"
#include "pal_native/runtime_config.hpp"
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fcntl.h>
#include <pwd.h>
#include <sys/file.h>
#include <unistd.h>
#include <uv.h>

namespace pal::native_v1::bootstrap {
namespace {
namespace m = model;
namespace p = persistence;
using Json = ir::Json;
constexpr std::size_t max_line = 1024 * 1024;
bool emit(Json value) {
  auto text = value.dump(-1, ' ', false, Json::error_handler_t::replace);
  return std::fputs(text.c_str(), stdout) >= 0 && std::fputc('\n', stdout) != EOF && std::fflush(stdout) == 0;
}
int error(std::string stage) {
  emit({{"event", "error"}, {"stage", std::move(stage)}});
  return 1;
}
Json fault_json(std::optional<DialogueFault> const& fault) {
  if(!fault) return nullptr;
  Json result = {{"code", static_cast<int>(fault->code)}};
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
struct File {
  FILE* value;
  ~File() {
    if(value) std::fclose(value);
  }
};
struct Directory {
  int fd;
  ~Directory() {
    if(fd >= 0) ::close(fd);
  }
};
std::optional<std::string> read_manifest(std::string path) {
  File file{std::fopen(path.c_str(), "rb")};
  if(!file.value) return {};
  std::string data;
  char bytes[4096];
  while(auto count = std::fread(bytes, 1, sizeof(bytes), file.value)) {
    if(count > max_line - data.size()) return {};
    data.append(bytes, count);
  }
  if(std::ferror(file.value)) return {};
  return data;
}
std::optional<std::string> field(Json const& value, std::string_view key) {
  auto it = value.find(std::string(key));
  if(it == value.end() || !it->is_string()) return {};
  auto text = it->get<std::string>();
  if(text.find('\0') != text.npos) return {};
  return text;
}
bool exact(Json const& value, std::initializer_list<std::string_view> keys) {
  if(!value.is_object() || value.size() != keys.size()) return false;
  for(auto key : keys)
    if(!value.contains(std::string(key))) return false;
  return true;
}
struct Deployment {
  std::optional<std::string> system;
  m::HostEndpointPolicyQuery query;
};
std::optional<Deployment> deployment(std::string path) {
  auto bytes = read_manifest(std::move(path));
  if(!bytes) return {};
  auto parsed = ir::parse_json(*bytes);
  auto* value = std::get_if<Json>(&parsed);
  if(!value) return {};
  auto schema = field(*value, "schema");
  std::optional<std::string> system;
  if(schema == "pal.native.dialogue.v1") {
    if(!exact(*value, {"schema", "system", "shapes", "assemblies", "strategies", "selections"})) return {};
    system = field(*value, "system");
    if(!system || prompt::trim_render_text(*system).empty()) return {};
  } else if(schema == "pal.native.dialogue.v2") {
    if(!exact(*value, {"schema", "shapes", "assemblies", "strategies", "selections"})) return {};
  } else return {};
  Deployment result{std::move(system), {}};
  auto artifacts = [&](char const* key, std::vector<m::ColdImageArtifact>& out) {
    auto const& array = (*value)[key];
    if(!array.is_array() || array.empty()) return false;
    for(auto const& item : array) {
      if(!exact(item, {"identity", "path", "revision"})) return false;
      auto identity = field(item, "identity"), file = field(item, "path"), revision = field(item, "revision");
      if(!identity || identity->empty() || !file || !std::filesystem::path(*file).is_absolute() || !revision || revision->empty()) return false;
      out.push_back({std::move(*identity), std::move(*file), std::move(*revision)});
    }
    return true;
  };
  if(!artifacts("shapes", result.query.shapes) || !artifacts("assemblies", result.query.assemblies) || !artifacts("strategies", result.query.strategies))
    return {};
  auto const& selections = (*value)["selections"];
  if(!selections.is_array() || selections.empty()) return {};
  for(auto const& item : selections) {
    if(!exact(item, {"endpoint", "assembly", "strategy", "ca", "direct"}) || !item["direct"].is_boolean()) return {};
    auto endpoint = field(item, "endpoint"), assembly = field(item, "assembly"), strategy = field(item, "strategy"), ca = field(item, "ca");
    if(!endpoint || endpoint->empty() || !assembly || assembly->empty() || !strategy || strategy->empty() || !ca) return {};
    result.query.selections.push_back({std::move(*endpoint), std::move(*assembly), std::move(*strategy), std::move(*ca), item["direct"].get<bool>()});
  }
  return result;
}
// This consumer registers only the exact outstanding native receipt fd.
// Stack ABI pointers are scoped to uv_run and physically joined by uv_close.
class Consumer final : public DialogueJoiner {
  uv_loop_t loop_{};
  bool ready_ = uv_loop_init(&loop_) == 0;
  std::optional<DialogueIngress> ingress_;
  struct Waiter {
    DialogueOwner* owner;
    DialogueTicket ticket;
    std::optional<DialogueStep> result;
    int status = 0;
    bool closed = false;
  };
  static void receipt_closed(uv_handle_t* handle) noexcept { static_cast<Waiter*>(handle->data)->closed = true; }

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
    if(!ingress_) return true;
    auto ok = ingress_->close();
    ingress_.reset();
    return ok;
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
  std::optional<DialogueStep> finish(DialogueOwner& owner, DialogueStep step) override {
    if(!ready_) return {};
    while(auto* wait = std::get_if<DialogueWait>(&step)) {
      if(wait->fd < 0) return {};
      uv_poll_t watch{};
      Waiter pending{&owner, wait->ticket, {}};
      if(uv_poll_init(&loop_, &watch, wait->fd)) return {};
      watch.data = &pending;
      auto code = uv_poll_start(&watch, UV_READABLE, [](uv_poll_t* handle, int status, int) {
        auto* pending = static_cast<Waiter*>(handle->data);
        pending->status = status;
        if(!status) {
          auto result = pending->owner->advance(pending->ticket);
          if(auto* more = std::get_if<DialogueWait>(&result); more && more->ticket == pending->ticket) return;
          pending->result.emplace(std::move(result));
        }
        uv_poll_stop(handle);
        uv_close(reinterpret_cast<uv_handle_t*>(handle), receipt_closed);
      });
      if(code) uv_close(reinterpret_cast<uv_handle_t*>(&watch), receipt_closed);
      // Other owner-local handles can remain active, including ingress.
      // Join only this receipt's physical watch, never wait for loop idle.
      while(!pending.closed) {
        if(!uv_run(&loop_, UV_RUN_ONCE) && !pending.closed) {
          std::fputs("native dialogue receipt watch not joined\n", stderr);
          std::terminate();
        }
      }
      if(code || pending.status || !pending.result) return {};
      step = std::move(*pending.result);
    }
    return step;
  }
  std::optional<DialogueControlReceipt> control(DialogueOwner& owner, DialogueControlInput value) {
    auto result = finish(owner, owner.control(std::move(value)));
    if(!result) return {};
    if(auto* receipt = std::get_if<DialogueControlReceipt>(&*result)) return std::move(*receipt);
    if(auto* fault = std::get_if<DialogueFault>(&*result)) emit({{"event", "control_fault"}, {"fault", fault_json(*fault)}});
    return {};
  }
};
bool turn_result(DialogueTurn value) {
  if(value.failure || value.cleanup || value.persistence || value.cancelled || !value.memory_closed || !value.joined || value.outstanding_stream ||
     !value.checkpoint || !value.response || value.extent != m::Extent::submitted) {
    auto reported = emit({{"event", "turn_failed"},
                          {"extent", static_cast<int>(value.extent)},
                          {"failure", fault_json(value.failure)},
                          {"cleanup", fault_json(value.cleanup)},
                          {"persistence", fault_json(value.persistence)},
                          {"checkpoint", value.checkpoint ? Json(value.checkpoint->sequence) : Json(nullptr)}});
    return reported && !value.cleanup && !value.persistence && value.memory_closed && !value.outstanding_stream && value.checkpoint.has_value();
  }
  std::string text;
  for(auto const& part : value.response->message.parts)
    if(auto* body = std::get_if<ir::Text>(&part)) text += body->text;
  return emit({{"event", "reply"}, {"text", std::move(text)}, {"checkpoint", value.checkpoint->sequence}});
}
bool compact_result(DialogueCompactReport value) {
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
  return emit(std::move(event)) && value.ready;
}
bool handoff_result(DialogueHandoffReport value) {
  auto checkpoint = value.compact && value.compact->checkpoint && value.compact->checkpoint->transport.ok() && value.compact->checkpoint->reply.failure.ok()
                        ? Json(value.compact->checkpoint->reply.sequence)
                        : Json(nullptr);
  auto* selection = value.selection ? &*value.selection : nullptr;
  if(value.ready && !value.failure && selection && selection->code == m::HostSelectionCode::ok && selection->settings_committed && selection->published &&
     selection->setting.view && checkpoint.is_number())
    return emit({{"event", "selected"},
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
  return emit(std::move(result)) && value.ready;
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
  }
  std::terminate();
}
std::string_view error_stage(HumanError value) noexcept {
  switch(value) {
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
  }
  std::terminate();
}
DisplayResult rendered(bool ok) noexcept { return ok ? DisplayResult::more : DisplayResult::failed; }
bool render_control_fault(HumanControlEvidence const& evidence) {
  return !evidence.fault || emit({{"event", "control_fault"}, {"fault", fault_json(*evidence.fault)}});
}
DisplayResult present(HumanReply value) {
  return std::visit(
      [](auto item) -> DisplayResult {
        using T = decltype(item);
        if constexpr(std::is_same_v<T, HumanEmpty>) return DisplayResult::more;
        else if constexpr(std::is_same_v<T, HumanQuit>) return DisplayResult::quit;
        else if constexpr(std::is_same_v<T, HumanRefused>) {
          return rendered(render_control_fault(item.evidence) && emit({{"event", "refused"}, {"reason", refusal_name(item.reason)}}));
        } else if constexpr(std::is_same_v<T, HumanFailed>) {
          if(item.stage != HumanError::selection_commit && !render_control_fault(item.control)) return DisplayResult::failed;
          if(item.fault) emit({{"event", "error"}, {"stage", error_stage(item.stage)}, {"fault", fault_json(item.fault)}});
          else error(std::string(error_stage(item.stage)));
          return DisplayResult::failed;
        } else if constexpr(std::is_same_v<T, HumanCompactRefused>) {
          return rendered(emit({{"event", "compact_refused"}, {"fault", fault_json(item.fault)}}));
        } else if constexpr(std::is_same_v<T, HumanAdvice>) {
          auto* result = std::get_if<m::HostCatalogueSwitchReceipt>(&item.receipt.value);
          if(!result || !result->assessment) return DisplayResult::failed;
          Json advice{{"event", "advice"},
                      {"confirmable", item.direct},
                      {"compact_required", result->assessment->advice.compact_required},
                      {"fixed_fits", result->assessment->advice.fixed_fits}};
          if(item.compact) advice["compact_confirmable"] = true;
          return rendered(emit(std::move(advice)));
        } else if constexpr(std::is_same_v<T, m::HostCatalogueEffortReadReceipt>) {
          Json entries = Json::array();
          for(auto const& entry : item.entries)
            entries.push_back({{"endpoint", entry.endpoint}, {"levels", entry.levels}, {"level", entry.effective.value_or("")}, {"updates", entry.updates}});
          return rendered(emit({{"event", "effort_view"}, {"entries", std::move(entries)}}));
        } else if constexpr(std::is_same_v<T, m::HostCatalogueEffortReceipt>) {
          return rendered(emit({{"event", "effort"}, {"level", item.setting.view->effort}}));
        } else if constexpr(std::is_same_v<T, m::HostCatalogueViewReceipt>) {
          Json entries = Json::array();
          for(auto const& entry : item.entries) entries.push_back({{"endpoint", entry.endpoint}, {"model", entry.model}, {"shape", entry.shape}});
          return rendered(emit({{"event", "models"}, {"entries", std::move(entries)}, {"selected", item.selected.value_or("")}}));
        } else if constexpr(std::is_same_v<T, m::HostSelectionReceipt>) {
          return rendered(emit({{"event", "selected"}, {"endpoint", item.setting.view->active.value_or("")}, {"effort", item.setting.view->effort}}));
        } else if constexpr(std::is_same_v<T, DialogueCompactReport>) return rendered(compact_result(std::move(item)));
        else if constexpr(std::is_same_v<T, DialogueHandoffReport>) return rendered(handoff_result(std::move(item)));
        else if constexpr(std::is_same_v<T, DialogueTurn>) return rendered(turn_result(std::move(item)));
      },
      std::move(value));
}
} // namespace

int run_dialogue(std::string root, std::string manifest) {
  std::error_code ec;
  root = std::filesystem::canonical(root, ec).string();
  if(ec || !std::filesystem::is_directory(root, ec) || ec) return error("root");
  Directory guard{::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
  if(guard.fd < 0 || flock(guard.fd, LOCK_EX | LOCK_NB)) return error("root_lock");
  auto db = root + "/pal.sqlite3";
  if(!std::filesystem::is_regular_file(db, ec) || ec) return error("database");
  auto spec = deployment(std::move(manifest));
  if(!spec) return error("deployment");
  config::Owner config_owner(root + "/config.toml");
  auto loaded = config_owner.read();
  auto const& cfg = loaded.value;
  auto milliseconds = cfg.llm_request_timeout_seconds * 1000;
  if((loaded.code != config::LoadCode::loaded && loaded.code != config::LoadCode::missing) || !loaded.diagnostics.empty() || !std::isfinite(milliseconds) ||
     milliseconds < 1 || milliseconds > UINT32_MAX || cfg.context_margin_min < 0 || cfg.fallback_max_output_tokens <= 0 ||
     cfg.llm_max_output_recovery_attempts < 0)
    return error("configuration");
  auto* user = getpwuid(getuid());
  char hostname[256]{};
  if(!user || !user->pw_name || gethostname(hostname, sizeof(hostname)) || hostname[sizeof(hostname) - 1]) return error("identity");
  std::string username(user->pw_name);
  std::vector<std::string> shapes;
  for(auto const& item : spec->query.shapes) shapes.push_back(item.identity);
  HumanDialogueSession human({static_cast<std::uint64_t>(cfg.fallback_max_output_tokens), static_cast<std::uint64_t>(cfg.context_margin_min),
                              static_cast<std::uint32_t>(milliseconds), cfg.llm_compaction_timeout_seconds});
  if(!human.configure_identity(db, std::move(spec->system))) return error("identity_profile");
  auto key = p::runtime_key::resolve(root, p::runtime_key::Policy::create_if_pristine);
  if(!key.failure.ok() || !key.key) return error("key");
  DialogueOwner owner(root, std::move(*key.key), {{"pal:resident", {{"memory", "6", {"6"}, 100}}, p::manifest::Mode::compile, {}, {}}, std::move(shapes), ""},
                      4);
  auto session = [&]() -> int {
    Consumer consumer;
    auto started = consumer.finish(owner, owner.start());
    if(!started) return error("restore_wait");
    if(auto* fault = std::get_if<DialogueFault>(&*started)) {
      emit({{"event", "error"}, {"stage", "restore"}, {"fault", fault_json(*fault)}});
      return 1;
    }
    if(!std::holds_alternative<DialogueStarted>(*started)) return error("restore");
    auto observed_epoch = owner.epoch();
    auto* initial_epoch = std::get_if<prompt::EpochObservation>(&observed_epoch);
    if(!initial_epoch) return error("epoch");
    if(!human.initialize_identity(initial_epoch->cold())) return error("identity_profile");
    auto access = owner.configure_secret_store({root, std::move(username), hostname});
    auto* closed = std::get_if<m::CloseResult>(&access);
    if(!closed || !std::holds_alternative<m::Joined>(*closed)) return error("secret_store");
    auto settings = consumer.control(owner, m::settings::Configure{std::move(db)});
    if(!settings || !std::holds_alternative<m::settings::Reply>(settings->value) || !std::get<m::settings::Reply>(settings->value)) return error("settings");
    spec->query.default_recovery_attempts = static_cast<std::uint64_t>(cfg.llm_max_output_recovery_attempts);
    auto committed = owner.configure_persisted({0, std::move(spec->query)});
    auto* catalogue = std::get_if<m::HostPersistedCatalogueReceipt>(&committed);
    auto* published = catalogue ? std::get_if<m::HostCatalogReceipt>(catalogue) : nullptr;
    if(!published || published->code != m::HostCatalogCode::ok) {
      Json diagnostic{{"event", "error"}, {"stage", "catalogue"}};
      if(catalogue) {
        if(auto* refused = std::get_if<m::HostEndpointPolicyInventory>(catalogue)) {
          diagnostic["policy_code"] = static_cast<int>(refused->code);
          diagnostic["diagnostic"] = refused->diagnostic;
          diagnostic["refused"] = refused->refused;
          diagnostic["field"] = static_cast<int>(refused->field);
        } else if(published) {
          diagnostic["catalogue_code"] = static_cast<int>(published->code);
          diagnostic["refused"] = published->refused;
        }
      }
      emit(std::move(diagnostic));
      return 1;
    }
    auto generation = published->generation;
    auto now = dialogue_timestamp();
    if(!now) return error("timestamp");
    auto capture = consumer.control(owner, m::HostCatalogueSettingsQuery{generation, false, *now});
    auto* captured = capture ? std::get_if<m::HostCatalogueSettingsReceipt>(&capture->value) : nullptr;
    if(!captured || captured->code != m::HostCatalogCode::ok || !captured->setting.view || !captured->setting.storage) return error("selection");
    if(captured->setting.rejected_declaration || !captured->setting.view->active) return error("selection");
    if(!human.activate(generation)) return error("control_routes");
    auto initial = std::get<DialogueStarted>(std::move(*started));
    if(!emit({{"event", "ready"},
              {"restored", initial.restored},
              {"checkpoint", initial.sequence},
              {"endpoint", captured->setting.view->active.value_or("")},
              {"effort", captured->setting.view->effort}}))
      return 1;
    if(!consumer.start_input()) return error("stdin");
    for(;;) {
      auto next = consumer.next_input();
      if(auto* end = std::get_if<InputEnd>(&next)) {
        if(*end == InputEnd::invalid) return error("stdin");
        break;
      }
      auto* text = std::get_if<std::string>(&next);
      if(!text) return error("stdin");
      auto shown = present(human.consume(owner, consumer, HumanLine{std::move(*text)}));
      if(shown == DisplayResult::failed) return 1;
      if(shown == DisplayResult::quit) break;
    }
    if(!consumer.close_input()) return error("stdin_close");
    return 0;
  }();
  auto closed_human = human.close();
  auto closed_owner = owner.close();
  if(!closed_owner.closed) {
    emit({{"event", "error"}, {"stage", "close"}, {"fault", fault_json(closed_owner.failure)}});
    return 1;
  }
  if(!closed_human) return error("control_close");
  if(session != 0) return session;
  return emit({{"event", "closed"}}) ? 0 : 1;
}
}
