#pragma once
#include "peer_links.hpp"
#include "builtin_service.hpp"
#include "tool_declarations.hpp"
#include "physical_language_image.hpp"

namespace pal::native_v1::bootstrap::sidecar_host {
struct Provider {
    Declaration spec;
    std::string entry;
    std::vector<std::string> dependencies;
    bool builtin{}, enabled{};
    std::function<port::Owner<BuiltinService>(Loop)> create{};
};
struct Installation {
    std::string root, site;
    LanguageRuntimeOptions runtime;
    std::vector<ToolServiceProviders::Candidate> candidates;
    std::set<std::string> discovered{};
    std::vector<Grant> links{};
    std::map<std::string, Provider> grants{};
    struct Override {
        std::string id, host, file;
    };
    std::optional<Override> extension{};
    std::optional<Declaration> model_access{};
    std::string tasks{}, observations{};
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
};
struct Publication {
    ToolFacetManifest manifest;
    Snapshot snapshot;
};
using Plan = std::variant<Provider, std::string>;
Plan recheck(Installation const* state, ToolServiceProviders::Candidate const* owner,
             bool discovered) noexcept;
std::variant<Declaration, std::string> tokenizer_launch(std::string root,
                                                        LanguageRuntimeOptions runtime) noexcept;
using Inventory = std::variant<Installation, std::string>;
using Compiled = std::variant<Publication, std::string>;
std::variant<Declaration, std::string> channel_launch(std::string root,
                                                      LanguageRuntimeOptions runtime,
                                                      std::string id, std::string version) noexcept;
Inventory discover(std::string root, LanguageRuntimeOptions runtime, ToolFacetMount mount) noexcept;
Compiled compile(Installation const* installation, std::map<std::string, Id> members, Id generation,
                 Projections const* views, std::string change) noexcept;
[[nodiscard]] inline Compiled compile(Installation const* installation,
                                      std::map<std::string, Id> members, Id generation,
                                      Projections const* views) noexcept {
    return compile(installation, transfer::move(members), transfer::move(generation), views, {});
}

bool valid_view(Json const* view, std::string_view id) noexcept;
std::optional<Json> read_object(std::string path) noexcept;
}
