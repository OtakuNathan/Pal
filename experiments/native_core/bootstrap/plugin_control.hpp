#pragma once
#include "../execution/gate_contract.hpp"
#include <cstdint>
#include <functional>
#include <string>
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
};
struct PluginActionDeclaration {
  std::string kind;
  std::uint64_t slot;
  execution::GateMode access = execution::GateMode::shared;
  bool allow_during_maintenance = false;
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
};
struct PluginActionQuery {
  PluginCommandCall source;
  std::string target_scope, kind;
};
using PluginActionResolution = std::variant<execution::GateCode, PluginActionDeclaration>;

using PluginPublishBarrier = std::function<bool()>;
using PublishPluginCommands = std::function<PluginCommandReceipt(PluginCommands, PluginPublishBarrier)>;
using ResolvePluginAction = std::function<PluginActionResolution(PluginActionQuery)>;
struct PluginControlReply {
  bool ok = false;
  std::string text;
};
using PluginControlDone = std::function<void(PluginControlReply)>;
}
