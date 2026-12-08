#pragma once
#include "dialogue.hpp"
#include "../identity/service.hpp"

namespace pal::native_v1::bootstrap {
// The trusted human ingress adapter supplies this value. No model output,
// tool result or general event can enter this command namespace.
struct HumanLine {
  std::string text;
  // Opaque adapter-assigned authority scope, not model metadata.
  std::uint64_t scope = 0;
};
struct HumanEmpty {};
struct HumanQuit {};
struct HumanInterruptIdle {};
struct HumanCommandInfo {
  std::string name, usage, description;
};
struct HumanCommandCatalog {
  std::vector<HumanCommandInfo> commands;
};
// Only a normalized, trusted human input may enter this control path.
enum class HumanImmediateControl { interrupt, status };
[[nodiscard]] std::optional<HumanImmediateControl> human_immediate_candidate(std::string text);
enum class HumanRefusal { unknown_command, no_confirmation, identity_profile, effort, unknown_endpoint, switch_advice };
enum class HumanError {
  not_ready,
  invalid_input,
  timestamp,
  handoff_prepare,
  selection_wait,
  selection_commit,
  compact_prepare,
  compact_wait,
  compact_result,
  effort_read,
  catalogue_view,
  epoch,
  fixed_prompt,
  turn_prepare,
  turn_wait,
  turn,
  reset_prepare,
  reset_wait,
  refresh_wait,
  status
};
struct HumanControlEvidence {
  std::optional<DialogueControlReceipt> receipt;
  std::optional<DialogueFault> fault;
};
struct HumanRefused {
  HumanRefusal reason;
  HumanControlEvidence evidence{};
};
struct HumanFailed {
  HumanError stage;
  HumanControlEvidence control{};
  std::optional<DialogueFault> fault{};
};
struct HumanCompactRefused {
  DialogueFault fault;
};
struct HumanResetOffered {
  std::string request_id;
  std::uint64_t sequence;
};
struct HumanResetRefused {
  DialogueFault fault;
};
struct HumanAdvice {
  DialogueControlReceipt receipt;
  bool direct, compact;
};
enum class HumanRefreshSourceError { unavailable, invalid_deployment, changed_composition };
struct HumanRefreshSourceRefused {
  HumanRefreshSourceError reason;
};
using HumanRefreshSourceRead = std::variant<model::HostEndpointPolicyQuery, HumanRefreshSourceError>;
class HumanModelRefreshSource {
public:
  virtual ~HumanModelRefreshSource() = default;
  [[nodiscard]] virtual HumanRefreshSourceRead read() = 0;
};
using HumanReply = std::variant<HumanEmpty, HumanQuit, HumanInterruptIdle, HumanCommandCatalog, DialogueStatus, HumanRefused, HumanFailed, HumanCompactRefused,
                                HumanAdvice, model::HostCatalogueEffortReadReceipt, model::HostCatalogueEffortReceipt, model::HostCatalogueViewReceipt,
                                model::HostSelectionReceipt, DialogueCompactReport, DialogueHandoffReport, DialogueTurn, HumanResetOffered, HumanResetRefused,
                                DialogueResetReport, HumanRefreshSourceRefused, model::HostCatalogueRefreshReceipt>;

struct HumanSessionOptions {
  std::uint64_t fallback_output, context_margin;
  std::uint32_t request_ms, compact_ms;
  bool stream = false;
};
// The join adapter owns the event loop and exact physical receipt watches.
// The synchronous owner borrow is scoped to this call and cannot escape
// into the input buffer or be retained by a dialogue controller.
// The only configuration operations in this independent composition.
// Their result is detached from the frozen History epoch.
enum class IdentityQuery { inspect, refresh };
class IdentityControlPort {
public:
  virtual ~IdentityControlPort() = default;
  [[nodiscard]] virtual identity::ServiceReply configuration(IdentityQuery) = 0;
};
class DialogueJoiner {
public:
  virtual ~DialogueJoiner() = default;
  [[nodiscard]] virtual std::optional<DialogueStep> finish(DialogueOwner&, DialogueStep) = 0;
  // Both borrows remain on the owner thread for this synchronous receipt
  // join. No adapter may retain them, including in its uv callbacks.
  [[nodiscard]] virtual std::optional<DialogueStep> finish_with_identity(DialogueOwner& owner, DialogueStep step, IdentityControlPort&) {
    return finish(owner, std::move(step));
  }
};
class HumanDialogueSession final {
  class Impl;
  std::unique_ptr<Impl> impl_;

public:
  explicit HumanDialogueSession(HumanSessionOptions);
  ~HumanDialogueSession();
  HumanDialogueSession(HumanDialogueSession const&) = delete;
  HumanDialogueSession& operator=(HumanDialogueSession const&) = delete;
  [[nodiscard]] bool configure_identity(std::string database, std::optional<std::string> fixture);
  [[nodiscard]] bool initialize_identity(bool cold);
  [[nodiscard]] bool configure_refresh(std::unique_ptr<HumanModelRefreshSource>);
  [[nodiscard]] bool activate(std::uint64_t catalogue_generation);
  [[nodiscard]] bool close();
  [[nodiscard]] identity::ServiceReply configuration(IdentityQuery);
  [[nodiscard]] HumanReply consume(DialogueOwner&, DialogueJoiner&, HumanLine);
};
[[nodiscard]] bool compact_complete(DialogueCompactReport const&) noexcept;
}
