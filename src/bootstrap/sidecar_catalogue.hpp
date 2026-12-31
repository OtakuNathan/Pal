#pragma once
#include "peer_links.hpp"
#include "builtin_service.hpp"
#include "tool_declarations.hpp"
#include "physical_language_image.hpp"

namespace pal::native_v1::bootstrap::sidecar_host {
struct Replacement {
  std::string base, host, file;
  std::set<std::string> delegates;
};
struct Provider {
  Declaration spec;
  std::string entry;
  std::vector<std::string> dependencies;
  bool builtin{}, enabled{};
  std::function<port::Owner<BuiltinService>(Loop)> create{};
  std::optional<Replacement> replacement{};
  bool physical{}, obsolete{};
  std::string verified_version{};
};
struct Installation {
  std::string root, site;
  std::function<std::optional<std::string>(ToolFacetManifest)> validate_routes{};
  LanguageRuntimeOptions runtime;
  std::vector<ToolServiceProviders::Candidate> candidates;
  std::set<std::string> discovered{};
  // Roster identity and management entry only. No launch or routing authority.
  std::map<std::string, std::string> refused{}, refusal_reasons{};
  std::vector<Grant> links{};
  std::map<std::string, Provider> grants{};
  // A cold host grant is a ceiling. Reading a repaired package cannot add
  // tools to a channel which never held the grant.
  std::map<std::string, std::optional<Provider>> pending_channels{};
  // Host-owned declarations survive replacement of the physical provider.
  std::map<std::string, FacetPolicies> policies{};
  std::optional<Declaration> model_access{};
  std::string role_provider{};
  // A withheld group contributes no provider, command or routing authority.
  std::string withheld{}, frozen_surface{};
  Json host_tools = Json::array(), host_guides = Json::array();
  Json host_rank{};
  std::map<std::string, std::string> vocabulary{};
};
struct Route {
  std::string id;
  execution::admission::Rule rule;
};
using Projections = std::map<std::pair<std::string, Id>, Json>;
struct Snapshot {
  std::map<std::string, Route> routes;
  std::map<std::string, Id> installed;
  std::vector<std::string> deadlines;
  // An unconfirmed membership change belongs to its candidate snapshot.
  // Releasing that snapshot on rollback discards the change with it.
  struct Change {
    Id base;
    std::string device;
  };
  std::optional<Change> pending{};
};
struct Publication {
  ToolFacetManifest manifest;
  Snapshot snapshot;
};
using Plan = std::variant<Provider, std::string>;
Plan recheck(Installation const* state, ToolServiceProviders::Candidate const* owner, bool discovered) noexcept;
std::variant<Declaration, std::string> tokenizer_launch(std::string root, LanguageRuntimeOptions runtime) noexcept;
using Inventory = std::variant<Installation, std::string>;
using Compiled = std::variant<Publication, std::string>;
std::variant<Declaration, std::string> channel_launch(std::string root, LanguageRuntimeOptions runtime, std::string id, std::string version) noexcept;
using ChannelRepair = std::variant<ChannelAdmission, std::string>;
ChannelRepair inspect_channel_repair(Installation*, std::string) noexcept;
Inventory discover(std::string root, LanguageRuntimeOptions runtime, ToolFacetMount mount) noexcept;
Compiled startup_catalogue(Installation* plan, std::map<std::string, Id> members, Projections const* views) noexcept;
// A projection check omits only the prospective device's dynamic rows.
// Its result is never published. Every retained device needs a real view.
enum class CataloguePass { complete, before_projection };
Compiled compile(Installation const* installation, std::map<std::string, Id> members, Id generation, Projections const* views, std::string change,
                 CataloguePass pass) noexcept;
[[nodiscard]] inline Compiled compile(Installation const* installation, std::map<std::string, Id> members, Id generation, Projections const* views) noexcept {
  return compile(installation, transfer::move(members), transfer::move(generation), views, {}, CataloguePass::complete);
}

bool valid_view(Json const* view, std::string_view id) noexcept;
std::optional<Json> read_object(std::string path) noexcept;
}
