#pragma once
#include "dialogue_session.hpp"
#include "pal_native/runtime_config.hpp"

namespace pal::native_v1::bootstrap {
// Composition of the existing ordinary-human-only native owners. The
// resident-affine embedding supplies a local deployment and receipt joiner, not business
// effects or a command execution callback.
enum class HumanStartupStage {
  root,
  root_lock,
  database,
  deployment,
  configuration,
  identity,
  identity_profile,
  key,
  restore_wait,
  restore,
  epoch,
  secret_store,
  settings,
  catalogue,
  timestamp,
  selection,
  control_routes
};
using HumanStartupEvidence = std::variant<std::monostate, config::DialogueConfigFailure, persistence::Failure, DialogueFault, DialogueControlReceipt,
                                          model::CloseResult, model::HostPersistedCatalogueReceipt>;
struct HumanHostClose {
  bool controls_closed = true;
  DialogueClose dialogue{true, {}};
};
struct HumanStartupFailure {
  HumanStartupStage stage;
  HumanStartupEvidence evidence{};
  HumanHostClose cleanup{};
};
class HumanDialogueHost;
struct HumanHostReady {
  std::unique_ptr<HumanDialogueHost> host;
  DialogueStarted restored;
  model::HostCatalogueSettingsReceipt selection;
};
using HumanHostStartup = std::variant<HumanHostReady, HumanStartupFailure>;
class HumanDialogueHost final {
  class Impl;
  std::unique_ptr<Impl> impl_;
  HumanDialogueHost();

public:
  ~HumanDialogueHost();
  HumanDialogueHost(HumanDialogueHost const&) = delete;
  HumanDialogueHost& operator=(HumanDialogueHost const&) = delete;
  // Only a complete startup may publish an owning host. A refusal retains
  // the failed operation evidence and the physical cleanup result.
  [[nodiscard]] static HumanHostStartup open(std::string root, std::string manifest, DialogueJoiner&);
  [[nodiscard]] HumanReply consume(DialogueJoiner&, HumanLine);
  [[nodiscard]] HumanHostClose close();
};
}
