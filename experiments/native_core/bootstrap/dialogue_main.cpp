#include "dialogue.hpp"
#include "dialogue_ingress.hpp"
#include "../control/command_lexer.hpp"
#include "../persistence/runtime_key.hpp"
#include "../identity/service.hpp"
#include "pal_native/runtime_config.hpp"
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fcntl.h>
#include <openssl/rand.h>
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
// Cold/control-only profile reads use the actual Identity repository and
// projection. L1, not this detached snapshot, owns the committed preamble.
class IdentitySource {
  std::optional<identity::ResidentIdentityOwner> owner_;
  identity::PromptText current_;

public:
  [[nodiscard]] bool configure(std::string database, std::optional<std::string> fixture) {
    if(fixture) {
      current_.system = std::move(*fixture);
      return true;
    }
    owner_.emplace();
    return bool(owner_->configure(std::move(database)));
  }
  [[nodiscard]] bool initialize(bool cold) {
    // Existing History is the authority for its fixed preamble. A broken
    // pending profile cannot block a restored warm epoch or direct switch.
    if(!owner_ || !cold) return true;
    auto candidate = read();
    if(!candidate) return false;
    current_ = std::move(*candidate);
    return true;
  }
  [[nodiscard]] bool persisted() const noexcept { return owner_.has_value(); }
  [[nodiscard]] std::optional<identity::PromptText> read() {
    if(!owner_) return current_;
    auto refresh = owner_->apply(identity::RefreshIdentity{});
    if(!refresh.storage || !refresh.snapshot.persona) return {};
    auto projected = owner_->apply(identity::PromptSelection{"", true});
    if(!projected.storage || prompt::trim_render_text(projected.prompt.system).empty() || !ir::valid_utf8(projected.prompt.system) ||
       !ir::valid_utf8(projected.prompt.developer))
      return {};
    return std::move(projected.prompt);
  }
  void retire_cold() {
    if(owner_) current_ = {};
  }
  [[nodiscard]] static std::vector<prompt::EpochContribution> contributions(identity::PromptText const& text, bool cold) {
    std::vector<prompt::EpochContribution> result{{{"identity", "system", "", "", 10, 0, true, false, false},
                                                   {"identity.prompt.default", "", false, false},
                                                   cold ? std::optional<std::string>(text.system) : std::nullopt,
                                                   {}}};
    if(!text.developer.empty())
      result.push_back({{"persona", "developer", "Pal Persona Defaults", "", 11, 0, true, false, false},
                        {"identity.prompt.default", "", false, false},
                        cold ? std::optional<std::string>(text.developer) : std::nullopt,
                        {}});
    return result;
  }
  [[nodiscard]] std::vector<prompt::EpochContribution> contributions(bool cold) const { return contributions(current_, cold); }
};
std::optional<ir::MessageBatch> fixed_prompt(std::string epoch, std::vector<prompt::EpochContribution> contributions) {
  auto prepared = prompt::prepare_fixed_epoch(std::move(epoch), std::move(contributions));
  if(auto* batch = std::get_if<ir::MessageBatch>(&prepared); batch && *batch) return std::move(*batch);
  return {};
}
std::optional<std::string> timestamp() {
  auto now = std::time(nullptr);
  std::tm time{};
  char buffer[40]{};
  if(now == std::time_t(-1) || !gmtime_r(&now, &time) || !std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%S+00:00", &time)) return {};
  return std::string(buffer);
}
std::optional<std::string> identifier() {
  unsigned char bytes[16];
  if(RAND_bytes(bytes, sizeof(bytes)) != 1) return {};
  std::string result;
  constexpr char hex[] = "0123456789abcdef";
  for(auto byte : bytes) {
    result += hex[byte >> 4];
    result += hex[byte & 15];
  }
  return result;
}
// This consumer registers only the exact outstanding native receipt fd.
// Stack ABI pointers are scoped to uv_run and physically joined by uv_close.
class Consumer {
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
  std::optional<DialogueStep> finish(DialogueOwner& owner, DialogueStep step) {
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
m::policy::Request policy(config::RuntimeConfig const& config) {
  return {
      static_cast<std::uint64_t>(config.fallback_max_output_tokens), {}, {}, {}, ir::ThinkingSelection::configured, {m::policy::Configured::unresolved, {}}};
}
m::budget::Surface surface(bool advice = false) {
  ir::Policy value;
  value.tool_choice = "none";
  return {std::move(value), {}, advice ? "" : "pal:resident", "", ""};
}
m::budget::Limits limits(config::RuntimeConfig const& config) {
  return {0, 0, 0, static_cast<std::uint64_t>(config.context_margin_min), 0, 0, false, false, false, true};
}
std::optional<m::replay::CatalogBinding> binding(Consumer& consumer, DialogueOwner& owner, std::uint64_t generation, std::optional<std::string> endpoint = {}) {
  auto result = consumer.control(owner, m::HostCatalogueRouteQuery{generation, std::move(endpoint), false});
  if(!result) return {};
  auto* route = std::get_if<m::HostCatalogueBindingReceipt>(&result->value);
  if(!route || route->code != m::HostCatalogCode::ok) return {};
  return std::move(route->binding);
}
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
bool compact_complete(DialogueCompactReport const& value) {
  return value.ready && value.installed && !value.failure && !value.cleanup && !value.candidate_failure && !value.cancelled && value.reconciliation &&
         value.checkpoint && value.checkpoint->transport.ok() && value.checkpoint->reply.failure.ok();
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
  IdentitySource identity;
  if(!identity.configure(db, std::move(spec->system))) return error("identity_profile");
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
    if(!identity.initialize(initial_epoch->cold())) return error("identity_profile");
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
    auto now = timestamp();
    if(!now) return error("timestamp");
    auto capture = consumer.control(owner, m::HostCatalogueSettingsQuery{generation, false, *now});
    auto* captured = capture ? std::get_if<m::HostCatalogueSettingsReceipt>(&capture->value) : nullptr;
    if(!captured || captured->code != m::HostCatalogCode::ok || !captured->setting.view || !captured->setting.storage) return error("selection");
    if(captured->setting.rejected_declaration || !captured->setting.view->active) return error("selection");
    auto initial = std::get<DialogueStarted>(std::move(*started));
    if(!emit({{"event", "ready"},
              {"restored", initial.restored},
              {"checkpoint", initial.sequence},
              {"endpoint", captured->setting.view->active.value_or("")},
              {"effort", captured->setting.view->effort}}))
      return 1;
    if(!consumer.start_input()) return error("stdin");
    std::optional<std::pair<DialogueTicket, bool>> confirmation;
    for(;;) {
      auto next = consumer.next_input();
      if(std::holds_alternative<InputEnd>(next)) {
        if(std::get<InputEnd>(next) == InputEnd::invalid) { return error("stdin"); }
        break;
      }
      auto* text = std::get_if<std::string>(&next);
      if(text->empty()) continue;
      now = timestamp();
      if(!now) return error("timestamp");
      if(control::slash_candidate(*text, false)) {
        auto command = control::lex_command(std::move(*text));
        auto& args = command.arguments;
        if(command.name == "confirm" && args.empty()) {
          if(!confirmation) {
            if(!emit({{"event", "refused"}, {"reason", "no_confirmation"}})) return 1;
            continue;
          }
          DialogueConfirmSelection confirmed{confirmation->first, *now};
          if(confirmation->second) {
            auto id = identifier();
            auto compact_ms = cfg.llm_compaction_timeout_seconds * 1000;
            if(!id || !std::isfinite(compact_ms) || compact_ms < 1 || compact_ms > UINT32_MAX) return error("handoff_prepare");
            std::optional<std::vector<prompt::EpochContribution>> successor;
            if(identity.persisted()) {
              auto profile = identity.read();
              if(!profile) {
                confirmation.reset();
                if(!emit({{"event", "refused"}, {"reason", "identity_profile"}})) return 1;
                continue;
              }
              successor = IdentitySource::contributions(*profile, true);
            }
            confirmed.handoff.emplace(DialogueHandoffOptions{std::move(*id), "UTC", static_cast<std::uint32_t>(compact_ms), std::move(successor)});
          }
          confirmation.reset();
          auto step = consumer.finish(owner, owner.control(std::move(confirmed)));
          if(!step) return error("selection_wait");
          if(auto* handoff = std::get_if<DialogueHandoffReport>(&*step)) {
            if(handoff->compact && compact_complete(*handoff->compact)) identity.retire_cold();
            if(!handoff_result(std::move(*handoff))) return 1;
            continue;
          }
          auto* receipt = std::get_if<DialogueControlReceipt>(&*step);
          auto* result = receipt ? std::get_if<m::HostSelectionReceipt>(&receipt->value) : nullptr;
          if(!result || result->code != m::HostSelectionCode::ok || !result->settings_committed || !result->published || !result->setting.view ||
             !result->setting.storage || result->setting.storage.extent != m::settings::Extent::committed)
            return error("selection_commit");
          if(!emit({{"event", "selected"}, {"endpoint", result->setting.view->active.value_or("")}, {"effort", result->setting.view->effort}})) return 1;
          continue;
        }
        confirmation.reset();
        if(command.name == "quit" && args.empty()) break;
        // Standalone explicit human command. No auto-compact and no
        // control command is passed to the model as a user turn.
        if(command.name == "compact" && args.size() <= 1) {
          auto id = identifier();
          auto compact_ms = cfg.llm_compaction_timeout_seconds * 1000;
          if(!id || !std::isfinite(compact_ms) || compact_ms < 1 || compact_ms > UINT32_MAX) return error("compact_prepare");
          auto profile = identity.read();
          if(!profile) {
            if(!emit({{"event", "refused"}, {"reason", "identity_profile"}})) return 1;
            continue;
          }
          std::optional<std::vector<prompt::EpochContribution>> successor;
          if(identity.persisted()) successor = IdentitySource::contributions(*profile, true);
          auto step = consumer.finish(owner, owner.compact({*id, *now, args.empty() ? "UTC" : args[0], generation, policy(cfg), limits(cfg),
                                                            static_cast<std::uint32_t>(compact_ms), std::move(successor)}));
          if(!step) return error("compact_wait");
          if(auto* refused = std::get_if<DialogueFault>(&*step)) {
            if(!emit({{"event", "compact_refused"}, {"fault", fault_json(*refused)}})) return 1;
          } else if(auto* done = std::get_if<DialogueCompactReport>(&*step)) {
            if(compact_complete(*done)) identity.retire_cold();
            if(!compact_result(std::move(*done))) return 1;
          } else return error("compact");
          continue;
        }
        if(command.name == "think" && args.empty()) {
          auto receipt = consumer.control(owner, m::HostCatalogueEffortRead{generation, {}, false, *now});
          auto* result = receipt ? std::get_if<m::HostCatalogueEffortReadReceipt>(&receipt->value) : nullptr;
          if(!result || result->code != m::HostCatalogCode::ok || !result->storage) return error("effort_read");
          Json entries = Json::array();
          for(auto const& entry : result->entries)
            entries.push_back({{"endpoint", entry.endpoint}, {"levels", entry.levels}, {"level", entry.effective.value_or("")}, {"updates", entry.updates}});
          if(!emit({{"event", "effort_view"}, {"entries", std::move(entries)}})) return 1;
          continue;
        }
        if(command.name == "think" && args.size() == 1) {
          auto receipt = consumer.control(owner, m::HostCatalogueEffortCommit{generation, {}, args[0], *now});
          auto* result = receipt ? std::get_if<m::HostCatalogueEffortReceipt>(&receipt->value) : nullptr;
          if(!result || result->code != m::HostCatalogCode::ok || !result->setting.storage || !result->setting.view ||
             result->setting.storage.extent != m::settings::Extent::committed) {
            if(!emit({{"event", "refused"}, {"reason", "effort"}})) return 1;
          } else if(!emit({{"event", "effort"}, {"level", result->setting.view->effort}})) return 1;
          continue;
        }
        if(command.name == "model" && args.empty()) {
          auto receipt = consumer.control(owner, m::HostCatalogueViewQuery{generation});
          auto* result = receipt ? std::get_if<m::HostCatalogueViewReceipt>(&receipt->value) : nullptr;
          if(!result || result->code != m::HostCatalogCode::ok) return error("catalogue_view");
          Json entries = Json::array();
          for(auto const& entry : result->entries) entries.push_back({{"endpoint", entry.endpoint}, {"model", entry.model}, {"shape", entry.shape}});
          if(!emit({{"event", "models"}, {"entries", std::move(entries)}, {"selected", result->selected.value_or("")}})) return 1;
          continue;
        }
        if(command.name == "model" && args.size() == 2) {
          auto target = binding(consumer, owner, generation, args[0]);
          auto observed = owner.epoch();
          auto* epoch = std::get_if<prompt::EpochObservation>(&observed);
          if(!epoch) return error("epoch");
          if(!target || target->endpoint != args[0]) {
            if(!emit({{"event", "refused"}, {"reason", "unknown_endpoint"}})) return 1;
            continue;
          }
          std::optional<ir::MessageBatch> fixed;
          if(epoch->cold()) {
            fixed = fixed_prompt(epoch->epoch, identity.contributions(true));
            if(!fixed) return error("fixed_prompt");
          }
          auto receipt = consumer.control(
              owner, DialogueSwitchRequest{target->endpoint, args[1], target->digest, generation, policy(cfg), surface(true), limits(cfg), std::move(fixed)});
          auto* result = receipt ? std::get_if<m::HostCatalogueSwitchReceipt>(&receipt->value) : nullptr;
          if(!result || result->admission.code != m::HostCatalogCode::ok || !result->assessment || result->assessment->code != m::budget::Code::ok) {
            if(!emit({{"event", "refused"}, {"reason", "switch_advice"}})) return 1;
          } else {
            if((receipt->confirmable || receipt->compact_confirmable) && !receipt->confirmation_refusal)
              confirmation.emplace(receipt->ticket, receipt->compact_confirmable);
            Json advice{{"event", "advice"},
                        {"confirmable", receipt->confirmable && bool(confirmation)},
                        {"compact_required", result->assessment->advice.compact_required},
                        {"fixed_fits", result->assessment->advice.fixed_fits}};
            if(receipt->compact_confirmable && confirmation) advice["compact_confirmable"] = true;
            if(!emit(std::move(advice))) return 1;
          }
          continue;
        }
        if(!emit({{"event", "refused"}, {"reason", "unknown_command"}})) return 1;
        continue;
      }
      confirmation.reset();
      auto route = binding(consumer, owner, generation);
      auto observed = owner.epoch();
      auto* epoch = std::get_if<prompt::EpochObservation>(&observed);
      auto id = identifier();
      if(!route || !epoch || !id) return error("turn_prepare");
      auto contributions = identity.contributions(epoch->cold());
      auto step = consumer.finish(owner, owner.begin({*id,
                                                      *id + "-user",
                                                      std::move(*text),
                                                      *now,
                                                      *id + "-assistant",
                                                      "pal:resident:ordinary",
                                                      std::move(*epoch),
                                                      std::move(contributions),
                                                      prompt::RuntimePlacement::history,
                                                      {route->endpoint, route->digest, generation, policy(cfg), {}, false, *now},
                                                      surface(),
                                                      limits(cfg),
                                                      static_cast<std::uint32_t>(milliseconds),
                                                      false}));
      if(!step) return error("turn_wait");
      if(auto* fault = std::get_if<DialogueFault>(&*step)) {
        emit({{"event", "error"}, {"stage", "turn"}, {"fault", fault_json(*fault)}});
        return 1;
      }
      auto* turn = std::get_if<DialogueTurn>(&*step);
      if(!turn) return error("turn");
      if(turn->response && turn->memory_closed && turn->checkpoint && !turn->failure && !turn->cleanup && !turn->persistence) identity.retire_cold();
      if(!turn_result(std::move(*turn))) return 1;
    }
    if(!consumer.close_input()) return error("stdin_close");
    return 0;
  }();
  auto closed_owner = owner.close();
  if(!closed_owner.closed) {
    emit({{"event", "error"}, {"stage", "close"}, {"fault", fault_json(closed_owner.failure)}});
    return 1;
  }
  if(session != 0) return session;
  return emit({{"event", "closed"}}) ? 0 : 1;
}
}
