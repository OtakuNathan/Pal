#pragma once
#include "compact_opaque_candidate.hpp"
#include "../prompt/compact_projection.hpp"
#include "../model/compact_result.hpp"

namespace pal::native_v1::bootstrap {
// The ordinary-dialogue composition compacts only L and measures its exact successor.
// The selected model owner owns the wire-specific opaque program and
// successor count. No Python adapter, provider URL, or credentials here.
class OpaqueCompactProjection {
    model::replay::CatalogBinding binding_;
    ir::FrozenInput prefix_;
    model::HostCataloguePreparation preparation_;

    OpaqueCompactProjection(model::replay::CatalogBinding binding, ir::FrozenInput prefix,
                            model::HostCataloguePreparation value)
        : binding_(std::move(binding)), prefix_(std::move(prefix)), preparation_(std::move(value)) {
    }

  public:
    using Prepared = std::variant<OpaqueCompactProjection, history::TableOutcome>;
    [[nodiscard]] static Prepared prepare(prompt::CompactProjection const& source,
                                          model::HostCatalogueBindingReceipt selected,
                                          model::HostGenerationPolicyQuery policy,
                                          model::budget::Limits limits, std::string run,
                                          ir::ToolBatch tools = {}) {
        namespace h = history;
        if (selected.code != model::HostCatalogCode::ok || !selected.binding ||
            !selected.compact_route ||
            selected.compact_route->mode != model::HostCompactMode::opaque_window)
            return h::TableOutcome{h::TableCode::unsupported,
                                   "selected assembly requires a different compact strategy"};
        auto binding = std::move(*selected.binding);
        auto const& successor = source.successor.value;
        auto layout =
            successor ? model::replay::ordinary_successor_layout(successor->wire) : std::nullopt;
        if (binding.endpoint != policy.endpoint || binding.digest != policy.digest ||
            binding.generation != policy.generation || policy.persist || !limits.catalogue_owned ||
            limits.verify || run.empty() || !ir::valid_utf8(run) || run.find('\0') != run.npos ||
            !source.source.wire || !source.source.raw ||
            source.source.wire->count != source.source.ids.size() || !source.successor.value ||
            !source.successor.value->wire ||
            source.successor.value->wire->count != source.successor.value->ids.size() || !layout ||
            *layout != successor->leading ||
            (!source.active_tail && *layout < successor->ids.size()))
            return h::TableOutcome{
                h::TableCode::invalid,
                "opaque compact requires exact frozen L and admitted successor R"};
        auto scope = "compact:" + run;
        ir::Policy surface;
        surface.tool_choice = "none";
        model::budget::Input budget{
            {binding.endpoint, scope},
            model::budget::BoundaryProfile{binding.generation, binding.digest},
            "[]",
            {},
            ""};
        budget.frozen_input = source.source.wire;
        if (selected.compact_route->retain_tools)
            budget.frozen_tools = std::move(tools);
        budget.surface = model::budget::Surface{std::move(surface), {}, scope, "", ""};
        limits.compact = true;
        model::HostCataloguePreparation input{
            std::move(policy), {std::move(budget), limits}, false, true, true, true};
        input.require_active_route = true;
        input.opaque_checkpoint = true;
        input.opaque_successor = source.successor.value->wire;
        return OpaqueCompactProjection(std::move(binding), source.source.wire, std::move(input));
    }
    [[nodiscard]] model::HostCataloguePreparation preparation() const {
        return preparation_;
    }
    using Binding =
        std::variant<model::BoundOpaqueAdvance, model::HostCataloguePrepared, model::Failure>;
    [[nodiscard]] Binding bind(model::HostCataloguePrepared receipt, std::uint32_t timeout) {
        namespace m = model;
        if (receipt.admission.code != m::HostCatalogCode::ok || !receipt.admission.storage ||
            receipt.admission.result.decision.code != m::policy::Code::ok || receipt.failure ||
            !receipt.prepared || !receipt.prepared->input || !receipt.attempt.value ||
            !receipt.prepared->budget.count.plan.measured)
            return receipt;
        auto seed = std::move(*receipt.prepared->input);
        if (!timeout || !seed.catalog || seed.catalog->owner != binding_.owner ||
            seed.catalog->generation != binding_.generation ||
            seed.catalog->endpoint != binding_.endpoint ||
            seed.catalog->digest != binding_.digest || seed.endpoint != binding_.endpoint ||
            seed.opaque_prefix != prefix_ ||
            seed.opaque_successor != preparation_.opaque_successor || seed.semantic_prefix ||
            seed.active_input || !seed.right ||
            (preparation_.budget.request.frozen_tools
                 ? preparation_.budget.request.frozen_tools != seed.right->tools
                 : !ir::tool_definitions(seed.right->tools).empty()) ||
            seed.right->policy.tool_choice != "none")
            return m::host_failure(m::FailureKind::invalid_request, m::Extent::not_submitted,
                                   "opaque compact measured binding changed");
        m::CountProjection layout{0, "", {}};
        layout.detached = prefix_;
        return m::BoundOpaqueAdvance{
            receipt.attempt,
            m::BoundGenerateOpening{std::move(seed), std::move(layout), timeout, false}, false,
            m::GenerationAccounting::human};
    }
    using Candidate = std::variant<CompactOpaqueCandidate, CompactCandidateFailure, model::Failure>;
    [[nodiscard]] Candidate candidate(model::compact::CatalogueResult result) const {
        namespace m = model;
        if (!result.output.value || !result.marker.value || result.endpoint != binding_.endpoint ||
            result.marker.value->endpoint != result.endpoint ||
            result.marker.value->model != result.model ||
            m::replay::text(result.marker.value->fields, "adapter") !=
                "native-assembly.v1:" + binding_.digest ||
            !result.tokens || !result.marker.value->fields.contains("input_token_upper_bound") ||
            result.marker.value->fields["input_token_upper_bound"] != result.tokens)
            return m::host_failure(m::FailureKind::protocol, m::Extent::submitted,
                                   "opaque compact result binding changed");
        // This materialization uses the model replay contract, not a
        // reconstructed provider request. Memory consumes the detached value.
        auto replay = m::compact::materialize_result(std::move(result));
        if (auto* error = std::get_if<ir::Error>(&replay))
            return CompactCandidateFailure{history::checkpoint::Code::validation,
                                           std::string(error->diagnostic)};
        auto validated = prepare_compact_opaque(std::get<ir::Replay>(std::move(replay)));
        if (auto* error = std::get_if<CompactCandidateFailure>(&validated))
            return std::move(*error);
        return std::get<CompactOpaqueCandidate>(std::move(validated));
    }
};
}
