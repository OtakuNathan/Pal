#include "epoch.hpp"

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native prompt epoch owner requires exception-disabled compilation
#endif

namespace pal::native_v1::prompt {
namespace h = history;
namespace pc = history::prompt_context;
namespace {
EpochFailure history_failure(h::TableOutcome error) {
    return {EpochCode::history, error};
}
EpochFailure author_failure(std::size_t ordinal) {
    return {EpochCode::author,
            {h::TableCode::schema, "missing or invalid authored prompt contribution"},
            {},
            {},
            {},
            ordinal};
}
EpochFailure ir_failure(ir::Error error) {
    return {EpochCode::ir, h::table_error(error)};
}
bool valid_text(std::optional<std::string> const& body) noexcept {
    return body && ir::valid_utf8(*body);
}
pc::Candidate text_candidate(ir::Role role, bool instruction, std::string body) {
    pc::Candidate value;
    value.role = role;
    value.instruction = instruction;
    value.semantic_source = pc::SemanticSource::canonical_text;
    if (!body.empty())
        value.body_parts.emplace_back(ir::Text{std::move(body)});
    return value;
}
using CompiledAuthors = std::variant<CompiledL1Surface, EpochFailure>;
CompiledAuthors compile_authors(std::vector<EpochContribution>& contributions, bool cold) {
    L1SurfaceCompileInput source;
    source.cold = cold;
    source.source.freeze_persona = !cold;
    auto count = contributions.size();
    source.source.layout.fragments.reserve(count);
    source.source.facts.reserve(count);
    if (cold)
        source.bodies.reserve(count);
    for (auto& item : contributions) {
        auto const& f = item.fragment;
        auto const& facts = item.facts;
        if (item.lifetime != ContributionLifetime::refreshable &&
            (item.lifetime != ContributionLifetime::fixed_epoch ||
             (f.target != "system" && f.target != "developer") || f.overlay || f.protocol ||
             !f.body || item.context))
            return author_failure(source.source.layout.fragments.size());
        if (!ir::valid_utf8(f.section) || !ir::valid_utf8(f.target) || !ir::valid_utf8(f.title) ||
            !ir::valid_utf8(f.block_id) || !ir::valid_utf8(facts.provider) ||
            !ir::valid_utf8(facts.normalized_tag) ||
            (cold && item.text && !ir::valid_utf8(*item.text)))
            return author_failure(source.source.layout.fragments.size());
        source.source.layout.fragments.push_back(std::move(item.fragment));
        source.source.facts.push_back(std::move(item.facts));
        if (cold)
            source.bodies.push_back(item.text ? trim_render_text(*item.text) : std::string{});
    }
    auto compiled = compile_l1_surface(Layout(1), std::move(source));
    if (compiled.base.layout.code != Code::ok)
        return EpochFailure{EpochCode::layout,         {}, {},
                            compiled.base.layout.code, {}, compiled.base.layout.ordinal};
    if (compiled.base.surface.code != Code::ok)
        return EpochFailure{EpochCode::layout,          {}, {},
                            compiled.base.surface.code, {}, compiled.base.surface.ordinal};
    // The fixed authors remain in the cold rendered instruction groups.
    // They are not part of the dynamic-source ledger, so warm restore of
    // an older preamble cannot append, withdraw or refresh their contents.
    std::erase_if(compiled.base.surface.entries, [&](auto const& entry) {
        return contributions[compiled.base.layout.blocks[entry.ordinal].ordinal].lifetime ==
               ContributionLifetime::fixed_epoch;
    });
    return compiled;
}
FixedEpochResult render_fixed(std::string epoch, CompiledL1Surface& compiled,
                              std::vector<EpochContribution> const& contributions) {
    // First admission renders only the fixed instructions. Native coverage
    // and the existing canonical durable schema remain authoritative.
    for (auto const& block : compiled.base.layout.blocks)
        if ((block.region == Region::system || block.region == Region::developer) &&
            !valid_text(contributions[block.ordinal].text))
            return author_failure(block.ordinal);
    auto digest = pc::digest(epoch);
    if (auto* failure = std::get_if<pc::Failure>(&digest))
        return EpochFailure{EpochCode::ir, {h::TableCode::plan, failure->diagnostic}};
    auto id = "preamble:" + std::get<std::string>(std::move(digest)) + ':';
    std::vector<ir::Message> stable;
    for (std::size_t i = 0; i < compiled.instructions.size(); ++i) {
        auto groups = std::move(compiled.instructions[i]);
        for (auto& group : groups.values)
            group.body = trim_render_text(std::move(group.body));
        auto rendered = render_groups(std::move(groups));
        if (rendered.code != RenderCode::ok)
            return EpochFailure{EpochCode::render, {}, {}, {}, rendered.code, rendered.ordinal};
        if (rendered.text.empty())
            continue;
        auto role = i == 0 ? ir::Role::system : ir::Role::developer;
        ir::Message message{
            role, {ir::Text{std::move(rendered.text)}}, id + (i == 0 ? "system" : "developer")};
        message.prompt_region = ir::Region::stable_system;
        stable.push_back(std::move(message));
    }
    auto sealed = ir::NativeValues::seal_messages(std::move(stable));
    if (auto* error = std::get_if<ir::Error>(&sealed))
        return ir_failure(*error);
    return std::get<ir::MessageBatch>(std::move(sealed));
}
}
FixedEpochResult prepare_fixed_epoch(std::string epoch,
                                     std::vector<EpochContribution> contributions) {
    if (epoch.empty() || epoch.find('\0') != epoch.npos || !ir::valid_utf8(epoch))
        return author_failure(0);
    auto authored = compile_authors(contributions, true);
    if (auto* error = std::get_if<EpochFailure>(&authored))
        return *error;
    return render_fixed(std::move(epoch), std::get<CompiledL1Surface>(authored), contributions);
}
FixedSuccessorResult prepare_fixed_successor(h::OwnerStamp source,
                                             std::vector<EpochContribution> contributions) {
    if (source.generation == std::numeric_limits<std::uint64_t>::max() ||
        !ir::valid_utf8(source.incarnation))
        return EpochFailure{EpochCode::cut, {}, h::Status::invalid};
    auto epoch = h::fixed_epoch_id(source.incarnation, source.generation + 1);
    auto authored = compile_authors(contributions, true);
    if (auto* error = std::get_if<EpochFailure>(&authored))
        return *error;
    auto compiled = std::get<CompiledL1Surface>(std::move(authored));
    auto fixed = render_fixed(epoch, compiled, contributions);
    if (auto* error = std::get_if<EpochFailure>(&fixed))
        return *error;
    // Derive the source baseline using the same history planner's initial
    // instruction ledger algorithm, with no active record or dynamic R.
    pc::Request plan;
    plan.boundary = "compact-fixed";
    plan.epoch = epoch;
    for (auto const& entry : compiled.base.surface.entries) {
        if (entry.kind != CandidateKind::instruction)
            continue;
        if (entry.ordinal >= compiled.base.layout.blocks.size())
            return author_failure(entry.ordinal);
        auto const& block = compiled.base.layout.blocks[entry.ordinal];
        auto& author = contributions[block.ordinal];
        if (author.context || !valid_text(author.text))
            return author_failure(block.ordinal);
        auto candidate = text_candidate(ir::Role::developer, true, std::move(*author.text));
        candidate.key = entry.key;
        candidate.title = block.title;
        plan.candidates.push_back(std::move(candidate));
    }
    auto baseline =
        pc::prepare("compact-summary", ir::Json::object(), h::MessageSeries{}, pc::ActiveIndex{},
                    std::move(plan), nullptr, nullptr,
                    [](pc::ChecklistView&) -> std::optional<pc::Failure> { return {}; });
    if (auto* error = std::get_if<pc::Failure>(&baseline))
        return EpochFailure{EpochCode::history, {h::TableCode::plan, error->diagnostic}};
    auto* result = std::get_if<pc::Plan>(&baseline);
    if (!result || !result->additions.empty() || !result->state.contains("preamble_sources"))
        return EpochFailure{EpochCode::history,
                            {h::TableCode::plan, "invalid next fixed instruction baseline"}};
    h::FixedPreambleCommit candidate{std::move(epoch), std::get<ir::MessageBatch>(std::move(fixed)),
                                     std::move(result->state["preamble_sources"])};
    if (auto valid = h::validate_fixed_preamble_commit(source, candidate); !valid)
        return history_failure(valid);
    return candidate;
}
bool valid_fixed_epoch(ir::MessageBatch const& fixed) noexcept {
    if (!fixed)
        return false;
    for (auto const& message : *fixed)
        if ((message.role != ir::Role::system && message.role != ir::Role::developer) ||
            message.prompt_region != ir::Region::stable_system ||
            message.state != ir::State::complete || message.replay ||
            message.controls.has_effort() ||
            std::any_of(message.parts.begin(), message.parts.end(),
                        [](auto const& part) { return !std::holds_alternative<ir::Text>(part); }))
            return false;
    return true;
}
EpochRead observe_epoch(h::TurnTable const& table, h::CutAuthority const& cut) {
    auto identity = table.identity();
    if (!identity.outcome)
        return history_failure(identity.outcome);
    auto current = cut.read();
    if (current.status != h::Status::ok || !current.stamp)
        return EpochFailure{EpochCode::cut,
                            {},
                            current.status == h::Status::ok ? h::Status::invalid : current.status};
    if (!ir::valid_utf8(current.stamp->incarnation))
        return EpochFailure{EpochCode::cut, {}, h::Status::invalid};
    // Same schema/spelling as the portable owner, including non-ASCII
    // incarnation escaping. Promotion changes cut revision, not this epoch.
    auto epoch = h::fixed_epoch_id(current.stamp->incarnation, current.stamp->generation);
    auto pinned = table.preamble_identity(epoch);
    if (!pinned.outcome)
        return history_failure(pinned.outcome);
    return EpochObservation{identity.table, std::move(epoch), pinned.token};
}
std::optional<EpochFailure> validate_epoch(h::TurnTable const& table, h::CutAuthority const& cut,
                                           EpochObservation observed, std::string turn,
                                           h::TableNumber active) {
    auto now = observe_epoch(table, cut);
    if (auto* error = std::get_if<EpochFailure>(&now))
        return *error;
    if (!observed.same(std::get<EpochObservation>(now)))
        return EpochFailure{EpochCode::stale,
                            {h::TableCode::stale, "prompt epoch observation changed"}};
    auto current = table.lookup(turn);
    if (!current.outcome)
        return history_failure(current.outcome);
    auto open = table.is_active(turn);
    if (!open.outcome)
        return history_failure(open.outcome);
    if (!open.seen || !active.value || current.token.value != active.value)
        return EpochFailure{EpochCode::stale,
                            {h::TableCode::stale, "active prompt record changed"}};
    return {};
}
EpochResult prepare_epoch(h::TurnTable& table, h::CutAuthority const& cut, EpochInput input,
                          bool include_refs) {
    if (auto error = validate_epoch(table, cut, input.observed, input.turn, input.active))
        return *error;
    if (!ir::valid_utf8(input.boundary) ||
        (input.runtime != RuntimePlacement::history && input.runtime != RuntimePlacement::model))
        return author_failure(0);
    const bool cold = input.observed.cold();
    auto authored = compile_authors(input.contributions, cold);
    if (auto* error = std::get_if<EpochFailure>(&authored))
        return *error;
    auto compiled = std::get<CompiledL1Surface>(std::move(authored));
    h::PromptPlanInput plan;
    plan.request.boundary = std::move(input.boundary);
    plan.request.epoch = input.observed.epoch;
    plan.request.checklist = std::move(input.checklist);
    plan.settled = std::move(input.settled);
    if (cold) {
        auto fixed = render_fixed(input.observed.epoch, compiled, input.contributions);
        if (auto* error = std::get_if<EpochFailure>(&fixed))
            return *error;
        plan.stable_payload = std::get<ir::MessageBatch>(std::move(fixed));
    }
    RenderGroups reminders;
    for (auto const& entry : compiled.base.surface.entries) {
        if (entry.ordinal >= compiled.base.layout.blocks.size())
            return author_failure(entry.ordinal);
        auto const& block = compiled.base.layout.blocks[entry.ordinal];
        auto& author = input.contributions[block.ordinal];
        if (entry.kind == CandidateKind::runtime && input.runtime == RuntimePlacement::model) {
            if (!valid_text(author.text))
                return author_failure(block.ordinal);
            auto body = trim_render_text(std::move(*author.text));
            if (!body.empty())
                reminders.values.push_back({entry.reminder_tag, std::move(body)});
            continue;
        }
        auto instruction = entry.kind == CandidateKind::instruction;
        auto role = entry.kind == CandidateKind::reference ? ir::Role::user : ir::Role::developer;
        pc::Candidate candidate;
        if (instruction || !author.context) {
            // User-reference content has its own author-controlled, typed parts
            // and rendering contract; never guess a reference from a raw string.
            if (role == ir::Role::user || author.context || !valid_text(author.text))
                return author_failure(block.ordinal);
            candidate = text_candidate(role, instruction, std::move(*author.text));
        } else {
            candidate = std::move(*author.context);
            if (candidate.role != role || candidate.instruction != instruction ||
                (!candidate.key.empty() && candidate.key != entry.key) ||
                (!candidate.title.empty() && candidate.title != block.title))
                return author_failure(block.ordinal);
        }
        if (!ir::valid_utf8(candidate.semantic) || !ir::valid_utf8(candidate.body) ||
            !ir::valid_utf8(candidate.event_id) || !ir::valid_utf8(candidate.event_key) ||
            !ir::valid_utf8(candidate.coverage_kind) ||
            !ir::valid_utf8(candidate.checklist_content))
            return author_failure(block.ordinal);
        candidate.key = entry.key;
        candidate.title = block.title;
        plan.request.candidates.push_back(std::move(candidate));
    }
    auto guidance = render_groups(std::move(reminders));
    if (guidance.code != RenderCode::ok)
        return EpochFailure{EpochCode::render, {}, {}, {}, guidance.code, guidance.ordinal};
    auto reminder = render_runtime_reminder(std::move(guidance.text), "high");
    auto prepared = table.prepare_prompt_plan(input.turn, std::move(plan), include_refs);
    if (!prepared.outcome)
        return history_failure(prepared.outcome);
    if (!prepared.mutation.outcome)
        return history_failure(prepared.mutation.outcome);
    return EpochPrepared{std::move(input.observed),
                         std::move(input.turn),
                         input.active,
                         std::move(prepared.mutation),
                         std::move(compiled.sections),
                         std::move(compiled.history_states),
                         std::move(reminder)};
}
}
