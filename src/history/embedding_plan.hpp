#pragma once
#include "embedding_identity.hpp"
#include "embedding_configuration.hpp"
#include "embedding_url_policy.hpp"

namespace pal::native_v1::memory::embedding_plan {
namespace l3 = l3_inventory;
enum class Code { invalid_patch, invalid_url, identity, unrenderable };
struct Plan {
    l3::EmbeddingIdentity source, target;
    bool reembedding;
};
using Outcome = std::variant<Plan, Code>;

// No generation, provider or storage mutation. Calculate both identities
// through the same configuration identity owner used by L3 inspection.
inline Outcome prepare(std::string source, std::string patch) {
    auto edits = embedding_configuration::decode(std::move(patch));
    if (!edits)
        return Code::invalid_patch;
    if (embedding_url_policy::validate(*edits) != embedding_url_policy::Code::valid)
        return Code::invalid_url;
    auto loaded = config::parse_runtime_config(source);
    if (loaded.code != config::LoadCode::loaded)
        return Code::unrenderable;
    auto rendered = config::render_embedding_config(std::move(source), std::move(*edits));
    auto* next = std::get_if<config::EmbeddingRender>(&rendered);
    if (!next)
        return Code::unrenderable;
    auto before = embedding_identity::from_configuration(std::move(loaded.value));
    auto after = embedding_identity::from_configuration(std::move(next->configuration));
    if (!before || !after)
        return Code::identity;
    bool changed = before->provider != after->provider || before->model != after->model ||
                   before->revision != after->revision || before->processing != after->processing ||
                   before->fingerprint != after->fingerprint;
    return Plan{std::move(*before), std::move(*after), changed};
}
}
