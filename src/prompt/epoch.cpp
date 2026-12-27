#include "../include/pal_native/drain.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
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
bool valid_text(std::optional<std::string> const* body) noexcept {
    return *body && ir::valid_utf8(**body);
}
pc::Candidate text_candidate(ir::Role role, bool instruction, std::string body) {
    pc::Candidate value;
    value.role = role;
    value.instruction = instruction;
    value.semantic_source = pc::SemanticSource::canonical_text;
    if (!body.empty())
        value.body_parts.emplace_back(ir::Text{transfer::move(body)});
    return value;
}
struct EpochAuthors {
    CompiledL1Surface surface;
    std::vector<EpochContribution> contributions;
    FixedEpochResult render_fixed(std::string epoch);
    EpochResult prepare(h::TurnTable* table, EpochInput input, bool cold, bool include_refs);
};
using CompiledAuthors = std::variant<EpochAuthors, EpochFailure>;
CompiledAuthors compile_authors(std::vector<EpochContribution> contributions, bool cold) {
    L1SurfaceCompileInput source;
    source.cold = cold;
    source.source.freeze_persona = !cold;
    auto count = contributions.size();
    source.source.layout.fragments.reserve(count);
    source.source.facts.reserve(count);
    if (cold)
        source.bodies.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        auto const* f = &contributions[index].fragment;
        if (contributions[index].lifetime == ContributionLifetime::fixed_epoch &&
            f->section == "core_policies")
            source.resident_preamble = true;
        auto const* facts = &contributions[index].facts;
        if (contributions[index].lifetime != ContributionLifetime::refreshable &&
            (contributions[index].lifetime != ContributionLifetime::fixed_epoch ||
             (f->target != "system" && f->target != "developer") || f->overlay || f->protocol ||
             !f->body || contributions[index].context))
            return author_failure(source.source.layout.fragments.size());
        if (!ir::valid_utf8(f->section) || !ir::valid_utf8(f->target) ||
            !ir::valid_utf8(f->title) || !ir::valid_utf8(f->block_id) ||
            !ir::valid_utf8(facts->provider) || !ir::valid_utf8(facts->normalized_tag) ||
            (cold && contributions[index].text && !ir::valid_utf8(*contributions[index].text)))
            return author_failure(source.source.layout.fragments.size());
        source.source.layout.fragments.push_back(std::exchange(contributions[index].fragment, {}));
        source.source.facts.push_back(std::exchange(contributions[index].facts, {}));
        if (cold)
            source.bodies.push_back(contributions[index].text
                                        ? trim_render_text(*contributions[index].text)
                                        : std::string{});
    }
    auto compiled = compile_l1_surface(Layout(1), transfer::move(source));
    if (compiled.base.layout.code != Code::ok)
        return EpochFailure{EpochCode::layout,         {}, {},
                            compiled.base.layout.code, {}, compiled.base.layout.ordinal};
    if (compiled.base.surface.code != Code::ok)
        return EpochFailure{EpochCode::layout,          {}, {},
                            compiled.base.surface.code, {}, compiled.base.surface.ordinal};
    // The fixed authors remain in the cold rendered instruction groups.
    // They are not part of the dynamic-source ledger, so warm restore of
    // an older preamble cannot append, withdraw or refresh their contents.
    auto entries = std::exchange(compiled.base.surface.entries, {});
    compiled.base.surface.entries.reserve(entries.size());
    for (auto entry : transfer::Drain{transfer::move(entries)}) {
        if (contributions[compiled.base.layout.blocks[entry.ordinal].ordinal].lifetime !=
            ContributionLifetime::fixed_epoch)
            compiled.base.surface.entries.emplace_back(transfer::move(entry));
    }
    return EpochAuthors{transfer::move(compiled), transfer::move(contributions)};
}
FixedEpochResult EpochAuthors::render_fixed(std::string epoch) {
    // First admission renders only the fixed instructions. Native coverage
    // and the existing canonical durable schema remain authoritative.
    for (auto block = surface.base.layout.blocks.cbegin();
         block != surface.base.layout.blocks.cend(); ++block)
        if ((block->region == Region::system || block->region == Region::developer) &&
            !valid_text(&contributions[block->ordinal].text))
            return author_failure(block->ordinal);
    auto digest = pc::digest(epoch);
    if (std::holds_alternative<pc::Failure>(digest))
        return EpochFailure{
            EpochCode::ir,
            {h::TableCode::plan, std::get<pc::Failure>(transfer::move(digest)).diagnostic}};
    auto id = "preamble:" + std::get<std::string>(transfer::move(digest)) + ':';
    std::vector<ir::Message> stable;
    for (std::size_t i = 0; i < surface.instructions.size(); ++i) {
        auto groups = std::exchange(surface.instructions[i], {});
        for (auto group = groups.values.begin(); group != groups.values.end(); ++group)
            group->body.assign(trim_render_text(std::exchange(group->body, {})));
        auto rendered = render_groups(transfer::move(groups));
        if (rendered.code != RenderCode::ok)
            return EpochFailure{EpochCode::render, {}, {}, {}, rendered.code, rendered.ordinal};
        if (rendered.text.empty())
            continue;
        auto role = i == 0 ? ir::Role::system : ir::Role::developer;
        ir::Message message{role,
                            {ir::Text{transfer::move(rendered).text}},
                            id + (i == 0 ? "system" : "developer")};
        message.prompt_region = ir::Region::stable_system;
        stable.push_back(transfer::move(message));
    }
    auto sealed = ir::NativeValues::seal_messages(transfer::move(stable));
    if (std::holds_alternative<ir::Error>(sealed))
        return ir_failure(std::get<ir::Error>(transfer::move(sealed)));
    return std::get<ir::MessageBatch>(transfer::move(sealed));
}
}
FixedEpochResult prepare_fixed_epoch(std::string epoch,
                                     std::vector<EpochContribution> contributions) {
    if (epoch.empty() || epoch.find('\0') != epoch.npos || !ir::valid_utf8(epoch))
        return author_failure(0);
    auto authored = compile_authors(transfer::move(contributions), true);
    if (std::holds_alternative<EpochFailure>(authored))
        return std::get<EpochFailure>(transfer::move(authored));
    return std::get<EpochAuthors>(authored).render_fixed(transfer::move(epoch));
}
FixedSuccessorResult prepare_fixed_successor(h::OwnerStamp source,
                                             std::vector<EpochContribution> contributions) {
    if (source.generation == std::numeric_limits<std::uint64_t>::max() ||
        !ir::valid_utf8(source.incarnation))
        return EpochFailure{EpochCode::cut, {}, h::Status::invalid};
    auto epoch = h::fixed_epoch_id(source.incarnation, source.generation + 1);
    auto authored = compile_authors(transfer::move(contributions), true);
    if (std::holds_alternative<EpochFailure>(authored))
        return std::get<EpochFailure>(transfer::move(authored));
    auto authors = std::get<EpochAuthors>(transfer::move(authored));
    auto fixed = authors.render_fixed(epoch);
    if (std::holds_alternative<EpochFailure>(fixed))
        return std::get<EpochFailure>(transfer::move(fixed));
    // Derive the source baseline using the same history planner's initial
    // instruction ledger algorithm, with no active record or dynamic R.
    pc::Request plan;
    plan.boundary.assign("compact-fixed");
    plan.epoch.assign(epoch);
    for (auto entry = authors.surface.base.surface.entries.cbegin();
         entry != authors.surface.base.surface.entries.cend(); ++entry) {
        if (entry->kind != CandidateKind::instruction)
            continue;
        if (entry->ordinal >= authors.surface.base.layout.blocks.size())
            return author_failure(entry->ordinal);
        auto const* block = &authors.surface.base.layout.blocks[entry->ordinal];
        auto* author = &authors.contributions[block->ordinal];
        if (author->context || !valid_text(&author->text))
            return author_failure(block->ordinal);
        auto candidate =
            text_candidate(ir::Role::developer, true, std::exchange(*author->text, {}));
        candidate.key.assign(entry->key);
        candidate.title.assign(block->title);
        plan.candidates.push_back(transfer::move(candidate));
    }
    struct EmptyBaseline {
        ir::Json metadata = ir::Json::object();
        pc::ActiveIndex visible{};
        pc::PlanResult prepare(pc::Request plan) {
            return pc::PlanBuilder{}.prepare(
                "compact-summary", &metadata, h::MessageSeries{}, &visible, transfer::move(plan),
                nullptr, nullptr,
                [](pc::ChecklistView*) -> std::optional<pc::Failure> { return {}; });
        }
    };
    auto baseline = EmptyBaseline{}.prepare(transfer::move(plan));
    if (std::holds_alternative<pc::Failure>(baseline))
        return EpochFailure{
            EpochCode::history,
            {h::TableCode::plan, std::get<pc::Failure>(transfer::move(baseline)).diagnostic}};

    if (!std::holds_alternative<pc::Plan>(baseline) ||
        !std::get<pc::Plan>(baseline).additions.empty() ||
        !std::get<pc::Plan>(baseline).state.contains("preamble_sources"))
        return EpochFailure{EpochCode::history,
                            {h::TableCode::plan, "invalid next fixed instruction baseline"}};
    h::FixedPreambleCommit candidate{
        transfer::move(epoch), std::get<ir::MessageBatch>(transfer::move(fixed)),
        std::exchange(std::get<pc::Plan>(baseline).state["preamble_sources"], {})};
    if (auto valid = candidate.validate(source.incarnation, source.generation); !valid)
        return history_failure(valid);
    return candidate;
}
bool valid_fixed_epoch(ir::MessageBatch const* fixed) noexcept {
    if (!*fixed)
        return false;
    for (auto message = fixed->get()->cbegin(); message != fixed->get()->cend(); ++message)
        if ((message->role != ir::Role::system && message->role != ir::Role::developer) ||
            message->prompt_region != ir::Region::stable_system ||
            message->state != ir::State::complete || message->replay ||
            message->controls.has_effort() ||
            read_range::any(message->parts.begin(), message->parts.end(), [](auto const* part) {
                return !std::holds_alternative<ir::Text>(*part);
            }))
            return false;
    return true;
}
EpochRead observe_epoch(h::TurnTable const* table, h::CutAuthority const* cut) {
    auto identity = table->identity();
    if (!identity.outcome)
        return history_failure(identity.outcome);
    auto current = cut->read();
    if (current.status != h::Status::ok || !current.stamp)
        return EpochFailure{EpochCode::cut,
                            {},
                            current.status == h::Status::ok ? h::Status::invalid : current.status};
    if (!ir::valid_utf8(current.stamp->incarnation))
        return EpochFailure{EpochCode::cut, {}, h::Status::invalid};
    // Same schema/spelling as the portable owner, including non-ASCII
    // incarnation escaping. Promotion changes cut revision, not this epoch.
    auto epoch = h::fixed_epoch_id(current.stamp->incarnation, current.stamp->generation);
    auto pinned = table->preamble_identity(epoch);
    if (!pinned.outcome)
        return history_failure(pinned.outcome);
    return EpochObservation{identity.table, transfer::move(epoch), pinned.token};
}
std::optional<EpochFailure> validate_epoch(h::TurnTable const* table, h::CutAuthority const* cut,
                                           EpochObservation observed, std::string turn,
                                           h::TableNumber active) {
    auto now = observe_epoch(table, cut);
    if (std::holds_alternative<EpochFailure>(now))
        return std::get<EpochFailure>(transfer::move(now));
    if (!observed.same(&(std::get<EpochObservation>(now))))
        return EpochFailure{EpochCode::stale,
                            {h::TableCode::stale, "prompt epoch observation changed"}};
    auto current = table->lookup(turn);
    if (!current.outcome)
        return history_failure(current.outcome);
    auto open = table->is_active(turn);
    if (!open.outcome)
        return history_failure(open.outcome);
    if (!open.seen || !active.value || current.token.value != active.value)
        return EpochFailure{EpochCode::stale,
                            {h::TableCode::stale, "active prompt record changed"}};
    return {};
}
EpochResult prepare_epoch(h::TurnTable* table, h::CutAuthority const* cut, EpochInput input,
                          bool include_refs) {
    if (auto error = validate_epoch(table, cut, input.observed, input.turn, input.active))
        return *error;
    if (!ir::valid_utf8(input.boundary) ||
        (input.runtime != RuntimePlacement::history && input.runtime != RuntimePlacement::model))
        return author_failure(0);
    const bool cold = input.observed.cold();
    auto authored = compile_authors(std::exchange(input.contributions, {}), cold);
    if (std::holds_alternative<EpochFailure>(authored))
        return std::get<EpochFailure>(transfer::move(authored));
    return std::get<EpochAuthors>(authored).prepare(table, transfer::move(input), cold,
                                                    include_refs);
}
EpochResult EpochAuthors::prepare(h::TurnTable* table, EpochInput input, bool cold,
                                  bool include_refs) {
    h::PromptPlanInput plan{.settled = std::exchange(input.settled, {})};
    plan.request.boundary.assign(std::exchange(input.boundary, {}));
    plan.request.epoch.assign(input.observed.epoch);
    if (input.checklist)
        plan.request.checklist.emplace(*std::exchange(input.checklist, std::nullopt));
    if (cold) {
        auto fixed = render_fixed(input.observed.epoch);
        if (std::holds_alternative<EpochFailure>(fixed))
            return std::get<EpochFailure>(transfer::move(fixed));
        plan.stable_payload.emplace<ir::MessageBatch>(
            std::get<ir::MessageBatch>(transfer::move(fixed)));
    }
    RenderGroups reminders;
    for (auto entry = surface.base.surface.entries.cbegin();
         entry != surface.base.surface.entries.cend(); ++entry) {
        if (entry->ordinal >= surface.base.layout.blocks.size())
            return author_failure(entry->ordinal);
        auto const* block = &surface.base.layout.blocks[entry->ordinal];
        auto* author = &contributions[block->ordinal];
        if (entry->kind == CandidateKind::runtime && input.runtime == RuntimePlacement::model) {
            if (!valid_text(&author->text))
                return author_failure(block->ordinal);
            auto body = trim_render_text(std::exchange(*author->text, {}));
            if (!body.empty())
                reminders.values.push_back({entry->reminder_tag, transfer::move(body)});
            continue;
        }
        auto instruction = entry->kind == CandidateKind::instruction;
        auto role = entry->kind == CandidateKind::reference ? ir::Role::user : ir::Role::developer;
        const bool from_text = instruction || !author->context;
        // Reference parts are supplied by the author and cannot be inferred from text.
        if (from_text && (role == ir::Role::user || author->context || !valid_text(&author->text)))
            return author_failure(block->ordinal);
        auto candidate = from_text
                             ? text_candidate(role, instruction, std::exchange(*author->text, {}))
                             : *std::exchange(author->context, std::nullopt);
        if (!from_text && (candidate.role != role || candidate.instruction != instruction ||
                           (!candidate.key.empty() && candidate.key != entry->key) ||
                           (!candidate.title.empty() && candidate.title != block->title)))
            return author_failure(block->ordinal);
        if (!ir::valid_utf8(candidate.semantic) || !ir::valid_utf8(candidate.body) ||
            !ir::valid_utf8(candidate.event_id) || !ir::valid_utf8(candidate.event_key) ||
            !ir::valid_utf8(candidate.coverage_kind) ||
            !ir::valid_utf8(candidate.checklist_content))
            return author_failure(block->ordinal);
        candidate.key.assign(entry->key);
        candidate.title.assign(block->title);
        plan.request.candidates.push_back(transfer::move(candidate));
    }
    auto guidance = render_groups(transfer::move(reminders));
    if (guidance.code != RenderCode::ok)
        return EpochFailure{EpochCode::render, {}, {}, {}, guidance.code, guidance.ordinal};
    auto reminder = render_runtime_reminder(transfer::move(guidance).text, "high");
    auto prepared = table->prepare_prompt_plan(input.turn, transfer::move(plan), include_refs);
    if (!prepared.outcome)
        return history_failure(prepared.outcome);
    if (!prepared.mutation.outcome)
        return history_failure(prepared.mutation.outcome);
    return EpochPrepared{std::exchange(input.observed, {}),
                         std::exchange(input.turn, {}),
                         input.active,
                         transfer::move(prepared).mutation,
                         std::exchange(surface.sections, {}),
                         std::exchange(surface.history_states, {}),
                         transfer::move(reminder)};
}
}
