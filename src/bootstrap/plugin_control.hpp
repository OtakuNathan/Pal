#pragma once
#include "../include/pal_native/transfer.hpp"
#include "../execution/gate_contract.hpp"
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>
namespace pal::native_v1::bootstrap {
struct HumanCommandInfo {
  std::string name, usage, description;
  bool public_menu = true;
};
struct HumanCommandCatalog {
  std::vector<HumanCommandInfo> commands;
};
// The facet retains the handler. A publication replaces one exact grant.
struct PluginCommandDeclaration {
  HumanCommandInfo info;
  std::vector<std::string> aliases;
  std::uint64_t slot;
  std::string panel_label{}, interaction_key{};
  bool require_confirmation = false;
};
struct PluginActionDeclaration {
  std::string kind;
  std::uint64_t slot;
  execution::GateMode access = execution::GateMode::shared;
  bool allow_during_maintenance = false;
  bool require_confirmation = false;
};
struct PluginCommands {
  std::string owner;
  std::uint64_t previous_mount, binding_generation;
  std::vector<PluginCommandDeclaration> declarations;
  std::vector<PluginActionDeclaration> actions{};
  std::vector<std::string> interactions{};
};
struct PluginCommandReceipt {
  execution::GateCode code;
  std::uint64_t mount = 0;
};
struct PluginCommandCall {
  std::string owner, name;
  std::uint64_t mount, binding_generation, slot;
  std::vector<std::string> arguments;
  bool from_panel = false;
  std::string interaction_key{}, interaction_id{};
  std::uint64_t interaction_slot = 0;
  // Private action origin, with no reply target, credential or authority.
  std::vector<std::string> control_scope{};
};
struct PluginActionQuery {
  PluginCommandCall source;
  std::string target_scope, kind;
};
using PluginActionResolution = std::variant<execution::GateCode, PluginActionDeclaration>;

using PluginPublishBarrier = std::function<bool()>;
using PublishPluginCommands = std::function<PluginCommandReceipt(PluginCommands, PluginPublishBarrier)>;
using ResolvePluginAction = std::function<PluginActionResolution(PluginActionQuery)>;
struct PluginPreparedAction {
  PluginCommandCall source;
  std::string wire;
};
// A parser receipt is not an execution permit. Only successful consumption
// of the scoped pending entry can produce the move-only continuation.
class ConfirmedPluginAction final {
  friend class PluginConfirmation;
  friend class NativeToolExecutionHost;
  PluginPreparedAction payload_;
  explicit ConfirmedPluginAction(PluginPreparedAction payload) : payload_(transfer::move(payload)) {}

public:
  ConfirmedPluginAction(ConfirmedPluginAction&&) noexcept = default;
  ConfirmedPluginAction& operator=(ConfirmedPluginAction&&) noexcept = delete;
};
using PluginControlInput = std::variant<PluginCommandCall, ConfirmedPluginAction>;
struct PluginControlReply {
  bool ok = false;
  std::string text;
  std::optional<PluginPreparedAction> draft{};
};
using PluginControlDone = std::function<void(PluginControlReply)>;
}
