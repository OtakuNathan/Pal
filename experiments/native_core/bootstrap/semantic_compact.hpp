#pragma once
#include "compact_text_candidate.hpp"
#include "../prompt/compact_projection.hpp"
#include "pal_native/model_host_values.hpp"

namespace pal::native_v1::bootstrap {
struct SemanticCompactCandidate {
  std::string document;
  CompactTextCandidate value;
};
using SemanticCompactResult = std::variant<SemanticCompactCandidate, CompactCandidateFailure, model::Failure>;

// One explicitly requested ordinary-text summary. The actual selected
// assembly declares the compact route. The request retains its detached L
// input; no history publication, model-generated control or tools exist.
class SemanticCompactProjection {
  model::replay::CatalogBinding binding_;
  model::HostCompactRoute route_;
  ir::FrozenInput prefix_;
  model::HostCataloguePreparation preparation_;
  std::optional<std::uint64_t> measured_visible_;

  SemanticCompactProjection(model::replay::CatalogBinding binding, model::HostCompactRoute route, ir::FrozenInput prefix, model::HostCataloguePreparation input)
      : binding_(std::move(binding)), route_(route), prefix_(std::move(prefix)), preparation_(std::move(input)) {}
  static std::uint64_t visible_estimate(std::string_view text) noexcept {
    std::uint64_t ascii = 0, other = 0;
    for(unsigned char c : text) {
      if(c < 0x80) ++ascii;
      else if((c & 0xc0) != 0x80) ++other;
    }
    return other + (ascii + 3) / 4;
  }

public:
  using Prepared = std::variant<SemanticCompactProjection, history::TableOutcome>;
  [[nodiscard]] static Prepared prepare(prompt::CompactProjection const& source, model::HostCatalogueBindingReceipt selected,
                                        model::HostGenerationPolicyQuery policy, model::budget::Limits limits, std::string run) {
    namespace h = history;
    if(selected.code != model::HostCatalogCode::ok || !selected.binding || !selected.compact_route ||
       selected.compact_route->mode != model::HostCompactMode::semantic_checkpoint || !selected.compact_route->visible_tokens)
      return h::TableOutcome{h::TableCode::unsupported, "selected assembly requires a different compact strategy"};
    auto binding = std::move(*selected.binding);
    if(binding.endpoint != policy.endpoint || binding.digest != policy.digest || binding.generation != policy.generation || policy.persist ||
       !limits.catalogue_owned || limits.verify || run.empty() || !ir::valid_utf8(run) || run.find('\0') != run.npos || !source.source.wire ||
       !source.source.raw || source.source.wire->count != source.source.ids.size())
      return h::TableOutcome{h::TableCode::invalid, "invalid semantic compact source or policy"};
    // This resident composition handles ordinary dialogue only. Never
    // expose a tool/reference-bearing history via this new entrypoint.
    for(auto const& slice : source.source.raw->slices())
      for(auto const& message : slice.messages())
        for(auto const& part : message.parts)
          if(!std::holds_alternative<ir::Text>(part) && !std::holds_alternative<ir::Reasoning>(part))
            return h::TableOutcome{h::TableCode::unsupported, "semantic compact requires ordinary text history"};
    std::string instruction =
        "Produce a bounded continuity checkpoint for the preceding closed conversation as JSON only. "
        "Do not call tools or continue any task. Frozen L is the only source; preserve the user's relevant intent, "
        "requirements, facts, decisions, unresolved questions and uncertainty. Do not invent results, action plans "
        "or permissions. Use exactly this schema (all continuity values are arrays of non-empty strings):\n"
        R"({"schema":"pal.compaction.continuity.v1","kind":"pal","summary":{"summary":"Non-empty current context"},"continuity":{"constraints":[],"state":[],"decisions":[],"references":[]},"retained_result_refs":[]})"
        "\nNo external snapshots are available. Retained references must be empty. "
        "The final visible JSON checkpoint must not exceed " +
        std::to_string(selected.compact_route->visible_tokens) + " tokens.";
    auto scope = "compact:" + run;
    ir::Message tail{ir::Role::user, {ir::Text{std::move(instruction)}}, scope + ":request"};
    tail.semantic_kind = "compaction_request";
    auto encoded = ir::encode_message(tail);
    if(auto* failure = std::get_if<ir::Error>(&encoded)) return h::table_error(*failure);
    ir::Policy surface;
    surface.tool_choice = "none";
    model::budget::Input budget{{binding.endpoint, scope}, model::budget::BoundaryProfile{binding.generation, binding.digest}, "[]", {}, ""};
    budget.frozen_input = source.source.wire;
    budget.surface = model::budget::Surface{std::move(surface), {}, scope, "", ir::Json::array({std::get<ir::Json>(std::move(encoded))}).dump()};
    model::HostCataloguePreparation input{std::move(policy), {std::move(budget), limits}, false, true, true, true};
    input.require_active_route = true;
    input.semantic_checkpoint = true;
    return SemanticCompactProjection(std::move(binding), *selected.compact_route, source.source.wire, std::move(input));
  }
  [[nodiscard]] model::HostCataloguePreparation preparation() const { return preparation_; }
  using Binding = std::variant<model::BoundGenerateOpening, model::HostCataloguePrepared, model::Failure>;
  [[nodiscard]] Binding bind(model::HostCataloguePrepared receipt, std::uint32_t timeout) {
    namespace m = model;
    if(receipt.admission.code != m::HostCatalogCode::ok || !receipt.admission.storage || receipt.admission.result.decision.code != m::policy::Code::ok ||
       receipt.failure || !receipt.prepared || !receipt.prepared->input)
      return receipt;
    auto const& plan = receipt.prepared->budget.count.plan;
    if(!plan.measured || plan.policy.count != m::budget::CountAction::local || (plan.policy.admission && plan.policy.admission->compact_required))
      return receipt;
    auto seed = std::move(*receipt.prepared->input);
    if(!timeout || !seed.catalog || seed.catalog->owner != binding_.owner || seed.catalog->generation != binding_.generation ||
       seed.catalog->endpoint != binding_.endpoint || seed.catalog->digest != binding_.digest || seed.endpoint != binding_.endpoint ||
       seed.semantic_prefix != prefix_ || seed.active_input || seed.recovery || !seed.right || !ir::tool_definitions(seed.right->tools).empty() ||
       seed.right->policy.tool_choice != "none")
      return m::host_failure(m::FailureKind::invalid_request, m::Extent::not_submitted, "semantic compact measured binding changed");
    measured_visible_ = plan.policy.target ? std::max<std::uint64_t>(1, std::min(route_.visible_tokens, plan.policy.target / 2)) : route_.visible_tokens;
    m::CountProjection layout{0, "", {}};
    layout.detached = prefix_;
    return m::BoundGenerateOpening{std::move(seed), std::move(layout), timeout, false};
  }
  [[nodiscard]] SemanticCompactResult candidate(ir::ResponseRef response) const {
    namespace m = model;
    if(!response || response->finish_reason != ir::Finish::stop || response->message.role != ir::Role::assistant ||
       response->message.state != ir::State::complete)
      return m::host_failure(m::FailureKind::protocol, m::Extent::submitted, "semantic compact requires a completed text checkpoint");
    std::string document;
    for(auto const& part : response->message.parts) {
      if(auto* text = std::get_if<ir::Text>(&part)) document += text->text;
      else if(!std::holds_alternative<ir::Reasoning>(part))
        return m::host_failure(m::FailureKind::protocol, m::Extent::submitted, "semantic compact response contains non-text output");
    }
    if(!measured_visible_ || !ir::valid_utf8(document) || visible_estimate(document) > *measured_visible_)
      return CompactCandidateFailure{history::checkpoint::Code::validation, "semantic compact visible output exceeds bound"};
    auto validated = prepare_compact_text(document);
    if(auto* failure = std::get_if<CompactCandidateFailure>(&validated)) return std::move(*failure);
    auto value = std::get<CompactTextCandidate>(std::move(validated));
    if(visible_estimate(value.rendered) > *measured_visible_)
      return CompactCandidateFailure{history::checkpoint::Code::validation, "rendered compact checkpoint exceeds bound"};
    return SemanticCompactCandidate{std::move(document), std::move(value)};
  }
};
}
