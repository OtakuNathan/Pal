#include "budget_book.hpp"
#include "recovery_budget.hpp"
#include "ir_test_support.hpp"
#include <cstdlib>
#include <source_location>
#include <cstdio>
namespace ir = pal::native_v1::ir;
namespace b = pal::native_v1::model::budget;
void check(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::fprintf(stderr, "budget book check %u\n", where.line());
        std::abort();
    }
}
ir::Message text(ir::Role role, std::string id, std::string value,
                 ir::Scope scope = ir::Scope::persistent) {
    ir::Message message;
    message.role = role;
    message.message_id = std::move(id);
    message.parts.emplace_back(ir::Text{std::move(value)});
    message.instruction_scope = scope;
    return message;
}
ir::MessageBatch batch(std::vector<ir::Message> values) {
    return ir_test::take(ir::NativeValues::seal_messages(std::move(values)));
}
ir::Request request(std::vector<ir::Message> values, std::vector<ir::ToolDefinition> tools = {}) {
    ir::Request r;
    r.messages = batch(std::move(values));
    r.tools = ir_test::take(ir::NativeValues::seal_tools(std::move(tools)));
    r.policy.max_output_tokens = 100;
    return r;
}
std::string encode(ir::Request const& r) {
    return ir_test::take(ir::encode_request(&r)).dump();
}
std::string encode(ir::Message const& m) {
    return ir_test::take(ir::encode_message(&m)).dump();
}
std::uint64_t expected(ir::Request const& r) {
    return ir_test::take(b::estimate(&r));
}
int main() {
    auto system = text(ir::Role::system, "system", "rules");
    auto expired = text(ir::Role::developer, "expired", "old once", ir::Scope::next_user_message);
    auto user = text(ir::Role::user, "u", "你好");
    auto reply = text(ir::Role::assistant, "a", "response");
    auto next = text(ir::Role::user, "next", "🐔");
    {
        // Independent flat measurement covers absent, first and late boundaries,
        // including tails which skip the only boundary.
        for (auto rows : std::vector<std::vector<ir::Message>>{{system, expired, reply},
                                                               {user, expired, reply},
                                                               {system, expired, user},
                                                               {expired, user, reply}}) {
            std::vector<b::Segment> parts;
            for (auto row : rows)
                parts.push_back(
                    ir_test::take(b::segment_facts(ir::MessageRange(batch({std::move(row)})))));
            b::Sequence aggregated;
            check(!aggregated.append(ir_test::take(b::aggregate_stable(std::move(parts)))));
            for (std::size_t first = 0; first <= rows.size(); ++first) {
                auto tail = batch(std::vector<ir::Message>(rows.begin() + first, rows.end()));
                auto flat = ir_test::take(b::measure_messages(&tail));
                auto measured = ir_test::take(b::measure_tail(&aggregated, first));
                check(flat.chars == measured.chars &&
                      flat.native_tokens == measured.native_tokens &&
                      flat.image == measured.image && flat.native_window == measured.native_window);
            }
        }
    }
    auto stable = batch({system, expired});
    auto preamble = ir::Json::array().dump();
    ir::ToolDefinition tool{"read", "工具", {{"x", 1}, {"y", true}}};
    auto first = request({user}, {tool});
    first.request_instructions = "once";
    {
        auto envelope = ir_test::take(ir::encode_request(&first));
        check(std::holds_alternative<ir::Error>(
            ir::decode_request_with_tools(envelope, {}, first.tools)));
        auto inline_copy = ir_test::take(ir::decode_request(envelope));
        check(inline_copy->tools != first.tools &&
              b::tools_equal(ir::tool_definitions(&inline_copy->tools),
                             ir::tool_definitions(&first.tools)));
        envelope["tools"] = ir::Json::array();
        auto held =
            ir_test::take(ir::decode_request_with_tools(std::move(envelope), {}, first.tools));
        check(held->tools == first.tools && held->tools->unique_names);
        check(ir_test::take(ir::encode_request(&*held.get())) ==
              ir_test::take(ir::encode_request(&first)));
        auto duplicates = ir_test::take(ir::NativeValues::seal_tools({tool, tool}));
        check(!duplicates->unique_names && duplicates->definitions.size() == 2);
        auto invalid = tool;
        invalid.input_schema = nullptr;
        check(
            std::holds_alternative<ir::Error>(ir::NativeValues::seal_tools({std::move(invalid)})));
    }
    b::Book book;
    auto input = [&](ir::Request const& r, std::vector<ir::MessageBatch> pins = {}) {
        if (pins.empty())
            pins = {stable};
        return b::Input{{"endpoint", "scope"},
                        "key",
                        preamble,
                        ir::StableBatchList(std::move(pins)),
                        encode(r)};
    };
    {
        namespace rec = pal::native_v1::model::recovery;
        b::Book recovery_book;
        auto scoped = text(ir::Role::developer, "scoped", "only until next user",
                           ir::Scope::next_user_message);
        auto original = request({user, scoped}, {tool});
        original.request_instructions = "once";
        auto seed = recovery_book.measure_request(input(original), false, {}, true);
        check(seed.reply && bool(seed.recovery));
        auto added = batch({reply, next});
        b::Limits limits{4096, 0, 128, 1024, 0, 4096, true, true, false};
        auto owned = ir_test::take(b::recovery_plan(seed.recovery, added, limits));
        auto combined = original;
        combined.policy.max_output_tokens = 128;
        combined.messages = batch({user, scoped, reply, next});
        auto oracle = recovery_book.measure(input(combined));
        auto measured = owned.plan.measured;
        check(oracle && measured && oracle.estimate == measured.estimate &&
              oracle.growth == measured.growth && oracle.baseline == measured.baseline &&
              oracle.matched == measured.matched &&
              oracle.native_window == measured.native_window &&
              oracle.uncertain == measured.uncertain && measured.prepared_stable == 0);
        // A scoped instruction expires as the new user boundary arrives, but
        // the stable historical facts were never decoded again.
        auto source = request({user}, {tool});
        source.request_instructions = "once";
        auto prior = recovery_book.measure_request(input(source), true);
        check(prior.reply && prior.usage);
        check(bool(recovery_book.remember_usage({prior.usage, "key", encode(reply), 250})));
        auto matched = request({user, reply, next, scoped}, {tool});
        matched.request_instructions = "once";
        auto matched_seed = recovery_book.measure_request(input(matched), false, {}, true);
        check(matched_seed.reply && matched_seed.reply.matched &&
              matched_seed.reply.baseline == 250);
        auto third = text(ir::Role::assistant, "third", "tail");
        auto fourth = text(ir::Role::user, "fourth", "continue");
        auto appended = batch({third, fourth});
        auto incremental = ir_test::take(b::recovery_plan(matched_seed.recovery, appended, limits));
        auto matched_full = matched;
        matched_full.policy.max_output_tokens = 128;
        matched_full.messages = batch({user, reply, next, scoped, third, fourth});
        auto measured_full = recovery_book.measure(input(matched_full));
        check(measured_full && incremental.plan.measured &&
              measured_full.estimate == incremental.plan.measured.estimate &&
              measured_full.growth == incremental.plan.measured.growth &&
              measured_full.baseline == incremental.plan.measured.baseline &&
              incremental.plan.measured.matched && incremental.plan.measured.prepared_stable == 0);

        // Exact physically joined count is required before candidate admission.
        auto counted_plan = incremental;
        counted_plan.plan.policy.count = b::CountAction::required;
        counted_plan.plan.policy.terms = b::CountTerms{3000, 3000, 0, 1024, 500, 250, false, true};
        auto held = ir_test::take(ir::NativeValues::seal_request(matched_full));
        ir::Response response;
        response.message = third;
        response.finish_reason = ir::Finish::length;
        auto pin = ir_test::take(ir::NativeValues::seal_response(std::move(response)));
        rec::BudgetAttempt count(5, 1, 128, pin, {held, appended}, counted_plan);
        check(count.state() == rec::BudgetAttempt::State::Counting);
        check(std::holds_alternative<pal::native_v1::model::Failure>(count.settle(5)));
        check(!count.report(4, 10) && count.report(5, 10) && !count.report(5, 11));
        check(!count.joined(4) && count.joined(5));
        auto settled = count.settle(5);
        check(std::holds_alternative<rec::BudgetReceipt>(settled) &&
              std::get<rec::BudgetReceipt>(settled).admitted);
        check(!count.consume(7, 1, 128, pin));
        auto admitted = count.consume(6, 1, 128, pin);
        check(admitted && admitted->request == held && !count.consume(6, 1, 128, pin));

        rec::BudgetAttempt missing(9, 1, 128, pin, {held, appended}, counted_plan);
        check(missing.joined(9));
        check(std::holds_alternative<pal::native_v1::model::Failure>(missing.settle(9)));
        check(!missing.consume(10, 1, 128, pin));
    }
    {
        b::Book typed_book;
        auto typed = [&](ir::Request const& r, bool suffix = true) {
            auto value = input(r);
            value.right.clear();
            value.frozen_tools = r.tools;
            value.surface =
                b::Surface{r.policy, r.model_hint, r.logical_scope_id, r.request_instructions,
                           suffix ? ir_test::take(ir::encode_messages(r.messages)).dump() : ""};
            return value;
        };
        auto authored = first;
        authored.model_hint = "model";
        authored.logical_scope_id = "scope";
        authored.policy.temperature = 0.25;
        authored.policy.thinking_level = ir::Thinking::high;
        authored.policy.tool_choice = "none";
        auto raw = typed_book.measure_request(input(authored));
        auto owned = typed_book.measure_request(typed(authored));
        check(raw.reply && owned.reply && raw.reply.estimate == owned.reply.estimate);
        check(owned.right->tools == authored.tools &&
              ir_test::take(ir::encode_request(&*raw.right.get())) ==
                  ir_test::take(ir::encode_request(&*owned.right.get())));
        auto empty = authored;
        empty.messages = batch({});
        auto first_empty = typed_book.measure_request(typed(empty, false));
        auto second_empty = typed_book.measure_request(typed(empty, false));
        check(first_empty.reply && second_empty.reply &&
              first_empty.right->messages == second_empty.right->messages);
        check(first_empty.reply.estimate == typed_book.measure(input(empty)).estimate);
        auto conflict = typed(authored);
        conflict.right = encode(authored);
        check(typed_book.measure(std::move(conflict)).code == b::Code::schema);
        auto malformed = typed(authored);
        malformed.surface->suffix = "{";
        check(typed_book.measure(std::move(malformed)).code == b::Code::syntax);
        auto wrong = typed(authored);
        wrong.surface->suffix = "{}";
        check(typed_book.measure(std::move(wrong)).code == b::Code::schema);
        auto invalid = typed(authored);
        invalid.surface->policy.max_output_tokens = 0;
        check(typed_book.measure(std::move(invalid)).code == b::Code::schema);
    }
    {
        b::Book profiles;
        const b::BoundaryProfile old{1, std::string(64, 'a')}, live{2, std::string(64, 'a')},
            changed{2, std::string(64, 'b')};
        auto source = first;
        source.policy.thinking_level = ir::Thinking::high;
        source.policy.thinking_budget_tokens = 20;
        auto measured = input(source);
        measured.boundary = old;
        auto receipt = profiles.measure_request(std::move(measured), true);
        check(receipt.reply && bool(receipt.usage));
        check(bool(profiles.remember_usage({receipt.usage, live, encode(reply), 142})));
        auto next_request = source;
        next_request.messages = batch({next});
        auto measure = [&](ir::Request const& r, b::BoundarySelection identity,
                           std::string scope = "scope") {
            auto value = input(r, {stable, batch({user, reply})});
            value.boundary = std::move(identity);
            value.key.scope = std::move(scope);
            return profiles.measure(std::move(value));
        };
        check(measure(next_request, live).baseline == 142);
        check(!measure(next_request, old).matched && !measure(next_request, changed).matched);
        check(!measure(next_request, live, "other").matched);
        check(!measure(next_request, "legacy").matched);
        auto wrong = next_request;
        wrong.policy.tool_choice = "none";
        check(!measure(wrong, live).matched);
        wrong = next_request;
        wrong.policy.thinking_level = ir::Thinking::low;
        check(!measure(wrong, live).matched);
        wrong = next_request;
        wrong.policy.thinking_budget_tokens = 21;
        check(!measure(wrong, live).matched);
        wrong = next_request;
        wrong.policy.thinking_budget_tokens.reset();
        check(!measure(wrong, live).matched);
        check(measure(next_request, live).baseline == 142);
        check(measure(next_request, b::BoundaryProfile{0, live.configuration}).code ==
              b::Code::schema);
        check(measure(next_request, b::BoundaryProfile{1, "bad"}).code == b::Code::schema);
        check(measure(next_request, live, "").code == b::Code::schema);
        check(
            profiles.remember_usage({receipt.usage, b::BoundaryProfile{1, "bad"}, encode(reply), 1})
                .code == b::Code::invalid);
        auto fresh = input(source);
        fresh.boundary = old;
        check(bool(profiles.remember({std::move(fresh), encode(reply), 55})));
        check(measure(next_request, old).baseline == 55 &&
              measure(next_request, live).baseline == 142);
    }
    {
        b::Book lookup;
        auto source = batch({user, reply});
        auto identity = source.identity();
        check(bool(lookup.measure(input(first, {source}))));
        auto active = input(first, {source});
        active.right_batch = source;
        check(bool(lookup.measure(std::move(active))));
        source = {};
        check(identity.expired());
        check(lookup.measure(input(first, {batch({user, reply})})).prepared_stable == 2);
    }
    auto full = first;
    full.messages = batch({system, expired, user});
    auto a = book.measure(input(first));
    check(a && a.estimate == expected(full) && a.prepared_stable == 2 && !a.matched);
    a = book.measure(input(first));
    check(a && a.prepared_stable == 0 && a.estimate == expected(full));
    auto saved = book.remember({input(first), encode(reply), 12345});
    check(saved && saved.prepared_stable == 0);
    auto promoted = batch({user, reply});
    auto second = request({next}, {ir::ToolDefinition{"read", "工具", {{"y", 1}, {"x", 1.0}}}});
    second.request_instructions = "once";
    auto measured = book.measure(input(second, {stable, promoted}));
    check(measured && measured.matched && measured.baseline == 12345 &&
          measured.growth == expected(request({next})) && measured.prepared_stable == 2);
    measured = book.measure(input(second, {stable, promoted}));
    check(measured && measured.matched && measured.prepared_stable == 0);
    auto changed = system;
    changed.parts = {ir::Text{"changed same length"}};
    auto different = batch({changed, expired});
    auto cold = book.measure(input(second, {different, promoted}));
    check(cold && !cold.matched && cold.prepared_stable == 2 && cold.baseline == 0);
    {
        // Native series aggregates retain per-batch facts, not duplicated
        // fingerprints. Every possible tail agrees with the old segment view.
        auto image = text(ir::Role::user, "image", "image");
        image.parts.emplace_back(ir::Image{"https://example.invalid/image", {}});
        auto once = text(ir::Role::developer, "once", "new once", ir::Scope::next_user_message);
        std::vector<ir::MessageBatch> batches{stable, batch({}), promoted, batch({once, image}),
                                              batch({reply})};
        std::vector<b::Segment> parts;
        b::Sequence plain;
        for (auto const& piece : batches) {
            auto facts = ir_test::take(b::segment_facts(ir::MessageRange(piece)));
            check(!plain.append(facts));
            parts.push_back(std::move(facts));
        }
        auto aggregate = ir_test::take(b::aggregate_stable(parts));
        check(aggregate->facts.empty() && aggregate->count() == plain.count);
        b::Sequence combined;
        check(!combined.append(aggregate));
        check(b::prefix_matches(&plain, &combined) && b::prefix_matches(&combined, &plain));
        for (std::size_t offset = 0; offset <= plain.count; ++offset) {
            auto a = ir_test::take(b::measure_tail(&plain, offset));
            auto c = ir_test::take(b::measure_tail(&combined, offset));
            check(a.chars == c.chars && a.native_tokens == c.native_tokens && a.image == c.image &&
                  a.native_window == c.native_window);
        }
        b::Book compact, old;
        auto series = ir::BatchSeries::seal(batches);
        check(bool(series));
        auto packed = [&](ir::Request const& r) {
            auto value = input(r, batches);
            value.stable = ir::StableBatchList(std::vector<ir::MessageBatch>{}, *series);
            return value;
        };
        auto base = compact.measure(packed(first)), oracle = old.measure(input(first, batches));
        check(base && oracle && base.estimate == oracle.estimate &&
              base.prepared_stable == oracle.prepared_stable);
        auto warm = compact.measure(packed(first));
        check(warm && warm.prepared_stable == 0 && warm.estimate == base.estimate);
        check(bool(compact.remember({packed(first), encode(reply), 4567})));
        check(bool(old.remember({input(first, batches), encode(reply), 4567})));
        auto extended = request({user, reply, next}, {tool});
        auto one = compact.measure(packed(extended)), two = old.measure(input(extended, batches));
        check(one && two && one.matched && two.matched && one.baseline == two.baseline &&
              one.growth == two.growth);
        auto fresh = ir::BatchSeries::seal(batches);
        check(fresh && *fresh != *series);
        auto independent = packed(first);
        independent.stable = ir::StableBatchList(std::vector<ir::MessageBatch>{}, *fresh);
        check(compact.measure(std::move(independent)).prepared_stable == 0);
        // Budget facts retain no original payload ownership after the series dies.
        auto ephemeral = batch({user});
        auto identity = ephemeral.identity();
        auto held = ir::BatchSeries::seal({ephemeral});
        auto claim = input(first);
        claim.stable = ir::StableBatchList(std::vector<ir::MessageBatch>{}, *held);
        check(bool(compact.measure(std::move(claim))));
        ephemeral = {};
        held.reset();
        check(identity.expired());
    }
    // IDs and irrelevant metadata are not Python boundary identity.
    auto equivalent = system;
    equivalent.message_id = "newid";
    equivalent.metadata["ignored"] = true;
    auto same = batch({equivalent, expired});
    measured = book.measure(input(second, {same, promoted}));
    check(measured && measured.matched && measured.prepared_stable == 2);
    second.request_instructions = "different";
    measured = book.measure(input(second, {same, promoted}));
    auto delta = request({next});
    delta.request_instructions = "different";
    check(measured && measured.matched && measured.growth == expected(delta));
    second.policy.reasoning_context = ir::ReasoningContext::current_turn;
    measured = book.measure(input(second, {same, promoted}));
    check(measured && !measured.matched);
    second.policy.reasoning_context.reset();
    book.erase_endpoint("endpoint");
    measured = book.measure(input(second, {stable, promoted}));
    check(measured && !measured.matched && measured.prepared_stable == 4);
    // Empty delta stays zero rather than the estimator's minimum of one.
    check(bool(book.remember({input(first), encode(reply), 123})));
    auto empty = request({});
    empty.tools = first.tools;
    empty.request_instructions = first.request_instructions;
    measured = book.measure(input(empty, {stable, promoted}));
    check(measured && measured.matched && measured.growth == 0 && measured.estimate == 123);
    // Failure never mutates the last valid recipe or boundary.
    auto invalid = input(empty, {stable, promoted});
    invalid.right = "{";
    check(!book.measure(std::move(invalid)));
    measured = book.measure(input(empty, {stable, promoted}));
    check(measured && measured.matched && measured.prepared_stable == 0);
    // The budget consumes an independent native active segment, not the
    // JSON suffix. Exact repeated pins and replacement use the same facts
    // and prefix/usage semantics as the portable contiguous request.
    b::Book active_book;
    auto pinned_input = [&](ir::MessageBatch pin, ir::Request const& suffix) {
        auto value = input(suffix);
        value.right_batch = std::move(pin);
        return value;
    };
    auto active_pin = batch({user});
    auto header = request({});
    header.tools = first.tools;
    header.request_instructions = first.request_instructions;
    auto active_measure = active_book.measure(pinned_input(active_pin, header));
    check(active_measure && active_measure.estimate == expected(full));
    auto active_warm = active_book.measure(pinned_input(active_pin, header));
    check(active_warm && active_warm.estimate == active_measure.estimate);
    check(bool(active_book.remember({pinned_input(active_pin, header), encode(reply), 12345})));
    auto extended_pin = batch({user, reply});
    auto suffix = second;
    suffix.request_instructions = header.request_instructions;
    auto extended = active_book.measure(pinned_input(extended_pin, suffix));
    check(extended && extended.matched && extended.baseline == 12345 &&
          extended.growth == expected(request({next})));
    auto changed_user = user;
    changed_user.parts = {ir::Text{"different native value with same identity"}};
    auto replacement = active_book.measure(pinned_input(batch({changed_user, reply}), suffix));
    check(replacement && !replacement.matched && replacement.baseline == 0);
    check(active_book.measure(pinned_input(extended_pin, suffix)).matched);
    auto artifact = user;
    artifact.parts = {ir::ArtifactRef{"artifact", "", "", "", "", {}}};
    check(active_book.measure(pinned_input(batch({artifact}), header)).code == b::Code::schema);
    check(active_book.measure(pinned_input(extended_pin, suffix)).matched);
    // Replay facts are sealed with the exact budget batch pin, including
    // both route and accepted semantic call authority.
    ir::Message reason = text(ir::Role::assistant, "opaque", "answer");
    reason.parts.push_back(ir::Reasoning{"thinking"});
    reason.parts.push_back(ir::ToolCall{"call", "read", {{"x", true}, {"n", 1.0}}});
    reason.replay = ir::Replay{
        {"openai_response"},
        "old",
        "model",
        {{"output", ir::Json::array({{{"type", "reasoning"}, {"encrypted_content", "opaque"}},
                                     {{"type", "function_call"},
                                      {"call_id", "call"},
                                      {"name", "read"},
                                      {"arguments", "{\"n\":1,\"x\":1}"}}})}}};
    auto mark = user;
    mark.metadata["pal_effort_update"] = {{"endpoint_id", "old"},
                                          {"model_id", "model"},
                                          {"wire_shape", "openai_response"},
                                          {"route_origin", "origin"},
                                          {"effort", "high"}};
    auto window = text(ir::Role::assistant, "window", "continuity");
    window.replay = ir::Replay{
        {"openai_response"},
        "old",
        "model",
        {{"_pal_compaction", {{"version", 1}, {"origin", "origin"}}},
         {"output", ir::Json::array({{{"type", "compaction"}, {"encrypted_content", "opaque"}}})}}};
    auto guarded = batch({reason, mark, window});
    ir::Json policy = {
        {"wire_shape", "openai_response"},
        {"endpoint_id", "endpoint"},
        {"model_id", "model"},
        {"route_origin", "origin"},
        {"bindings", ir::Json::array({ir::Json::array({"openai_response", "old", "model"})})},
        {"aliases", ir::Json::array({"old"})},
        {"thinking_levels", ir::Json::array({"high"})},
        {"effort_updates", true},
        {"check_route", true},
        {"check_payload", true}};
    namespace replay = pal::native_v1::model::replay;
    auto guard = [&](ir::Json const& p, ir::MessageBatch pin) {
        auto value = input(request({next}), {std::move(pin)});
        value.replay_policy = p.dump();
        auto typed = value;
        auto decoded = ir_test::take(replay::decode_policy(p.dump()));
        typed.replay_policy = replay::GuardUse{replay::PolicyPin(std::move(decoded.policy)),
                                               decoded.check_route, decoded.check_payload};
        auto raw = book.measure(std::move(value));
        auto retained = book.measure(std::move(typed));
        check(raw.code == retained.code && raw.estimate == retained.estimate &&
              raw.growth == retained.growth && raw.baseline == retained.baseline &&
              raw.matched == retained.matched && raw.native_window == retained.native_window);
        return raw;
    };
    auto pinned = replay::PolicyPin(ir_test::take(replay::decode_policy(policy.dump())).policy);
    auto pinned_guard = [&](ir::MessageBatch batch, bool route, bool payload,
                            std::string endpoint = "endpoint") {
        auto value = input(request({next}), {std::move(batch)});
        value.key.endpoint = std::move(endpoint);
        value.replay_policy = replay::GuardUse{pinned, route, payload};
        return book.measure(std::move(value));
    };
    check(pinned_guard(guarded, true, true, "foreign").code == b::Code::invalid);
    {
        auto value = input(request({next}), {});
        value.replay_policy = "{}";
        check(book.measure(std::move(value)).code == b::Code::schema);
        value = input(request({next}), {});
        value.replay_policy = replay::GuardUse{replay::PolicyPin(replay::Policy{}), true, true};
        check(book.measure(std::move(value)).code == b::Code::invalid);
    }
    auto valid = guard(policy, guarded);
    check(valid && valid.prepared_stable == 3);
    valid = guard(policy, guarded);
    check(valid && valid.prepared_stable == 0);
    auto wrong = policy;
    wrong["effort_updates"] = false;
    check(guard(wrong, guarded).code == b::Code::effort_binding);
    wrong = policy;
    wrong["bindings"] = ir::Json::array();
    check(guard(wrong, guarded).code == b::Code::effort_binding);
    auto no_effort = batch({reason, window});
    check(guard(wrong, no_effort).code == b::Code::opaque_binding);
    wrong = policy;
    wrong["route_origin"] = "other";
    check(guard(wrong, no_effort).code == b::Code::window_origin);
    auto malformed = reason;
    malformed.replay->payload.at("output")[0].erase("encrypted_content");
    auto invalid_payload = batch({malformed, mark, window});
    check(guard(policy, invalid_payload).code == b::Code::replay_payload);
    check(pinned_guard(invalid_payload, true, true).code == b::Code::replay_payload);
    check(bool(pinned_guard(invalid_payload, true, false)));
    check(pinned_guard(invalid_payload, false, true).code == b::Code::replay_payload);
    check(bool(pinned_guard(invalid_payload, false, false)));
    // A hook may erase replay from its output, but original route checking
    // cannot be skipped. Payload validation is intentionally prepared-only.
    wrong = policy;
    wrong["check_payload"] = false;
    check(bool(guard(wrong, invalid_payload)));
    check(guard(policy, invalid_payload).code == b::Code::replay_payload);
    wrong = policy;
    wrong["check_route"] = false;
    check(guard(wrong, invalid_payload).code == b::Code::replay_payload);
    auto malformed_window = window;
    malformed_window.replay->payload.at("_pal_compaction").erase("version");
    check(guard(policy, batch({malformed_window})).code == b::Code::window_schema);
    check(guard(wrong, batch({malformed_window})).code == b::Code::window_schema);
    // The first payload error in segment order must not change when
    // aggregating (window errors only precede payload errors within a batch).
    for (auto pair :
         {std::vector<ir::MessageBatch>{batch({malformed}), batch({malformed_window})},
          std::vector<ir::MessageBatch>{batch({malformed_window}), batch({malformed})}}) {
        auto raw = input(request({next}), pair);
        raw.replay_policy = wrong.dump();
        auto packed = raw;
        auto series = ir::BatchSeries::seal(pair);
        check(bool(series));
        packed.stable = ir::StableBatchList(std::vector<ir::MessageBatch>{}, *series);
        check(book.measure(std::move(raw)).code == book.measure(std::move(packed)).code);
    }
    auto call_window = window;
    call_window.parts.push_back(ir::ToolCall{"historical", "read", ir::Json::object()});
    check(guard(policy, batch({call_window})).code == b::Code::replay_payload);
    check(bool(guard(policy, guarded)));
}
