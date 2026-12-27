#include <thread>
#include "frozen_compact_input.hpp"
#include "warm_suffix.hpp"
#include "../../../src/channel/tool_echo.hpp"
#include "../../../src/model/replay_guard.hpp"
#include "compact_checkpoint.hpp"
#include "checkpoint_recovery.hpp"
#ifdef PAL_NATIVE_CHECKPOINT_GRAPH_TEST
#include "../../../src/bootstrap/cold_restore.hpp"
#include "../../../src/persistence/journal.hpp"
#include "pal_native/resident_manifest.hpp"
#include "pal_native/memory_checkpoint_metadata.hpp"
#include <filesystem>
#endif
#include "../../../src/execution/owner_cell.hpp"
#include <cstdlib>
#include <chrono>
#include <iostream>
#include <source_location>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) &&                                                   \
    (defined(__cpp_exceptions) || defined(__EXCEPTIONS))
#error "Turn table driver must compile with exceptions disabled"
#endif
using namespace pal::native_v1::history;
namespace ir = pal::native_v1::ir;
void check(bool value, std::source_location where = std::source_location::current()) {
    if (!value) {
        std::cerr << "turn table contract failed at line " << where.line() << "\n";
        std::abort();
    }
}
std::string turn(std::string id, std::string state = "active", std::uint64_t revision = 0,
                 std::string text = {}) {
    auto messages = ir::Json::array();
    if (!text.empty()) {
        ir::Message message;
        message.message_id = "m";
        message.parts.emplace_back(ir::Text{std::move(text)});
        messages.push_back(std::get<ir::Json>(ir::encode_message(&message)));
    }
    return ir::Json{{"turn_id", std::move(id)},
                    {"state", std::move(state)},
                    {"revision", revision},
                    {"metadata", ir::Json::object()},
                    {"messages", std::move(messages)}}
        .dump();
}
std::string fragment(std::string id, std::string text, ir::Role role = ir::Role::assistant) {
    ir::Message message;
    message.role = role;
    message.message_id = std::move(id);
    message.parts.emplace_back(ir::Text{std::move(text)});
    return std::get<ir::Json>(ir::encode_message(&message)).dump();
}
ir::AssistantDeltaRef delta_pin(ir::AssistantDelta value) {
    auto result = ir::NativeValues::seal_assistant_delta(std::move(value));
    check(std::holds_alternative<ir::AssistantDeltaRef>(result));
    return std::get<ir::AssistantDeltaRef>(std::move(result));
}
void delta_round_parity() {
    TurnTable direct, legacy;
    for (auto* table : {&direct, &legacy}) {
        auto prepared = table->prepare(TableChange::append, {{turn("t", "active", 0, "prefix")}});
        check(bool(prepared.outcome) && bool(table->publish(prepared.ticket)));
    }
    ir::Message expected;
    expected.role = ir::Role::assistant;
    expected.message_id = "preview-id";
    expected.state = ir::State::in_progress;
    expected.semantic_kind = "assistant_reply";
    expected.metadata["committed_items"] = ir::Json::array();
    expected.metadata["conversation_timestamp"] = "stamp";
    check(std::holds_alternative<ir::Error>(
        ir::NativeValues::seal_assistant_delta(ir::Text{std::string(1, char(0xff))})));
    check(std::holds_alternative<ir::Error>(ir::NativeValues::seal_assistant_delta(
        ir::ToolCall{"call", "read", {{"number", std::numeric_limits<double>::infinity()}}})));
    auto text = delta_pin(ir::Text{"hello"});
    auto reasoning = delta_pin(ir::Reasoning{"think", false});
    auto redacted = delta_pin(ir::Reasoning{"redacted", true});
    auto call = delta_pin(ir::ToolCall{"call", "read", {{"name", "v"}}});
    auto committed =
        delta_pin(ir::AssistantItemCommit{"item", ir::AssistantItemKind::tool_call, "call"});
    auto step = [&](std::uint64_t seq, ir::AssistantDeltaRef delta) {
        auto one = direct.stream_delta("t", "preview-id", {seq}, delta, "stamp");
        check(bool(one.outcome));
        auto two =
            legacy.stream_assistant("t", std::get<ir::Json>(ir::encode_message(&expected)).dump());
        check(bool(two.outcome));
        check(direct.read("t", one.token).payload == legacy.read("t", two.token).payload);
        return one.token;
    };
    check(direct.stream_delta("t", "preview-id", {2}, text, "stamp").outcome.code ==
          TableCode::stale);
    check(direct.stream_delta("t", "preview-id", {1}, committed, "stamp").outcome.code ==
          TableCode::schema);
    expected.parts.emplace_back(ir::Text{"hello"});
    auto first = step(1, text);
    auto old = std::get<MessageSeries>(direct.read_messages("t", first));
    check(direct.stream_delta("t", "preview-id", {1}, text, "stamp").outcome.code ==
          TableCode::stale);
    check(direct.stream_delta("t", "preview-id", {2}, text, "wrong").outcome.code ==
          TableCode::stale);
    check(direct.lookup("t").token.value == first.value);
    std::get<ir::Text>(expected.parts.back()).text += "hello";
    step(2, text);
    expected.parts.emplace_back(ir::Reasoning{"think", false});
    step(3, reasoning);
    std::get<ir::Reasoning>(expected.parts.back()).text += "think";
    step(4, reasoning);
    expected.parts.emplace_back(ir::Reasoning{"redacted", true});
    step(5, redacted);
    expected.parts.emplace_back(std::get<ir::ToolCall>(*call.get()));
    expected.semantic_kind = "assistant_tool_call";
    step(6, call);
    check(direct.stream_delta("t", "preview-id", {7}, call, "stamp").outcome.code ==
          TableCode::schema);
    expected.metadata["committed_items"].push_back(
        {{"item_id", "item"}, {"item_kind", "tool_call"}});
    auto last = step(7, committed);
    check(direct.stream_delta("t", "preview-id", {8}, committed, "stamp").outcome.code ==
          TableCode::schema);
    check(direct.lookup("t").token.value == last.value);
    std::thread foreign([&] {
        check(direct.stream_delta("t", "preview-id", {8}, text, "stamp").outcome.code ==
              TableCode::wrong_owner);
    });
    foreign.join();
    ir::AssistantPreviewRef preview, first_preview;
    for (auto const& delta : {text, text, reasoning, reasoning, redacted, call, committed}) {
        preview = std::get<ir::AssistantPreviewRef>(
            ir::NativeValues::append_assistant_preview(preview, delta));
        if (!first_preview)
            first_preview = preview;
    }
    check(preview->sequence == 7 && preview->part_count == 4 && preview->has_tool_calls);
    check(std::get<ir::Json>(ir::encode_assistant_preview_parts(preview)) ==
          std::get<ir::Json>(ir::encode_message(&expected))["parts"]);
    check(std::get<ir::Json>(ir::encode_assistant_preview_parts(first_preview))[0]["text"] ==
          "hello");
    check(std::get<ir::Json>(ir::encode_assistant_preview_commits(preview)) ==
          expected.metadata["committed_items"]);
    check(std::get<ir::Json>(ir::encode_assistant_preview_commits(first_preview)).empty());
    check(first_preview->sequence == 1 &&
          std::get<ir::Text>(old->back()->parts[0]).text == "hello");
    ir::Response response;
    response.message = expected;
    response.message.state = ir::State::complete;
    response.finish_reason = ir::Finish::tool_calls;
    auto pinned = std::get<ir::ResponseRef>(ir::NativeValues::seal_response(std::move(response)));
    auto final = direct.stream_response("t", pinned, true, "stamp");
    auto old_final =
        legacy.stream_assistant("t", std::get<ir::Json>(ir::encode_message(&expected)).dump());
    check(bool(final.outcome) && bool(old_final.outcome));
    check(direct.read("t", final.token).payload == legacy.read("t", old_final.token).payload);
    check(pinned->message.state == ir::State::complete);
    check(direct.stream_delta("t", "preview-id", {8}, text, "stamp").outcome.code ==
          TableCode::stale);
    auto long_delta = delta_pin(ir::Text{"x"});
    ir::AssistantPreviewRef long_preview;
    for (std::uint64_t i = 1; i <= 65536; ++i)
        long_preview = std::get<ir::AssistantPreviewRef>(
            ir::NativeValues::append_assistant_preview(long_preview, long_delta));
    check(long_preview->roots.size() == 1 && long_preview->part_count == 1);
    check(std::get<ir::Json>(ir::encode_assistant_preview_parts(long_preview))[0]["text"] ==
          std::string(65536, 'x'));
}
void delta_benchmark() {
    using Clock = std::chrono::steady_clock;
    for (unsigned count : {256, 1024}) {
        auto pin = delta_pin(ir::Text{std::string(64, 'x')});
        std::vector<std::string> cumulative;
        cumulative.reserve(count);
        ir::Message message;
        message.role = ir::Role::assistant;
        message.state = ir::State::in_progress;
        message.message_id = "stream";
        message.semantic_kind = "assistant_reply";
        message.metadata["committed_items"] = ir::Json::array();
        message.parts.emplace_back(ir::Text{""});
        for (unsigned i = 0; i < count; ++i) {
            std::get<ir::Text>(message.parts.front()).text += std::get<ir::Text>(*pin.get()).text;
            cumulative.push_back(std::get<ir::Json>(ir::encode_message(&message)).dump());
        }
        TurnTable direct, legacy;
        for (auto* table : {&direct, &legacy}) {
            auto prepared = table->prepare(TableChange::append, {{turn("t")}});
            check(bool(prepared.outcome) && bool(table->publish(prepared.ticket)));
        }
        auto start = Clock::now();
        for (unsigned i = 0; i < count; ++i)
            check(bool(direct.stream_delta("t", "stream", {i + 1}, pin, "").outcome));
        auto middle = Clock::now();
        for (auto const& payload : cumulative)
            check(bool(legacy.stream_assistant("t", payload).outcome));
        auto end = Clock::now();
        check(direct.read("t", direct.lookup("t").token).payload ==
              legacy.read("t", legacy.lookup("t").token).payload);
        std::cout << count << " x 64 bytes: typed append "
                  << std::chrono::duration<double, std::milli>(middle - start).count()
                  << " ms; cumulative JSON "
                  << std::chrono::duration<double, std::milli>(end - middle).count() << " ms\n";
    }
}
void typed_tool_result_fields() {
    ir::ToolResult value;
    value.call_id = "c";
    value.name = "n";
    value.content = std::string("报价\n\0", sizeof("报价\n\0") - 1);
    value.content.append("\\\"\x7f\xf0\x9f\x98\x80");
    value.ok = false;
    value.status = "failed";
    value.replay_result_ref = "opaque";
    value.snapshot_refs = {{"one", "路径", "hash", 0, "c", "all"},
                           {"two", "path", "digest", UINT64_MAX, "c", "partial"}};
    value.effect = ir::Effect::unknown;
    const std::string structured =
        R"json({"z":[],"a":{"num":18446744073709551615,"unicode":"\u4f60\u597d"},"f":0.25})json";
    const std::string context = R"json({"event":true,"list":[null,-1,1.125]})json";
    auto typed = ir::decode_authored_tool_result({value, structured, context});
    check(std::holds_alternative<ir::ToolResult>(typed));
    auto encode = [](ir::ToolResult result) {
        ir::Message message;
        message.role = ir::Role::tool;
        message.message_id = "r";
        message.parts.emplace_back(std::move(result));
        return std::get<ir::Json>(ir::encode_message(&message))["parts"][0];
    };
    auto expected = value;
    expected.structured = std::get<ir::Json>(ir::parse_json(structured));
    expected.context_delivery = std::get<ir::Json>(ir::parse_json(context));
    auto serialized = encode(expected).dump(-1, ' ', true);
    auto legacy = ir::decode_tool_result(std::get<ir::Json>(ir::parse_json(serialized)));
    check(encode(std::get<ir::ToolResult>(std::move(typed))) ==
          encode(std::get<ir::ToolResult>(std::move(legacy))));
    auto error = [](ir::AuthoredToolResult input, ir::ErrorKind kind) {
        auto decoded = ir::decode_authored_tool_result(std::move(input));
        auto* refusal = std::get_if<ir::Error>(&decoded);
        check(refusal && refusal->kind == kind);
    };
    error({value, "[]", {}}, ir::ErrorKind::schema);
    error({value, R"json({"x":1,"x":2})json", {}}, ir::ErrorKind::schema);
    error({value, R"json({"x":18446744073709551616})json", {}}, ir::ErrorKind::schema);
    error({value, "{", {}}, ir::ErrorKind::syntax);
    auto bad = value;
    bad.content = "\xc0\x80";
    error({bad, {}, {}}, ir::ErrorKind::schema);
    bad = value;
    bad.effect = static_cast<ir::Effect>(100);
    error({bad, {}, {}}, ir::ErrorKind::schema);
    bad = value;
    bad.snapshot_refs[0].snapshot_id = "  ";
    error({bad, {}, {}}, ir::ErrorKind::schema);
    // One outer envelope level is still charged for either open value.
    std::string nested = "{}";
    for (unsigned i = 0; i < 126; ++i)
        nested = "{\"n\":" + nested + "}";
    check(std::holds_alternative<ir::ToolResult>(
        ir::decode_authored_tool_result({value, nested, {}})));
    nested = "{\"n\":" + nested + "}";
    error({value, {}, nested}, ir::ErrorKind::limit);
    // Both object payloads share the original 2M-node limit. Each is legal
    // separately; their combination crosses the bound.
    std::string wide = "{\"x\":[";
    wide.reserve(2'000'016);
    for (unsigned i = 0; i < 999'995; ++i)
        wide += "0,";
    wide += "0]}";
    error({value, wide, wide}, ir::ErrorKind::limit);
    // Exact bytes include ASCII escaping and both open-object placeholders.
    auto limit_value = value;
    limit_value.content.clear();
    auto baseline = encode(limit_value);
    baseline["structured"] = ir::Json::object();
    baseline["context_delivery"] = ir::Json::object();
    constexpr std::size_t cap = 128 * 1024 * 1024;
    const auto room = cap - baseline.dump(-1, ' ', true).size();
    limit_value.content.assign(room / 6, '\x01');
    limit_value.content.append(room % 6, 'x');
    check(std::holds_alternative<ir::ToolResult>(
        ir::decode_authored_tool_result({limit_value, "{}", "{}"})));
    limit_value.content += 'x';
    error({std::move(limit_value), "{}", "{}"}, ir::ErrorKind::limit);
}
void warm_coverage_contract() {
    namespace w = warm_suffix;
    auto batch = [](std::string ids) {
        std::vector<ir::Message> messages;
        for (auto id : ids) {
            ir::Message message;
            message.role = ir::Role::user;
            message.message_id.assign(1, id);
            message.parts.emplace_back(ir::Text{std::string(128, id)});
            messages.push_back(std::move(message));
        }
        auto sealed = ir::NativeValues::seal_messages(std::move(messages));
        check(std::holds_alternative<ir::MessageBatch>(sealed));
        return std::get<ir::MessageBatch>(std::move(sealed));
    };
    auto left = batch("ab"), first = batch("xcd"), last = batch("efy");
    auto one = ir::MessageSlice::select(first, 1, 2), two = ir::MessageSlice::select(last, 0, 2);
    check(std::holds_alternative<ir::MessageSlice>(one) &&
          std::holds_alternative<ir::MessageSlice>(two));
    auto frozen = ir::NativeValues::seal_input(
        {std::get<ir::MessageSlice>(std::move(one)), std::get<ir::MessageSlice>(std::move(two))});
    check(std::holds_alternative<ir::FrozenInput>(frozen));
    auto right = std::get<ir::FrozenInput>(std::move(frozen));
    auto ids = [](std::string chars) {
        std::vector<std::string> values;
        for (auto c : chars)
            values.emplace_back(1, c);
        return values;
    };
    auto receipt = [&](std::string cut, std::vector<std::string> prefix, std::string anchor,
                       std::string seed = {}) {
        return w::plan({true,
                        {left, right},
                        ids(std::move(cut)),
                        std::move(prefix),
                        std::move(anchor),
                        std::move(seed)});
    };
    auto contiguous = receipt("abcdef", {"continuity:a", "b"}, "b", "a");
    check(contiguous.code == w::Code::ok && contiguous.ranges.size() == 1);
    auto row = contiguous.ranges.front();
    check(row.batch == 1 && row.first == 0 && row.count == 4);
    auto sparse = receipt("abdf", {"a", "b"}, "b");
    check(sparse.code == w::Code::ok && sparse.ranges.size() == 2);
    check(sparse.ranges[0].batch == 1 && sparse.ranges[0].first == 1 &&
          sparse.ranges[0].count == 1);
    check(sparse.ranges[1].batch == 1 && sparse.ranges[1].first == 3 &&
          sparse.ranges[1].count == 1);
    for (auto refused :
         {receipt("abcdef", {"a", "b"}, "b", "a"), receipt("abcdef", {"a"}, "b"),
          receipt("abcdef", {"a", "b", "c"}, "b"), receipt("abfedc", {"a", "b"}, "b"),
          receipt("abcdefg", {"a", "b"}, "b"), receipt("ab", {"a", "b"}, "c")}) {
        check(refused.code == w::Code::coverage && refused.ranges.empty());
    }
    auto empty = receipt("ab", {"a", "b"}, "b");
    check(empty.code == w::Code::ok && empty.ranges.empty());
    auto repeated = w::plan({true, {left, right, right}, {}, {}, "b", {}});
    check(repeated.code == w::Code::coverage && repeated.ranges.empty());
    auto invalid = w::plan({true, {left, ir::FrozenInput{}}, {}, {}, "b", {}});
    check(invalid.code == w::Code::invalid && invalid.ranges.empty());
    auto no_cut = w::plan({true, {left, right}, {}, {}, "d", {}});
    check(no_cut.code == w::Code::ok && no_cut.ranges.size() == 1 &&
          no_cut.ranges.front().first == 2 && no_cut.ranges.front().count == 2);
    // The returned ranges are detached values. The source leases retain their
    // exact slice identities and can be safely reused after any refusal.
    check(right->slices().size() == 2 && right->count == 4);
    check(receipt("abcdef", {"a", "b"}, "b").ranges.front().count == 4);
}
void message_series_contract() {
    auto text = [](std::string id, std::string body) {
        ir::Message message;
        message.role = ir::Role::user;
        message.message_id = std::move(id);
        message.parts.emplace_back(ir::Text{std::move(body)});
        return message;
    };
    auto leaf = std::get<ir::MessageBatch>(
        ir::NativeValues::seal_messages({text("one", std::string(65536, 'a')), text("two", "b")}));
    auto identity = leaf.identity();
    MessageSeries base(leaf);
    auto next =
        std::get<MessageSeries>(base.append_to_prefix(2, {text("three", "c"), text("four", "d")}));
    check(next->size() == 4 && next->leaf_count() == 2 && next.shared_prefix(base, 4) == 2);
    check(next->front() == base->front());
    check((*next)[1] == (*base)[1]);
    check(next->end() - next->begin() == 4 && (*(next->begin() + 2))->message_id == "three");
    check((*(next->end() - 1))->message_id == "four");
    auto it = next->begin() + 2;
    check((*(--it))->message_id == "two" && (*(++it))->message_id == "three");
    std::vector<std::string> reverse;
    for (auto i = next->rbegin(); i != next->rend(); ++i)
        reverse.push_back((*i)->message_id);
    check(reverse == std::vector<std::string>{"four", "three", "two", "one"});
    check(std::get<MessageSeries>(next.append_to_prefix(4, {})) == next);
    check(std::get<MessageSeries>(next.slice(0, 4)) == next);
    check(std::holds_alternative<ir::Error>(next.slice(3, 5)));
    check(std::holds_alternative<ir::Error>(next.append_to_prefix(5, {})));
    check(std::holds_alternative<ir::Error>(next.append_to_prefix(4, {ir::Message{}})));
    auto suffix = std::get<MessageSeries>(next.slice(1, 4));
    check(suffix->size() == 3 && suffix->leaf_count() == 2 && suffix.shared_prefix(next, 3) == 0);
    // The surviving partial boundary has its own seal, so dropping the
    // retired prefix cannot pin the large deleted message indefinitely.
    check(suffix->front() != (*next)[1]);
    check((*suffix)[1] == (*next)[2]);
    check(suffix->back() == next->back());
    check(suffix->front()->message_id == "two" && suffix->back()->message_id == "four");
    leaf = {};
    base = {};
    next = {};
    check(identity.expired());
    check(std::get<ir::Text>(suffix->front()->parts.front()).text == "b");
}
void tool_result_publication() {
    TurnTable table, other;
    auto payload = ir::Json::parse(turn("t", "active", 0, "prefix"), nullptr, false);
    payload["metadata"]["conversation_tracking"] = true;
    for (auto* owner : {&table, &other}) {
        auto begin = owner->prepare(TableChange::append, {{payload.dump()}});
        check(bool(begin.outcome) && bool(owner->publish(begin.ticket)));
    }
    ir::Message assistant;
    assistant.role = ir::Role::assistant;
    assistant.message_id = "accepted";
    assistant.parts.emplace_back(ir::ToolCall{"c", "call_tool", {{"name", "inspect"}}});
    assistant.parts.emplace_back(ir::ToolCall{"d", "other", ir::Json::object()});
    auto accepted = std::get<ir::Json>(ir::encode_message(&assistant)).dump();
    auto draft = table.stream_assistant("t", accepted);
    check(bool(draft.outcome) && table.open_round("t").token.value != 0);
    auto original = table.read("t", draft.token).payload;
    auto original_pin = std::get<MessageSeries>(table.read_messages("t", draft.token));
    ir::Message tool;
    tool.role = ir::Role::tool;
    tool.message_id = "result";
    tool.semantic_kind = "tool_result";
    tool.metadata["conversation_timestamp"] = "time";
    ir::ToolResult result;
    result.call_id = "c";
    result.name = "call_tool";
    result.content = "result";
    result.snapshot_refs.push_back({"ref", "path", "digest", 3, "c", "all"});
    tool.parts.emplace_back(result);
    auto tool_json = std::get<ir::Json>(ir::encode_message(&tool));
    auto part = tool_json["parts"][0];
    auto unknown = part;
    unknown["call_id"] = "unknown";
    check(table.prepare_tool_result("t", "unknown", unknown.dump(), "time", true, true)
              .outcome.code == TableCode::schema);
    check(table.prepare_tool_result("t", "accepted", part.dump(), "time", false, false)
              .outcome.code == TableCode::schema);
    ToolSuccessHint hint{"inspect",
                         R"json([{"name":"next","signature":"next()","use_when":"继续"}])json"};
    auto separator = std::string("\n\nTool result metadata: {\"next_tool_hints\":");
    check(table
              .prepare_tool_result("t", "result", part.dump(), "time", true, true,
                                   ToolSuccessHint{"other", hint.body})
              .outcome.code == TableCode::schema);
    check(table
              .prepare_tool_result("t", "result", part.dump(), "time", true, true,
                                   ToolSuccessHint{"inspect", ""})
              .outcome.code == TableCode::schema);
    auto prepared =
        table.prepare_typed_tool_result("t", "result", {result, {}, {}}, "time", true, true, hint);
    check(bool(prepared.outcome) && prepared.rollback.value &&
          !table.has_successful_tool("inspect").seen);
    int visits = 0;
    auto observe = [&](lease::access::shared_access<ir::ToolResult const> entry) {
        check(entry->name == result.name && entry->content.starts_with(result.content));
        ++visits;
    };
    check(!table.visit_tool_result("t", prepared.token, prepared.position, "c", observe));
    check(table.lookup("t").token.value == draft.token.value);
    check(ir::Json::parse(read_tool_reference_facts(prepared.references).payload, nullptr, false) ==
          part["snapshot_refs"]);
    check(bool(table.publish(prepared.ticket)));
    check(table.has_successful_tool("inspect").seen && !table.open_round("t").token.value);
    check(!table.visit_tool_result("t", draft.token, prepared.position, "c", observe));
    check(!table.visit_tool_result("t", prepared.token, prepared.position, "d", observe));
    check(!table.visit_tool_result("t", prepared.token, 0, "c", observe));
    check(!table.visit_tool_result("t", prepared.token, prepared.position + 1, "c", observe));
    check(table.visit_tool_result("t", prepared.token, prepared.position, "c", observe) &&
          visits == 1);
    {
        using namespace pal::native_v1::channel;
        auto entry = result;
        entry.ok = true;
        entry.structured = ir::Json{
            {"secret", "private"},
            {"echo",
             {{"tag", "note"}, {"dedupe_key", "once"}, {"payload", {{"value", "public"}}}}}};
        auto plain = capture_echo(lease::access::make_ro(std::as_const(entry)), "", 1);
        check(plain.code == EchoCode::ready && plain.ok && plain.tool_name == "call_tool" &&
              std::move(plain).frame()["payload"].empty());
        check(capture_echo(lease::access::make_ro(std::as_const(entry)), "other", 1).code ==
              EchoCode::malformed);
        auto copy = capture_echo(lease::access::make_ro(std::as_const(entry)), "note", 1);
        check(copy.code == EchoCode::ready && copy.dedupe == "once");
        (*entry.structured)["echo"]["payload"]["value"] = std::string(24576, 'x');
        check(capture_echo(lease::access::make_ro(std::as_const(entry)), "note", 1).code ==
              EchoCode::oversized);
        check(std::move(copy).frame() == ir::Json{{"type", "tool_echo"},
                                                  {"round", 1},
                                                  {"tool_name", "call_tool"},
                                                  {"ok", true},
                                                  {"elapsed_ms", 0},
                                                  {"tag", "note"},
                                                  {"payload", {{"value", "public"}}}});
        (*entry.structured)["channel_event"] =
            ir::Json{{"tag", "note"}, {"payload", {{"action", "clear"}}}};
        check(capture_echo(lease::access::make_ro(std::as_const(entry)), "note", 2)
                  .payload.at("action") == "clear");
        entry.ok = false;
        auto failed = capture_echo(lease::access::make_ro(std::as_const(entry)), "note", 2);
        check(failed.code == EchoCode::ready && !failed.ok &&
              std::move(failed).frame()["payload"].empty());
    }
    auto visible = ir::Json::parse(original, nullptr, false);
    visible["revision"] = 2;
    auto hinted_json = tool_json;
    hinted_json["parts"][0]["content"] = result.content + separator + hint.body + "}";
    visible["messages"].push_back(hinted_json);
    check(ir::Json::parse(table.read("t", prepared.token).payload, nullptr, false) == visible);
    check(original_pin->size() == 2);
    auto published_pin = std::get<MessageSeries>(table.read_messages("t", prepared.token));
    check(published_pin->size() == 3 &&
          published_pin->leaf_count() == original_pin->leaf_count() + 1);
    check(published_pin.shared_prefix(original_pin, 3) == 2);
    check(published_pin->front() == original_pin->front());
    check((*published_pin)[1] == original_pin->back());
    check(table.prepare_tool_result("t", "duplicate", part.dump(), "time", false, false)
              .outcome.code == TableCode::schema);
    check(other.prepare_tool_rollback("t", "c", prepared.rollback, true).outcome.code ==
          TableCode::stale);
    check(table.prepare_tool_rollback("t", "d", prepared.rollback, true).outcome.code ==
          TableCode::stale);
    auto undo = table.prepare_tool_rollback("t", "c", prepared.rollback, true);
    check(bool(undo.outcome) && read_tool_reference_facts(undo.references).payload == "[]" &&
          !undo.rollback.value);
    check(table.has_successful_tool("inspect").seen);
    check(bool(table.publish(undo.ticket)) && !table.has_successful_tool("inspect").seen);
    check(table.read("t", undo.token).payload == original && undo.token.value != draft.token.value);
    check(!table.visit_tool_result("t", prepared.token, prepared.position, "c", observe) &&
          visits == 1);
    check(std::get<MessageSeries>(table.read_messages("t", undo.token)) == original_pin);
    check(published_pin->size() == 3 && published_pin->back()->message_id == "result");
    check(table.prepare_tool_rollback("t", "c", prepared.rollback, false).outcome.code ==
          TableCode::stale);
    auto again = table.prepare_tool_result("t", "result", part.dump(), "time", true, false, hint);
    auto wait = table.prepare_typed_tool_result("t", "result", {result, {}, {}}, "time", false,
                                                false, hint);
    check(bool(again.outcome) && bool(wait.outcome) && !wait.rollback.value &&
          !wait.references.value);
    check(bool(table.publish(again.ticket)) && table.publish(wait.ticket).code == TableCode::stale);
    check(bool(table.abort(wait.ticket)));
    auto active = std::get<MessageSeries>(table.read_messages("t", again.token));
    check(std::get<ir::ToolResult>(active->back()->parts.front()).content ==
          result.content + separator + hint.body + "}");
    auto d = part;
    d["call_id"] = "d";
    d["name"] = "other";
    auto later = table.prepare_tool_result("t", "second", d.dump(), "later", false, false);
    check(bool(later.outcome) && bool(table.publish(later.ticket)));
    auto later_pin = std::get<MessageSeries>(table.read_messages("t", later.token));
    check(later_pin.shared_prefix(active, later_pin->size()) == active->size());
    check((*later_pin)[active->size() - 1] == active->back());
    check(table.prepare_tool_rollback("t", "c", again.rollback, false).outcome.code ==
          TableCode::stale);
    check(table.has_successful_tool("other").seen);
    ir::Message another;
    another.role = ir::Role::assistant;
    another.message_id = "new-call";
    another.parts.emplace_back(ir::ToolCall{"e",
                                            "\xc2\xa0"
                                            "call_tool"
                                            "\xc2\xa0",
                                            {{"alias", " inspect "}}});
    auto inserted =
        table.stream_assistant("t", std::get<ir::Json>(ir::encode_message(&another)).dump());
    check(bool(inserted.outcome));
    auto repeated_part = part;
    repeated_part["call_id"] = "e";
    repeated_part["name"] = "\xc2\xa0"
                            "call_tool"
                            "\xc2\xa0";
    repeated_part["snapshot_refs"] = ir::Json::array();
    auto repeated = table.prepare_tool_result("t", "repeated", repeated_part.dump(), "time", false,
                                              false, hint);
    check(bool(repeated.outcome) && bool(table.publish(repeated.ticket)));
    auto after = std::get<MessageSeries>(table.read_messages("t", repeated.token));
    check(std::get<ir::ToolResult>(after->back()->parts.front()).content == result.content);
    check(table.has_successful_tool("inspect").seen);
    std::thread foreign([&] {
        check(
            table.prepare_tool_result("t", "late", part.dump(), "now", false, false).outcome.code ==
            TableCode::wrong_owner);
    });
    foreign.join();
    auto before_close = std::get<MessageSeries>(table.read_messages("t", table.lookup("t").token));
    auto closed = table.prepare_record_action("t", CloseAction{CloseKind::settle}, false);
    check(closed.changed && bool(closed.outcome) && bool(table.publish(closed.ticket)));
    auto final = std::get<MessageSeries>(table.read_messages("t", closed.token));
    check(final.shared_prefix(before_close, final->size()) == before_close->size());
    check(final->size() == before_close->size() + 1 &&
          final->back()->semantic_kind == "runtime_generated_closure");
    check(table.has_successful_tool("inspect").seen);
    auto proof = table.capture_frozen_span({1, 0}, "stamp");
    check(bool(proof.outcome));
    auto compact = table.prepare_compact_install(proof.pin, {1, 0}, "stamp",
                                                 turn("summary", "settled", 0, "summary"), false);
    check(bool(compact.outcome) && table.has_successful_tool("inspect").seen);
    check(bool(table.publish(compact.ticket)) && !table.has_successful_tool("inspect").seen);
    auto fresh = table.prepare(TableChange::append, {{payload.dump()}});
    check(bool(fresh.outcome) && bool(table.publish(fresh.ticket)));
    check(bool(table.stream_assistant("t", accepted).outcome));
    auto renewed = table.prepare_tool_result("t", "result", part.dump(), "time", true, false, hint);
    check(bool(renewed.outcome) && bool(table.publish(renewed.ticket)));
    auto refreshed = std::get<MessageSeries>(table.read_messages("t", renewed.token));
    check(std::get<ir::ToolResult>(refreshed->back()->parts.front()).content ==
          result.content + separator + hint.body + "}");
}
void diagnostic_right_contract() {
    TurnTable table;
    auto left = ir::Json::parse(turn("L", "settled", 1, "excluded"), nullptr, false);
    left["messages"].push_back(
        ir::Json::parse(fragment("left-tail", "visible suffix"), nullptr, false));
    for (auto const& value : {left.dump(), turn("A", "active", 2, "active user")}) {
        auto opened = table.prepare(TableChange::append, {{value}});
        check(bool(opened.outcome) && bool(table.publish(opened.ticket)));
    }
    check(bool(table.stream_assistant("A", fragment("draft", "original draft")).outcome));
    auto captured = table.capture_diagnostic_right({0, 1});
    auto repeated = table.capture_diagnostic_right({0, 1});
    check(bool(captured.outcome) && bool(repeated.outcome) && captured.pin.value &&
          repeated.pin.value);
    auto const& snapshot = *captured.pin.value;
    check(snapshot.count == 3 && snapshot.spans.size() == 2);
    check(snapshot.spans[0].begin == 1 &&
          snapshot.spans[0].base == repeated.pin.value->spans[0].base);
    check(snapshot.spans[1].base == repeated.pin.value->spans[1].base &&
          snapshot.spans[1].draft.has_value());
    check(bool(table.stream_assistant("A", fragment("draft", "changed draft")).outcome));
    auto reset = table.prepare(TableChange::replace_all, {});
    check(bool(reset.outcome) && bool(table.publish(reset.ticket)));
    auto read = read_diagnostic_right(captured.pin);
    check(bool(read.outcome));
    auto json = ir::Json::parse(read.payload, nullptr, false);
    check(json.is_array() && json.size() == 3);
    check(json[0]["message_id"] == "left-tail" && json[1]["message_id"] == "m" &&
          json[2]["message_id"] == "draft");
    check(json[2] == std::get<ir::Json>(ir::encode_message(&*snapshot.spans[1].draft)));
    check(std::get<ir::Text>(snapshot.spans[1].draft->parts.front()).text == "original draft");
    auto empty = table.capture_diagnostic_right({0, 0});
    check(bool(empty.outcome) && read_diagnostic_right(empty.pin).payload == "[]");
    check(table.capture_diagnostic_right({1, 0}).outcome.code == TableCode::invalid);
    check(read_diagnostic_right({}).outcome.code == TableCode::invalid);
}
void frozen_span_contract() {
    TurnTable direct, foreign;
    auto left = ir::Json::parse(turn("L", "settled", 1, "left"), nullptr, false);
    auto active = ir::Json::parse(turn("A", "active", 2, "active"), nullptr, false);
    auto assistant = ir::Json::parse(fragment("a", "accepted"), nullptr, false);
    assistant["metadata"] = {{"first", 1}, {"second", 2}};
    active["messages"].push_back(assistant);
    left["messages"].push_back(ir::Json::parse(fragment("L-a", "settled answer"), nullptr, false));
    for (auto const& value : {left.dump(), active.dump()}) {
        auto opened = direct.prepare(TableChange::append, {{value}});
        check(bool(opened.outcome) && bool(direct.publish(opened.ticket)));
    }
    auto captured = direct.capture_frozen_source({1, 0}, "@1:cut", {});
    check(bool(captured.outcome));
    auto proof = direct.capture_frozen_span({1, 2}, "stamp");
    check(bool(proof.outcome) && proof.pin.value &&
          direct.validate_frozen_span(proof.pin, {1, 2}, "stamp").seen);
    check(!direct.validate_frozen_span(proof.pin, {1, 1}, "stamp").seen);
    check(!direct.validate_frozen_span(proof.pin, {1, 2}, "wrong").seen);
    check(!foreign.validate_frozen_span(proof.pin, {1, 2}, "stamp").seen);
    check(direct.capture_frozen_span({1, 3}, "stamp").outcome.code == TableCode::invalid);
    active["messages"].push_back(
        ir::Json::parse(fragment("tail", "R-only", ir::Role::user), nullptr, false));
    active["revision"] = 3;
    auto grown = direct.prepare(TableChange::replace, {{active.dump()}});
    check(bool(grown.outcome) && bool(direct.publish(grown.ticket)));
    check(direct.validate_frozen_span(proof.pin, {1, 2}, "stamp").seen);
    active["messages"][1]["metadata"] = {{"second", 2}, {"first", 1}};
    active["revision"] = 4;
    auto reordered = direct.prepare(TableChange::replace, {{active.dump()}});
    check(bool(reordered.outcome) && bool(direct.publish(reordered.ticket)));
    check(!direct.validate_frozen_span(proof.pin, {1, 2}, "stamp").seen);
    auto same = [](ir::Json left, ir::Json right) {
        return submission_detail::frozen_json_equal(&left, &right);
    };
    check(!same(ir::Json(true), ir::Json(1)));
    check(!same(ir::Json(0.0), ir::Json(-0.0)));
    check(!same(ir::Json(1), ir::Json(1.0)));
    check(same(ir::Json(std::int64_t(1)), ir::Json(std::uint64_t(1))));
    auto reset = direct.prepare(TableChange::replace_all, {});
    check(bool(reset.outcome) && bool(direct.publish(reset.ticket)));
    check(!direct.validate_frozen_span(proof.pin, {1, 2}, "stamp").seen);
    auto compact = project_frozen_compact(captured.pin, "[]", true,
                                          pal::native_v1::model::replay::window_schema);
    check(bool(compact.outcome) && compact.ids == std::vector<std::string>{"m", "L-a"});
    check(
        compact.wire && compact.wire == compact.raw &&
        std::get<ir::Text>(compact.wire->slices().front().messages().front().parts.front()).text ==
            "left");
    auto const& series = captured.pin.value->turns.front().messages.base;
    auto base = series->locate(0).batch;
    check(compact.wire->count == 2 && compact.wire->slices().size() == 1 &&
          compact.wire->slices().front().messages().front().parts.data() ==
              base->front().parts.data());
    check(std::holds_alternative<ir::Error>(ir::MessageSlice::select(base, base->size(), 1)));
    check(std::holds_alternative<ir::Error>(
        ir::MessageSlice::select(base, 1, std::numeric_limits<std::size_t>::max())));
    check(std::holds_alternative<ir::Error>(ir::MessageSlice::select({}, 0, 0)));
    auto end = std::get<ir::MessageSlice>(ir::MessageSlice::select(base, base->size(), 0));
    check(end.view().messages().empty() && !end.extend(base, base->size()));
    // Raw and model reads of this same cut borrow the exact parts and replay.
    // A selection change on the same range cannot hit the other wire cache.
    left["messages"][0]["metadata"] = {{"result_snapshots", ir::Json::array({"satellite"})},
                                       {"conversation_timestamp", "old"}};
    left["messages"][1]["metadata"] = {{"conversation_origin", "archive"},
                                       {"committed_items", ir::Json::array()}};
    auto tagged = direct.prepare(TableChange::append, {{left.dump()}});
    check(bool(tagged.outcome) && bool(direct.publish(tagged.ticket)));
    auto marked =
        direct
            .capture_mixed_source({1, 0}, "@1:tagged", {},
                                  [](std::uint32_t c) noexcept { return c >= 32 && c < 127; })
            .source;
    check(bool(marked.outcome) && marked.pin.value);
    auto split = project_frozen_compact(marked.pin, "[]", true,
                                        pal::native_v1::model::replay::window_schema);
    check(bool(split.outcome) && split.raw != split.wire && split.wire->slices().size() == 1 &&
          split.raw->slices().size() == 1);
    auto const& model_range = split.wire->slices().front();
    auto const& raw_range = split.raw->slices().front();
    check(!model_range.identity().matches(raw_range));
    auto selected = model_range.messages(), logical = raw_range.messages();
    check(selected.size() == 2 && selected[0].metadata.size() == 0 &&
          logical[0].metadata.size() == 1);
    for (std::size_t i = 0; i < selected.size(); ++i)
        check(selected[i].parts.data() == logical[i].parts.data() &&
              selected[i].same_replay_storage(logical[i]));
    check(!selected[1].metadata.contains("committed_items") &&
          !logical[1].metadata.contains("committed_items"));
    check(logical[1].legacy_owner_fields().at("committed_items") == ir::Json::array());
    check(!selected[1].legacy_owner_fields().contains("conversation_origin") &&
          logical[1].legacy_owner_fields().contains("conversation_origin"));
    auto wire_json = ir::encode_message(selected[1]);
    check(std::get<ir::Json>(wire_json).at("metadata").empty());
    auto rebuilt = project_frozen_compact(marked.pin, "[]", true,
                                          pal::native_v1::model::replay::window_schema);
    check(bool(rebuilt.outcome) && model_range.identity().matches(rebuilt.wire->slices().front()));
    auto unknown = ir::Json{{"future_policy", true},
                            {"conversation_timestamp", 1},
                            {"committed_items", ir::Json::array()}};
    // The record retains arbitrary owner data, but a model view cannot grant
    // wire authority to an untyped future annotation (eb3418be).
    check(
        ir::MetadataView(lease::access::make_ro(std::as_const(unknown)), ir::MetadataSelection::all)
            .materialize() == unknown);
    check(ir::MetadataView(lease::access::make_ro(std::as_const(unknown)),
                           ir::MetadataSelection::model)
              .materialize()
              .empty());
    // A noncanonical old commitment record is still exactly exportable,
    // but cannot authorize settlement or change the model-semantic bytes.
    auto old_message = std::get<ir::Json>(ir::encode_message(logical[1]));
    auto old_semantic = std::get<ir::Json>(ir::encode_semantic_message(selected[1]));
    for (auto legacy : {ir::Json::array({"satellite"}), ir::Json{{"not", "a commitment"}},
                        ir::Json::array({{{"item_id", "old"}, {"item_kind", "message"}}})}) {
        old_message["metadata"]["committed_items"] = legacy;
        auto restored = std::get<ir::Message>(ir::decode_message(old_message));
        check(!restored.metadata.contains("committed_items"));
        check(std::get<ir::Json>(ir::encode_message(&restored)) == old_message);
        check(std::get<ir::Json>(ir::encode_semantic_message(
                  ir::MessageView(lease::access::make_ro(std::as_const(restored)),
                                  ir::MetadataSelection::model))) == old_semantic);
    }
    // A genuine recovery control has typed presence and still refuses
    // settled history. Arbitrary legacy spelling stays on the owner.
    for (auto raw : {ir::Json(true), ir::Json(false), ir::Json("legacy"), ir::Json(nullptr)}) {
        auto record = old_message;
        record["metadata"]["preserve_replay_for_output_recovery"] = raw;
        record["metadata"]["protocol_tool_inventory_adapted"] = true;
        auto restored = std::get<ir::Message>(ir::decode_message(record));
        {
            auto view = ir::MessageView(lease::access::make_ro(std::as_const(restored)),
                                        ir::MetadataSelection::model);
            check(view.metadata.size() == 0);
            check(view.recovery_replay() ==
                  (raw == true ? ir::RecoveryReplay::preserve : ir::RecoveryReplay::malformed));
            auto projected = view.legacy_owner_fields();
            check(projected["preserve_replay_for_output_recovery"] == (raw == true));
            check(!projected.contains("protocol_tool_inventory_adapted"));
        }
        check(restored.owner.protocol_adapted());
        auto exported = std::get<ir::Json>(ir::encode_message(&restored));
        check(exported["metadata"]["preserve_replay_for_output_recovery"] == raw);
        check(exported["metadata"]["protocol_tool_inventory_adapted"] == true);
        ProjectionFacts facts;
        auto invalid = TurnTable::wire_needs_normalization(&restored, &facts);
        check(std::get<TableOutcome>(invalid).code == TableCode::unsupported);
    }
    check(project_frozen_compact({}, "[]", true, pal::native_v1::model::replay::window_schema)
              .outcome.code == TableCode::invalid);
}

void compact_install_contract() {
    TurnTable direct, legacy;
    auto boundary = ir::Json::parse(turn("A", "active", 1, "left-boundary"), nullptr, false);
    boundary["messages"].push_back(
        ir::Json::parse(fragment("tail", "right-boundary", ir::Role::user), nullptr, false));
    auto seed = turn("seed", "settled", 0, "summary");
    for (auto* table : {&direct, &legacy}) {
        for (auto const& value : {turn("L", "settled", 0, "left"), boundary.dump(),
                                  turn("R", "active", 7, "unmodified right")}) {
            auto prepared = table->prepare(TableChange::append, {{value}});
            check(bool(prepared.outcome) && bool(table->publish(prepared.ticket)));
        }
    }
    auto proof = direct.capture_frozen_span({1, 1}, "stamp");
    check(bool(proof.outcome));
    auto retained_token = direct.lookup("R").token;
    auto retained_messages = std::get<MessageSeries>(direct.read_messages("R", retained_token));
    auto obsolete = direct.prepare_compact_install(proof.pin, {1, 1}, "stamp", seed, true);
    check(bool(obsolete.outcome));
    for (auto* table : {&direct, &legacy}) {
        check(bool(table->stream_assistant("A", fragment("draft", "mutable draft")).outcome));
    }
    check(direct.publish(obsolete.ticket).code == TableCode::stale);
    check(bool(direct.abort(obsolete.ticket)));
    auto prior = direct.checkpoint({});
    check(bool(prior.outcome));
    auto candidate = direct.prepare_compact_install(proof.pin, {1, 1}, "stamp", seed, true);
    check(bool(candidate.outcome) && candidate.retired == std::vector<std::string>{"L"} &&
          candidate.successors.size() == 2);
    check(candidate.successors[0].value->turn_id == "seed" &&
          candidate.successors[1].value->turn_id == "A");
    check(direct.lookup("L").outcome.code == TableCode::ok &&
          bool(direct.publish(candidate.ticket)));
    check(direct.lookup("L").outcome.code == TableCode::missing);
    check(direct.lookup("seed").token.value == candidate.seed_token.value);
    check(direct.lookup("R").token.value == retained_token.value);
    check(std::get<MessageSeries>(direct.read_messages("R", retained_token)) == retained_messages);
    auto suffix =
        ir::Json::parse(legacy.read("A", legacy.lookup("A").token).payload, nullptr, false);
    suffix["messages"].erase(suffix["messages"].begin());
    suffix["revision"] = suffix["revision"].get<std::uint64_t>() + 1;
    auto old = legacy.prepare(TableChange::replace_all,
                              {{seed, suffix.dump(), turn("R", "active", 7, "unmodified right")}});
    check(bool(old.outcome) && bool(legacy.publish(old.ticket)));
    for (auto const& id : {"seed", "A", "R"})
        check(direct.read(id, direct.lookup(id).token).payload ==
              legacy.read(id, legacy.lookup(id).token).payload);
    check(!direct.open_round("A").token.value && !legacy.open_round("A").token.value);
    auto changed = direct.checkpoint(prior.cursor);
    auto encoded = ir::Json::from_msgpack(changed.payload, true, false);
    check(bool(changed.outcome) && encoded["changed"].size() == 2);
    check(encoded["changed"][0]["turn_id"] == "seed" && encoded["changed"][1]["turn_id"] == "A");
    for (auto* table : {&direct, &legacy}) {
        check(bool(table->stream_assistant("A", fragment("draft", "completed draft")).outcome));
    }
    check(direct.read("A", direct.lookup("A").token).payload ==
          legacy.read("A", legacy.lookup("A").token).payload);
}
void semantic_checkpoint_contract() {
    namespace checkpoint = pal::native_v1::history::checkpoint;
    std::string raw =
        R"({"schema":"pal.compaction.continuity.v1","kind":"pal","summary":{"summary":"继续 ,}"},"continuity":{"constraints":[],"state":["fact"],"decisions":[],"references":[]},"retained_result_refs":["r","r"],"memory_candidates":[null],})";
    auto available = R"([{"snapshot_id":"r","path":"old"},{"snapshot_id":"r","path":"new"}])";
    auto good = checkpoint::validate("```json\n" + raw + "\n```", "pal.compaction.continuity.v1",
                                     "pal", true, available);
    check(good.code == checkpoint::Code::ok && good.summary == "继续 ,}");
    auto document = ir::parse_json(good.payload);
    check(std::holds_alternative<ir::Json>(document));
    auto payload = std::get<ir::Json>(std::move(document));
    check(payload.at("result_snapshots").dump() == R"([{"snapshot_id":"r","path":"new"}])");
    check(payload.at("memory_candidates").empty());
    check(payload.at("compaction_diagnostics").dump() ==
          R"(["memory_candidates[0]:invalid_object"])");
    namespace proposal = pal::native_v1::memory::proposal;
    auto normalized = proposal::normalize_json(
        R"([{"kind":" FACT ","title":"title","summary":"body","search_text":"text","topics":[" a ","a","　","中文"],"extra":true},{"kind":[]},null])",
        true, 5);
    check(normalized.code == proposal::Code::ok);
    check(
        normalized.candidates ==
        R"([{"kind":"fact","title":"title","summary":"body","search_text":"text","topics":["a","中文"],"source_excerpt":"text"}])");
    check(
        normalized.diagnostics ==
        R"(["memory_candidates[0]:extra_fields_removed","memory_candidates[1]:unhashable type: 'list'","memory_candidates[2]:invalid_object"])");
    check(proposal::normalize_json("null", true, 5).candidates == "[]");
    check(proposal::normalize_json("{}", true, 5).diagnostics ==
          R"(["memory_candidates:invalid_array"])");
    check(proposal::normalize_json("[", false, 0).code == proposal::Code::malformed);
    check(good.rendered.find("- r: new (historical output, not current source state)") !=
          std::string::npos);
    check(checkpoint::validate(raw, "pal.compaction.continuity.v1", "pal", true, "[]").diagnostic ==
          "retained_result_refs contains an unknown snapshot ID");
    check(
        checkpoint::validate(R"({"x":1,"x":2})", "pal.compaction.continuity.v1", "pal", true, "[]")
            .diagnostic == "output is not valid JSON");
    check(checkpoint::validate(raw + " {}", "pal.compaction.continuity.v1", "pal", true, available)
              .code == checkpoint::Code::validation);
}
void tool_context_pin_publication() {
    TurnTable direct, portable;
    ir::Response response;
    response.message.role = ir::Role::assistant;
    response.message.message_id = "a";
    response.message.parts.emplace_back(ir::Text{"thinking done"});
    response.message.parts.emplace_back(ir::ToolCall{"c", "call_tool", {{"name", "lookup"}}});
    response.message.parts.emplace_back(ir::ToolCall{"d", "other", ir::Json::object()});
    response.message.replay =
        ir::Replay{ir::ShapeId{"openai_completion"}, "local", "model", ir::Json::object(), {}};
    response.finish_reason = ir::Finish::tool_calls;
    auto sealed = ir::NativeValues::seal_response(response);
    check(std::holds_alternative<ir::ResponseRef>(sealed));
    auto pin = std::get<ir::ResponseRef>(sealed);
    ToolContexts values{
        pin,
        {{{" 继续 ",
           "reference",
           R"({"nested":{"arr":[1,"你"]},"source_tool_call_id":"forged"})",
           {"artifact-a"}}},
         {{"other result context", "attachment", R"({"source_tool_name":"forged"})", {}}}}};
    for (auto* table : {&direct, &portable}) {
        auto opened = table->prepare(TableChange::append, {{turn("t", "active", 0, "prefix")}});
        check(bool(opened.outcome) && bool(table->publish(opened.ticket)));
        check(bool(table->stream_response("t", pin, false, "time").outcome));
        check(table->prepare_tool_contexts("t", values, false).outcome.code == TableCode::invalid);
        for (auto const& [id, name] : {std::pair{"c", "call_tool"}, std::pair{"d", "other"}}) {
            ir::Message result;
            result.role = ir::Role::tool;
            result.message_id = std::string("result-") + id;
            result.parts.emplace_back(ir::ToolResult{id, name, "body"});
            auto payload = std::get<ir::Json>(ir::encode_message(&result)).at("parts").at(0).dump();
            auto prepared =
                table->prepare_tool_result("t", result.message_id, payload, "time", false, false);
            check(bool(prepared.outcome) && bool(table->publish(prepared.ticket)));
            if (std::string_view(id) == "c")
                check(table->prepare_tool_contexts("t", values, false).outcome.code ==
                      TableCode::schema);
        }
    }
    auto previous = direct.lookup("t").token;
    auto wrong = values;
    wrong.groups.pop_back();
    check(direct.prepare_tool_contexts("t", wrong, false).outcome.code == TableCode::schema);
    response.message.message_id = "stale";
    wrong = values;
    wrong.accepted = std::get<ir::ResponseRef>(ir::NativeValues::seal_response(response));
    check(direct.prepare_tool_contexts("t", wrong, false).outcome.code == TableCode::stale);
    wrong = values;
    wrong.groups[0][0].artifacts.push_back("artifact-a");
    check(direct.prepare_tool_contexts("t", wrong, false).outcome.code == TableCode::schema);
    wrong = values;
    wrong.groups[0][0].content = "　";
    check(direct.prepare_tool_contexts("t", wrong, false).outcome.code == TableCode::schema);
    check(direct.lookup("t").token.value == previous.value);
    auto native = direct.prepare_tool_contexts("t", values, true);
    check(bool(native.outcome) && native.changed && bool(direct.publish(native.ticket)));
    ir::Message first;
    first.message_id = "tool-context:c:0";
    first.semantic_kind = "reference";
    first.parts.emplace_back(ir::Text{" 继续 "});
    first.parts.emplace_back(ir::ArtifactRef{"artifact-a", {}, {}, {}, {}, {}});
    first.metadata = {{"nested", {{"arr", ir::Json::array({1, "你"})}}},
                      {"source_tool_call_id", "c"},
                      {"source_tool_name", "call_tool"}};
    ir::Message second;
    second.message_id = "tool-context:d:0";
    second.semantic_kind = "attachment";
    second.parts.emplace_back(ir::Text{"other result context"});
    second.metadata = {{"source_tool_name", "other"}, {"source_tool_call_id", "d"}};
    auto legacy =
        portable.prepare_context("t",
                                 {ContextAppendKind::user_batch,
                                  {{std::get<ir::Json>(ir::encode_message(&first)).dump(),
                                    std::get<ir::Json>(ir::encode_message(&second)).dump()}},
                                  {},
                                  "",
                                  "null",
                                  ""},
                                 true);
    check(bool(legacy.outcome) && legacy.changed && bool(portable.publish(legacy.ticket)));
    check(direct.read("t", native.token).payload == portable.read("t", legacy.token).payload);
    auto repeated = direct.prepare_tool_contexts("t", values, false);
    check(bool(repeated.outcome) && !repeated.changed &&
          repeated.token.value == native.token.value);
    wrong = values;
    wrong.groups[1][0].content += " changed";
    check(direct.prepare_tool_contexts("t", wrong, false).outcome.code == TableCode::schema);
    check(direct.lookup("t").token.value == native.token.value);
}
void context_publication_and_active_facts() {
    TurnTable table;
    auto payload = ir::Json::parse(turn("ctx", "active", 0, "prefix"), nullptr, false);
    payload["metadata"]["conversation_tracking"] = true;
    auto start = table.prepare(TableChange::append, {{payload.dump()}});
    check(bool(start.outcome) && bool(table.publish(start.ticket)));
    auto original = table.active_record("ctx", table.lookup("ctx").token);
    auto original_wire = table.project_active("ctx", original.token);
    check(bool(original_wire.batch.outcome) && original_wire.active->count == 1);

    check(bool(original.outcome) && original.revision == 0 &&
          original.last_role == ir::Role::user && original.raw_ids.size() == 1);
    auto user = fragment("user", "interjection", ir::Role::user);
    ContextAppend input{ContextAppendKind::user, {{user}}, {}, "", "null", "stamp"};
    auto one = table.prepare_context("ctx", input, true);
    check(bool(one.outcome) && one.changed && one.references.value->turn_id == "ctx");
    check(table.lookup("ctx").token.value == original.token.value);
    check(bool(table.publish(one.ticket)));
    auto again = table.prepare_context("ctx", input, true);
    check(bool(again.outcome) && !again.changed && !again.ticket.value &&
          again.token.value == one.token.value && !again.references.value);
    auto current = table.active_record("ctx", one.token);
    auto current_wire = table.project_active("ctx", one.token);
    check(bool(current_wire.batch.outcome) && current_wire.active->count == 2);
    check(original_wire.active->slices().front().identity().matches(
        current_wire.active->slices().front()));

    check(current.revision == 1 && current.raw_ids.size() == 2);
    check(std::get<std::string>(
              current.raw.value->messages->back()->owner.conversation.timestamp) == "stamp");
    check(original.raw.value->messages->size() == 1);
    check(current.raw.value->messages.shared_prefix(original.raw.value->messages, 2) == 1);
    check(current.raw.value->messages->front() == original.raw.value->messages->front());
    auto context = fragment("context", "new context", ir::Role::user);
    auto extra = fragment("extra", "new context", ir::Role::user);
    ContextAppend batch{ContextAppendKind::user_batch,
                        {{context, context, extra}},
                        1,
                        "ext",
                        "{\"states\":{}}",
                        ""};
    auto two = table.prepare_context("ctx", batch, false);
    check(two.changed && bool(two.outcome) && !two.references.value &&
          bool(table.publish(two.ticket)));
    auto header = table.active_record("ctx", two.token);
    check(header.revision == 4 && header.raw_ids.size() == 4);
    check(header.raw.value->messages.shared_prefix(current.raw.value->messages, 4) == 2);
    check(header.raw.value->messages->leaf_count() ==
          current.raw.value->messages->leaf_count() + 1);
    check(table.prepare_context("ctx", batch, false).outcome.code == TableCode::stale);
    batch.expected_revision = 4;
    auto replay = table.prepare_context("ctx", batch, false);
    check(bool(replay.outcome) && !replay.changed);
    auto conflict = fragment("context", "wrong", ir::Role::user);
    batch.inputs.payloads = {fragment("unpublished", "text", ir::Role::user), conflict};
    check(table.prepare_context("ctx", batch, false).outcome.code == TableCode::schema);
    check(table.lookup("ctx").token.value == two.token.value);
    ir::Message prompt;
    prompt.role = ir::Role::developer;
    prompt.message_id = "prompt";
    prompt.semantic_kind = "pal_prompt_context";
    prompt.parts.emplace_back(ir::Text{"instruction"});
    ContextAppend p{ContextAppendKind::prompt,
                    {{std::get<ir::Json>(ir::encode_message(&prompt)).dump()}},
                    4,
                    "",
                    "{\"excluded\":[]}",
                    ""};
    auto three = table.prepare_context("ctx", p, true);
    check(three.changed && bool(three.outcome) && bool(table.publish(three.ticket)));
    auto facts = table.active_record("ctx", three.token);
    check(facts.revision == 5 && facts.last_role == ir::Role::developer &&
          facts.excludable == std::vector<std::string>{"prompt"});
    check(facts.context.facts.messages.size() == facts.raw_ids.size());
    ir::Message assistant;
    assistant.role = ir::Role::assistant;
    assistant.message_id = "call";
    assistant.parts.emplace_back(ir::ToolCall{"c", "probe", ir::Json::object()});
    auto draft =
        table.stream_assistant("ctx", std::get<ir::Json>(ir::encode_message(&assistant)).dump());
    check(bool(draft.outcome));
    p.expected_revision = 6;
    auto unchanged = table.prepare_context("ctx", p, true);
    check(bool(unchanged.outcome) && !unchanged.changed);
    p.metadata_payload = "{\"excluded\":[\"prompt\"]}";
    check(table.prepare_context("ctx", p, false).outcome.code == TableCode::schema);
    check(table.lookup("ctx").token.value == draft.token.value);
}
void prompt_text_digest() {
    namespace pc = prompt_context;
    pc::Candidate candidate;
    candidate.instruction = true;
    candidate.semantic_source = pc::SemanticSource::canonical_text;
    std::string control = "a";
    control.push_back('\0');
    control += "\x01\b\f\n\r\t\"\\\x7f中文🙂\u2028\u2029";
    candidate.body_parts.emplace_back(ir::Text{std::move(control)});
    candidate.body_parts.emplace_back(ir::Text{"second"});
    pc::TextSemanticDigest digest;
    auto hashed = digest.hash(&candidate);
    check(std::get<std::string>(hashed) ==
          "25907eb426d00ca7cd9eddc346860569de40549e0132e1c6e7a12f42e302468f");
    candidate.body_parts.clear();
    candidate.instruction = false;
    auto empty = digest.hash(&candidate);
    check(
        std::get<std::string>(empty) ==
        std::get<std::string>(pc::digest(
            R"({"instruction": false, "parts": [{"text": "", "type": "text"}], "role": "developer", "withdrawn": false})")));
    for (auto extent : {7u, 8u, 15u, 16u, 17u, 31u, 32u, 4095u, 4096u, 4097u}) {
        std::string text(extent, 'a');
        text += "继续🙂\\\"\n\x7f";
        text += std::string(extent, 'b');
        candidate.body_parts = {ir::Text{text}};
        candidate.role = ir::Role::user;
        candidate.withdrawn = true;
        auto semantic = std::string("{\"instruction\": false, \"parts\": [{\"text\": ") +
                        ir::Json(text).dump() +
                        ", \"type\": \"text\"}], \"role\": \"user\", \"withdrawn\": true}";
        check(std::get<std::string>(digest.hash(&candidate)) ==
              std::get<std::string>(pc::digest(semantic)));
    }
    candidate.body_parts.clear();
    candidate.body_parts.emplace_back(ir::Image{"url", {}});
    check(std::holds_alternative<pc::Failure>(digest.hash(&candidate)));
    candidate.body_parts.clear();
    candidate.body_parts.emplace_back(ir::Text{std::string("\xc0\x80", 2)});
    check(std::holds_alternative<pc::Failure>(digest.hash(&candidate)));
}
void typed_checklist_history_details() {
    namespace pc = prompt_context;
    auto fact = [](ir::Json payload, std::string kind = "pal_prompt_context") {
        ir::Message message;
        message.role = ir::Role::user;
        message.message_id = "typed-checklist";
        message.semantic_kind = std::move(kind);
        message.parts.emplace_back(ir::Text{"historical checklist fact"});
        message.metadata = std::move(payload);
        message.metadata["history_fact"] = "checklist";
        message.metadata["scope_turn_id"] = "turn";
        auto imported = ir::NativeValues::seal_messages({std::move(message)});
        check(std::holds_alternative<ir::MessageBatch>(imported));
        return std::get<ir::MessageBatch>(std::move(imported));
    };
    pc::ChecklistView view;
    auto full = fact({{"checklist_active", true},
                      {"remaining", ir::Json::array({"one", "two"})},
                      {"remaining_count", 2}});
    auto const& message = (*full.get())[0];
    check(message.metadata.empty());
    check(message.owner.context.number(ir::ContextField::remaining_count) == 2);
    view.observe(&message, "turn");
    check(view.active == true && view.reminder_seen &&
          view.remaining == std::vector<std::string>{"one", "two"});
    auto short_fact = fact({{"checklist_active", true}, {"remaining_count", 2}});
    view.observe(&((*short_fact.get())[0]), "other");
    check(view.remaining == std::vector<std::string>{"one", "two"});
    auto unrelated = fact({{"checklist_active", false}}, "ordinary");
    view.observe(&((*unrelated.get())[0]), "other");
    check(view.active == true && view.remaining == std::vector<std::string>{"one", "two"});
    auto malformed = fact({{"checklist_active", true}, {"remaining", ir::Json::array({"one", 2})}});
    view.observe(&((*malformed.get())[0]), "other");
    check(view.active == true && !view.remaining);
    auto closed = fact({{"checklist_active", false}, {"remaining", ir::Json::array()}});
    view.observe(&((*closed.get())[0]), "other");
    check(view.active == false && view.remaining == std::vector<std::string>{});
}
void prompt_plan_publication() {
    namespace pc = prompt_context;
    TurnTable table;
    auto start = table.prepare(TableChange::append, {{turn("plan", "active", 0, "request")}});
    check(bool(start.outcome) && bool(table.publish(start.ticket)));
    auto original = table.lookup("plan").token;
    auto request = [](std::string value) {
        PromptPlanInput input;
        input.stable_payload = "[]";
        input.request.boundary = "stable";
        pc::Candidate item;
        item.key = "source";
        item.title = "A & B";
        item.role = ir::Role::developer;
        item.semantic = "{\"instruction\": false, \"parts\": [{\"text\": \"" + value +
                        "\", \"type\": \"text\"}], \"role\": \"developer\", \"withdrawn\": false}";
        item.body_parts.emplace_back(ir::Text{std::move(value)});
        input.request.candidates.push_back(std::move(item));
        return input;
    };
    auto first = table.prepare_prompt_plan("plan", request("one"), true);
    check(bool(first.outcome) && first.mutation.changed && first.frozen == "[]" &&
          first.mutation.references.value->turn_id == "plan");
    check(table.lookup("plan").token.value == original.value);
    check(bool(table.publish(first.mutation.ticket)));
    auto unchanged = table.prepare_prompt_plan("plan", request("one"), true);
    check(bool(unchanged.outcome) && !unchanged.mutation.changed &&
          unchanged.mutation.token.value == first.mutation.token.value);
    auto next = table.prepare_prompt_plan("plan", request("two"), false);
    check(bool(next.outcome) && next.mutation.changed);
    auto winner = table.prepare_context("plan",
                                        {ContextAppendKind::user,
                                         {{fragment("u", "interjection", ir::Role::user)}},
                                         {},
                                         "",
                                         "null",
                                         ""},
                                        false);
    check(winner.changed && bool(table.publish(winner.ticket)));
    check(table.publish(next.mutation.ticket).code == TableCode::stale);
    check(bool(table.abort(next.mutation.ticket)));
    auto current = table.active_record("plan", winner.token);
    check(current.revision == 2 && current.raw.value->messages->size() == 3);
    auto const& state = current.raw.value->metadata.at("prompt_context_state");
    check(state.at("sources").at("source").at("revision") == 1);
    check(std::get<ir::Text>((*current.raw.value->messages)[1]->parts[0]).text ==
          "<pal_context name=\"A &amp; B\">\n");
    auto conflict = request("two");
    conflict.request.candidates[0].source_revision = 1;
    check(table.prepare_prompt_plan("plan", std::move(conflict), false).outcome.code ==
          TableCode::plan);
    auto withdrawal = request("two");
    withdrawal.request.candidates.clear();
    auto removed = table.prepare_prompt_plan("plan", std::move(withdrawal), false);
    check(removed.mutation.changed && bool(table.publish(removed.mutation.ticket)));
    auto final = table.active_record("plan", removed.mutation.token);
    auto const& source =
        final.raw.value->metadata.at("prompt_context_state").at("sources").at("source");
    check(source.at("revision") == 2 && source.at("withdrawn") == true);
    check(current.raw.value->messages->size() == 3);
    // Permissive raw tool evidence is not canonical IR input. The last
    // duplicate key is the one observed by the portable JSON decoder.
    auto data = pc::first_object("prefix {\"active\":false,\"active\":true} trailing");
    check(data.at("active") == true);
}
void turn_conversation_import_export() {
    using namespace submission_detail;
    auto original = ir::Json{{"conversation_tracking", true},
                             {"conversation_input_kind", "user"},
                             {"conversation_replies", ir::Json::array({{{"message_id", "reply"},
                                                                        {"source_message_id", "m"},
                                                                        {"text", "answer"},
                                                                        {"timestamp", "stamp"},
                                                                        {"partial", false},
                                                                        {"extension", 17}},
                                                                       {{"legacy", nullptr}}})},
                             {"generic", "untouched"}};
    auto metadata = original;
    TurnConversationRecord conversation;
    check(conversation.import(&metadata));
    check(metadata == ir::Json{{"generic", "untouched"}} && conversation.tracked());
    auto* rows = std::get_if<ConversationReplies>(&conversation.replies);
    check(rows && rows->size() == 2 && std::holds_alternative<ConversationReply>(rows->front()) &&
          std::holds_alternative<ir::Json>(rows->back()));
    auto exported = conversation.export_fields(metadata);
    check(json_equal(&exported, &original));
    auto changed = conversation;
    std::get<ConversationReply>(std::get<ConversationReplies>(changed.replies).front()).text =
        "changed";
    check(!turn_conversation_equal(&conversation, &changed, frozen_json_equal));
    auto duplicate = original;
    check(!conversation.import(&duplicate));

    ir::Message message;
    message.message_id = "m";
    message.semantic_kind = "user_request";
    message.parts.emplace_back(ir::Text{"question"});
    auto sealed = ir::NativeValues::seal_messages({std::move(message)});
    check(std::holds_alternative<ir::MessageBatch>(sealed));
    SubmissionSpan span{MessageSeries(std::get<ir::MessageBatch>(std::move(sealed))), 0, 1, {}};
    const std::string turn_id = "turn";
    ArchiveProjection projected;
    check(bool(project_archive_turn(&projected, &turn_id, &conversation, &span)));
    check(projected.rows.size() == 2 && projected.rows[1]["text"] == "answer" &&
          projected.rows[1]["origin"] == "channel_submission");
    auto malformed = ir::Json{{"conversation_replies", false},
                              {"conversation_tracking", "old"},
                              {"conversation_input_kind", nullptr}};
    auto old = malformed;
    TurnConversationRecord legacy;
    check(legacy.import(&malformed) && legacy.tracked());
    auto recovered = legacy.export_fields(malformed);
    check(json_equal(&recovered, &old));
    ArchiveProjection refused;
    check(project_archive_turn(&refused, &turn_id, &legacy, &span).code == TableCode::schema);
}
void record_actions() {
    TurnTable table;
    auto base = ir::Json::parse(turn("record", "active", 0, "request"), nullptr, false);
    base["metadata"]["conversation_tracking"] = true;
    auto initial = table.prepare(TableChange::append, {{base.dump()}});
    check(bool(initial.outcome) && bool(table.publish(initial.ticket)));
    auto first = table.active_record("record", table.lookup("record").token);
    check(table.is_active("record").seen && !table.is_active("absent").seen);
    check(table.contains_message("record", "m").seen &&
          !table.contains_message("record", "absent").seen);
    check(table.identity_at({0}).payload == "record" &&
          table.identity_at({1}).outcome.code == TableCode::missing);
    auto reply = table.prepare_record_action("record", ReplyAction{"reply", "stamp", false}, true);
    check(reply.changed && bool(reply.outcome) && reply.references.value &&
          bool(table.publish(reply.ticket)));
    auto second = table.active_record("record", reply.token);
    check(second.revision == 1 && second.raw.value->messages == first.raw.value->messages);
    check(first.raw.value->metadata.empty() && first.raw.value->conversation.tracked());
    check(second.raw.value->metadata.empty() && second.raw.value->conversation.tracked());
    auto const* replies = std::get_if<ConversationReplies>(&second.raw.value->conversation.replies);
    check(replies && replies->size() == 1);
    auto const& receipt = std::get<ConversationReply>(replies->front());
    check(receipt.source == "m" && receipt.text == "reply" && receipt.id == "reply:record:0");
    auto encoded_reply = ir::Json::parse(table.read("record", reply.token).payload, nullptr, false);
    check(encoded_reply["metadata"]["conversation_tracking"] == true &&
          encoded_reply["metadata"]["conversation_replies"][0]["timestamp"] == "stamp");
    auto duplicate =
        table.prepare_record_action("record", ReplyAction{"reply", "different", true}, true);
    check(bool(duplicate.outcome) && !duplicate.changed &&
          duplicate.token.value == reply.token.value && !duplicate.references.value);
    auto missing = table.prepare_record_action("missing", DiscardAction{"absent", true}, false);
    check(bool(missing.outcome) && !missing.changed && !missing.token.value);
    auto streamed =
        table.stream_assistant("record", fragment("draft", "unaccepted", ir::Role::assistant));
    check(bool(streamed.outcome));
    auto discarded = table.prepare_record_action("record", DiscardAction{"draft", false}, false);
    check(discarded.changed && bool(table.publish(discarded.ticket)));
    auto third = table.active_record("record", discarded.token);
    check(third.revision == 3 && third.raw.value->messages == second.raw.value->messages);
    auto close = table.prepare_record_action(
        "record", CloseAction{CloseKind::settle, 0, "", "", {}, false, true}, true);
    check(close.changed && close.rollback.value && close.references.value &&
          table.is_active("record").seen);
    check(bool(table.publish(close.ticket)) && !table.is_active("record").seen);
    auto closed = table.read_messages("record", close.token);
    check(std::get<MessageSeries>(closed) == third.raw.value->messages);
    auto rollback = table.prepare_record_rollback("record", close.rollback, true);
    check(rollback.changed && rollback.references.value && bool(table.publish(rollback.ticket)));
    auto restored = table.active_record("record", rollback.token);
    check(restored.revision == third.revision &&
          restored.raw.value->messages == third.raw.value->messages);
    check(submission_detail::turn_conversation_equal(&restored.raw.value->conversation,
                                                     &second.raw.value->conversation,
                                                     submission_detail::frozen_json_equal));
    check(table.prepare_record_rollback("record", close.rollback, false).outcome.code ==
          TableCode::stale);
    auto pending = ir::Message{};
    pending.role = ir::Role::assistant;
    pending.message_id = "pending";
    pending.state = ir::State::in_progress;
    pending.parts.emplace_back(ir::ToolCall{"call", "probe", ir::Json::object()});
    auto round =
        table.stream_assistant("record", std::get<ir::Json>(ir::encode_message(&pending)).dump());
    check(bool(round.outcome));
    check(
        table.prepare_record_action("record", CloseAction{CloseKind::settle}, false).outcome.code ==
        TableCode::schema);
    auto interrupted = table.prepare_record_action(
        "record", CloseAction{CloseKind::interrupt, 0, "cancel"}, false);
    check(interrupted.changed && bool(table.publish(interrupted.ticket)));
    auto payload = ir::Json::parse(table.read("record", interrupted.token).payload, nullptr, false);
    check(payload.at("state") == "interrupted" &&
          payload.at("metadata").at("settlement_reason") == "cancel");
    check(payload.at("metadata").at("discarded_assistant_drafts").at(0).at("message_id") ==
          "pending");
    auto early = table.prepare(TableChange::append, {{turn("early", "active", 0, "input")}});
    check(bool(early.outcome) && bool(table.publish(early.ticket)));
    auto early_before = table.active_record("early", table.lookup("early").token);
    auto aborted = table.prepare_record_action(
        "early", CloseAction{CloseKind::abort, 0, "provider failed"}, false);
    check(aborted.changed && bool(table.publish(aborted.ticket)));
    check(std::get<MessageSeries>(table.read_messages("early", aborted.token)) ==
          early_before.raw.value->messages);
}
void shape_repair_contract(std::string root) {
    namespace rr = replay_repair;
    for (auto shape :
         {"openai_completion", "openai_response", "anthropic_messages", "gemini_interactions"}) {
        ir::Replay replay{{shape}, "endpoint", "model", ir::Json::object()};
        if (std::string_view(shape) == "openai_completion") {
            replay.payload["message"] = {
                {"role", "assistant"},
                {"content", "text"},
                {"tool_calls", ir::Json::array({{{"id", "a"}}, {{"id", "b"}}})}};
        } else {
            auto key = std::string_view(shape) == "openai_response"      ? "output"
                       : std::string_view(shape) == "anthropic_messages" ? "content"
                                                                         : "steps";
            auto kind =
                std::string_view(shape) == "anthropic_messages" ? "tool_use" : "function_call";
            auto id_key = std::string_view(shape) == "openai_response" ? "call_id" : "id";
            replay.payload[key] = ir::Json::array({{{"type", "reasoning"}, {"text", "private"}},
                                                   {{"type", kind}, {id_key, "a"}},
                                                   {{"type", kind}, {id_key, "b"}}});
        }
        auto original = replay.payload;
        auto repaired = rr::repair(root, replay, {"a"});
        check(std::holds_alternative<ir::Replay>(repaired));
        auto value = std::get<ir::Replay>(std::move(repaired));
        check(value.source_payload && *value.source_payload == original &&
              value.payload != original);
        if (std::string_view(shape) == "openai_completion")
            check(value.payload.at("message").at("tool_calls").size() == 1);
        else {
            auto key = std::string_view(shape) == "openai_response"      ? "output"
                       : std::string_view(shape) == "anthropic_messages" ? "content"
                                                                         : "steps";
            check(value.payload.at(key).size() == 2 &&
                  value.payload.at(key).at(0).at("type") == "reasoning");
        }
        auto no_op = rr::repair(root, value, {"a"});
        check(std::holds_alternative<ir::Replay>(no_op) &&
              std::get<ir::Replay>(no_op).payload == value.payload);
        auto refused = rr::repair("/pal-nonexistent-repair-root", std::move(replay), {"a"});
        check(std::holds_alternative<rr::Failure>(refused));
    }
    std::cout << "four stateless shape replay repair images passed after unload\n";
}
void frozen_preamble_batches() {
    TurnTable table;
    auto source = std::get<ir::Json>(ir::parse_json(turn("t")));
    auto message = std::get<ir::Json>(ir::parse_json(fragment("s", "system", ir::Role::system)));
    message["prompt_region"] = "stable_system";
    message["metadata"]["conversation_origin"] = "facade";
    source["metadata"]["prompt_context_state"] = {{"preamble_epoch", "a"},
                                                  {"stable", ir::Json::array({message})}};
    auto initial = table.prepare(TableChange::append, {{source.dump()}});
    check(bool(initial.outcome) && bool(table.publish(initial.ticket)));
    auto token = table.frozen_preamble("a", {}).token;
    auto pinned = table.preamble_batch("a", token);
    check(bool(pinned.outcome) && pinned.plain_instruction && pinned.messages->size() == 1 &&
          pinned.wire->size() == 1);
    check(pinned.messages->front().owner.conversation.present() &&
          !pinned.wire->front().owner.conversation.present() &&
          pinned.wire->front().metadata.empty());
    source["revision"] = 1u;
    auto revised = table.prepare(TableChange::replace, {{source.dump()}});
    check(bool(revised.outcome) && bool(table.publish(revised.ticket)));
    auto warm = table.preamble_batch("a", token);
    check(bool(warm.outcome) && warm.messages == pinned.messages && warm.wire == pinned.wire);
    source["metadata"]["prompt_context_state"]["preamble_epoch"] = "b";
    auto rotated = table.prepare(TableChange::replace, {{source.dump()}});
    check(bool(rotated.outcome) && bool(table.publish(rotated.ticket)));
    check(table.preamble_batch("a", token).outcome.code == TableCode::stale);
    check(table.preamble_batch("b", token).outcome.code == TableCode::stale);
    check(pinned.messages->front().message_id == "s" && pinned.wire->front().metadata.empty());
}

void opening_publication() {
    TurnTable table;
    OpeningInput input{"{}", IngressText{"initial", "body", "{}", ""}, "stamp",
                       R"({"selected":"high"})"};
    auto pending = table.prepare_opening("t", input, true);
    check(bool(pending.outcome) && pending.changed &&
          table.lookup("t").outcome.code == TableCode::missing);
    check(bool(table.abort(pending.ticket)));
    auto bad = input;
    bad.timestamp = std::string(1, char(0xff));
    check(table.prepare_opening("t", std::move(bad), false).outcome.code == TableCode::schema);
    bad = input;
    bad.effort = "[]";
    check(table.prepare_opening("t", std::move(bad), false).outcome.code == TableCode::schema);
    check(table.lookup("t").outcome.code == TableCode::missing);
    auto first = table.prepare_opening("t", input, false);
    auto stale = table.prepare_opening("t", input, false);
    check(bool(first.outcome) && bool(stale.outcome) && bool(table.publish(first.ticket)));
    check(table.publish(stale.ticket).code == TableCode::stale);
    auto replay = table.prepare_opening("t", std::move(input), false);
    check(bool(replay.outcome) && !replay.changed && replay.token.value == first.token.value);
}
void effort_opening_publication() {
    TurnTable table;
    EffortPolicy policy{{"model", "shape", "origin", {"endpoint", "old"}},
                        "root",
                        4,
                        "low",
                        {"low", "high"},
                        {"low", "high"},
                        true};
    OpeningInput input{"{}", IngressText{"request", "user", "{}", ""}, {}, policy};
    auto detached = table.prepare_opening("later", input, false);
    auto route = lease::access::make_ro(std::as_const(policy.route));
    check(bool(detached.outcome) && !table.has_effort_update(route, true).seen);
    auto first_input = input;
    std::get<EffortPolicy>(first_input.effort).desired = "high";
    auto first = table.prepare_opening("first", std::move(first_input), false);
    check(bool(first.outcome) && bool(table.publish(first.ticket)));
    check(table.publish(detached.ticket).code == TableCode::stale &&
          table.lookup("later").outcome.code == TableCode::missing);
    auto retry = table.prepare_opening("later", input, false);
    check(bool(retry.outcome) && bool(table.publish(retry.ticket)));
    auto value = std::get<ir::Json>(ir::parse_json(table.read("later", retry.token).payload));
    check(value["metadata"]["pal_effort_pin"]["base"] == "high" &&
          value["metadata"]["pal_effort_pin"]["effective"] == "low");
    check(value["messages"][0]["metadata"]["pal_effort_update"]["effort"] == "low" &&
          table.has_effort_update(route, false).seen);
    std::get<EffortPolicy>(input.effort).supports_updates = false;
    check(table.prepare_opening("bad", std::move(input), false).outcome.code == TableCode::schema &&
          table.lookup("bad").outcome.code == TableCode::missing);
}
void interjection_publication() {
    TurnTable table;
    auto open = table.prepare(TableChange::append, {{turn("i")}});
    check(bool(open.outcome) && bool(table.publish(open.ticket)));
    auto first = RegisteredBody(
        flux_foundry::in_place,
        RegisteredIngress{"event-a", InterjectionMember{IngressText{"a", "one", "{}"}, "first"}});
    InterjectionAppend request{
        {first, InterjectionMember{fragment("b", "two", ir::Role::user), "second"}},
        true,
        "now",
        "i"};
    check(table.prepare_interjection("another", request, false).outcome.code == TableCode::stale);
    auto initial = table.lookup("i").token;
    auto pending = table.prepare_interjection("i", request, true);
    check(bool(pending.outcome) && pending.changed &&
          table.lookup("i").token.value == initial.value);
    check(bool(table.abort(pending.ticket)));
    auto bad = request;
    bad.members[1] =
        InterjectionMember{IngressText{std::string(1, char(0xff)), "bad", "{}"}, "second"};
    check(table.prepare_interjection("i", std::move(bad), false).outcome.code == TableCode::schema);
    check(table.lookup("i").token.value == initial.value);
    pending = table.prepare_interjection("i", request, false);
    check(bool(pending.outcome) && bool(table.publish(pending.ticket)));
    auto again = table.prepare_interjection("i", std::move(request), false);
    check(bool(again.outcome) && !again.changed && !again.ticket.value);
}
void pinned_history_range_contract() {
    ir::Response response;
    response.message.role = ir::Role::assistant;
    response.message.message_id = "response";
    response.message.parts.emplace_back(ir::Text{std::string(1024 * 1024, 'x')});
    response.message.replay = ir::Replay{{"openai_response"},
                                         "endpoint",
                                         "model",
                                         {{"opaque", std::string(1024 * 1024, 'y')}},
                                         ir::Json{{"source", true}}};
    auto sealed = ir::NativeValues::seal_response(std::move(response));
    check(std::holds_alternative<ir::ResponseRef>(sealed));
    auto owner = std::get<ir::ResponseRef>(std::move(sealed));
    ir::Message shell;
    shell.role = ir::Role::assistant;
    shell.message_id = "response";
    shell.prompt_region = ir::Region::active_history;
    shell.replay = ir::Replay{
        {"openai_response"}, "endpoint", "model", ir::Json::object(), ir::Json::object()};
    auto wire = std::get<ir::Json>(ir::encode_message(&shell));
    auto raw = wire;
    raw["metadata"]["conversation_timestamp"] = "private";
    auto composed =
        compose_history_ranges({{PinnedHistoryMessage{wire.dump(), raw.dump(), owner, owner}}});
    check(bool(composed.outcome) && composed.ids == std::vector<std::string>{"response"});
    check(bool(composed.range_raw) && bool(composed.range_wire));
    auto r = (*composed.raw->slices().begin()).messages();
    auto w = (*composed.wire->slices().begin()).messages();
    check(r[0].parts.data() == w[0].parts.data() && r[0].same_replay_storage(w[0]));
    check(r[0].legacy_owner_fields().contains("conversation_timestamp") &&
          !w[0].legacy_owner_fields().contains("conversation_timestamp"));
    check(r[0].prompt_region == ir::Region::active_history && same_range_message(r[0], w[0]));
    check(std::get<ir::Text>(w[0].parts[0]).text.size() == 1024 * 1024 &&
          w[0].read_replay([&](ir::Replay const* replay) {
              return replay->payload == owner->message.replay->payload;
          }));
    namespace replay = pal::native_v1::model::replay;
    auto slots = std::vector<replay::MessageSlot>{{0, "response", {owner, owner}}};
    auto batch = replay::decode_message_slots(ir::Json::array({wire}), slots);
    check(std::holds_alternative<ir::MessageBatch>(batch));
    auto pinned = std::get<ir::MessageBatch>(std::move(batch));
    check(pinned->size() == 1 &&
          same_range_message(
              ir::MessageView(lease::access::make_ro(std::as_const((*pinned.get())[0]))), w[0]));
    auto invalid_slots = slots;
    invalid_slots.push_back(slots[0]);
    check(std::holds_alternative<ir::Error>(
        replay::decode_message_slots(ir::Json::array({wire}), std::move(invalid_slots))));
    invalid_slots = slots;
    invalid_slots[0].message_id = "wrong-response";
    check(std::holds_alternative<ir::Error>(
        replay::decode_message_slots(ir::Json::array({wire}), std::move(invalid_slots))));
    raw["message_id"] = "wrong-response";
    auto refused =
        compose_history_ranges({{PinnedHistoryMessage{wire.dump(), raw.dump(), owner, owner}}});
    check(!refused.outcome && !refused.raw && !refused.wire);
    wire["replay"]["source_payload"] = nullptr;
    refused =
        compose_history_ranges({{PinnedHistoryMessage{wire.dump(), wire.dump(), owner, owner}}});
    check(!refused.outcome && !refused.raw && !refused.wire);
}
void summary_owner_equality() {
    using namespace submission_detail;
    ir::Message message;
    message.role = ir::Role::assistant;
    message.message_id = "summary";
    message.semantic_kind = "runtime_context_summary";
    message.parts.emplace_back(ir::Text{"rendered summary"});
    message.metadata = {{"schema", "pal.compaction.continuity.v1"},
                        {"kind", "pal"},
                        {"summary", "old"},
                        {"conversation_history", {{"compact_op_id", "operation"}, {"other", 1}}}};
    auto sealed = ir::NativeValues::seal_messages({std::move(message)});
    check(std::holds_alternative<ir::MessageBatch>(sealed));
    auto const original = std::get<ir::MessageBatch>(std::move(sealed))->front();
    check(original.metadata.empty() && original.owner.conversation.text_summary.has_value());
    auto changed = original;
    changed.owner.conversation.text_summary->document["summary"] = "different";
    check(!message_equal(&original, &changed) && !frozen_message_equal(&original, &changed));
    check(message_equal_with(&original, &changed, json_equal, json_equal, MessageEquality::model));
    changed = original;
    std::get<ir::SummaryArchiveRecord>(changed.owner.conversation.archive_reference).compact_op_id =
        std::string("different-op");
    check(!message_equal(&original, &changed) && !frozen_message_equal(&original, &changed));
    check(message_equal_with(&original, &changed, json_equal, json_equal, MessageEquality::model));
    changed = original;
    changed.owner.conversation.archive_reference = ir::Json(nullptr);
    check(!message_equal(&original, &changed));
    changed = original;
    changed.owner.conversation.text_summary->kind = ir::TextSummaryKind::bunshin;
    check(!message_equal(&original, &changed) && !frozen_message_equal(&original, &changed));
    check(message_equal_with(&original, &changed, json_equal, json_equal, MessageEquality::model));
    check(message_equal(&original, &original));
}
void prompt_provenance_owner_equality() {
    using namespace submission_detail;
    ir::Message message;
    message.role = ir::Role::user;
    message.semantic_kind = "runtime_context_skill";
    message.message_id = "skill";
    message.parts.emplace_back(ir::Text{"same rendered skill body"});
    message.metadata = {{"skill_id", "example"},
                        {"title", "Title"},
                        {"source_provider", "module"},
                        {"source_section", "context"},
                        {"source_title", "Source"}};
    auto sealed = ir::NativeValues::seal_messages({std::move(message)});
    check(std::holds_alternative<ir::MessageBatch>(sealed));
    auto const original = std::get<ir::MessageBatch>(std::move(sealed))->front();
    check(original.metadata.empty() && original.owner.conversation.prompt.present());
    auto changed = original;
    changed.owner.conversation.prompt.fields.front().value = std::string("different");
    check(!message_equal(&original, &changed) && !frozen_message_equal(&original, &changed));
    check(message_equal_with(&original, &changed, json_equal, json_equal, MessageEquality::model));
    changed = original;
    changed.owner.conversation.prompt.fields.back().value = ir::Json(nullptr);
    check(!message_equal(&original, &changed) && !frozen_message_equal(&original, &changed));
    check(message_equal_with(&original, &changed, json_equal, json_equal, MessageEquality::model));
}
void typed_owner_equality_and_projection_reuse() {
    using namespace submission_detail;
    ir::Message original;
    original.message_id = "context";
    original.parts.emplace_back(ir::Text{"visible context"});
    original.semantic_kind = "pal_prompt_context";
    original.metadata = {{"pal_authored", true},
                         {"context_key", "local"},
                         {"source_revision", 1},
                         {"remaining", ir::Json::array({"first"})}};
    auto sealed = ir::NativeValues::seal_messages({original});
    check(std::holds_alternative<ir::MessageBatch>(sealed));
    original = std::get<ir::MessageBatch>(std::move(sealed))->front();
    auto changed = original;
    for (auto& field : changed.owner.context.fields)
        if (field.field == ir::ContextField::source_revision)
            field.value = std::uint64_t{2};
    check(!message_equal(&original, &changed) && !frozen_message_equal(&original, &changed));
    check(message_equal_with(&original, &changed, json_equal, json_equal, MessageEquality::model));

    auto row = [](ir::Message value, std::uint64_t revision) {
        auto record = ir::Json::parse(
            turn("context-equality", "settled", revision, "ordinary request"), nullptr, false);
        record["messages"].push_back(std::get<ir::Json>(ir::encode_message(&value)));
        return record.dump();
    };
    TurnTable table;
    auto initial = table.prepare(TableChange::append, {{row(original, 0)}});
    check(initial.outcome && table.publish(initial.ticket));
    auto first = table.project_settled("context-equality", table.lookup("context-equality").token);
    check(first.outcome && std::ranges::find(first.ids, "context") != first.ids.end());
    auto const& detached = first.messages->back();
    check(detached.owner.context.fields.empty() && detached.owner.context_projection.has_value());
    auto updated = table.prepare(TableChange::replace, {{row(changed, 1)}});
    check(updated.outcome && table.publish(updated.ticket));
    auto reused = table.project_settled("context-equality", table.lookup("context-equality").token);
    check(reused.outcome && reused.messages == first.messages);

    // Changing a visibility-controlling identity must invalidate the
    // semantic projection despite an otherwise identical message body.
    for (auto& field : changed.owner.context.fields)
        if (field.field == ir::ContextField::key)
            field.value = std::string(
                "reference:memory.prompt.default:memory_current_summary:Conversation summary");
    check(!message_equal_with(&original, &changed, json_equal, json_equal, MessageEquality::model));
    auto hidden = table.prepare(TableChange::replace, {{row(changed, 2)}});
    check(hidden.outcome && table.publish(hidden.ticket));
    auto selected =
        table.project_settled("context-equality", table.lookup("context-equality").token);
    check(selected.outcome && selected.messages != first.messages &&
          std::ranges::find(selected.ids, "context") == selected.ids.end());

    ir::Message assistant;
    assistant.role = ir::Role::assistant;
    assistant.message_id = "receipt";
    assistant.parts.emplace_back(ir::Text{"same response"});
    assistant.owner.committed_items =
        ir::ProviderItemReceipts{{"one", ir::AssistantItemKind::message}};
    assistant.owner.protocol_adaptation = true;
    auto other = assistant;
    other.owner.committed_items = ir::ProviderItemReceipts{};
    check(!message_equal(&assistant, &other) && !frozen_message_equal(&assistant, &other));
    check(message_equal_with(&assistant, &other, json_equal, json_equal, MessageEquality::model));
    other = assistant;
    other.owner.protocol_adaptation = false;
    check(!message_equal(&assistant, &other) && !frozen_message_equal(&assistant, &other));
    check(message_equal_with(&assistant, &other, json_equal, json_equal, MessageEquality::model));
    assistant.controls.recovery_replay = ir::RecoveryReplay::malformed;
    assistant.owner.legacy_recovery_replay = false;
    other = assistant;
    other.owner.legacy_recovery_replay = ir::Json("legacy");
    check(!message_equal(&assistant, &other) && !frozen_message_equal(&assistant, &other));
    check(message_equal_with(&assistant, &other, json_equal, json_equal, MessageEquality::model));
}
void fixed_preamble_refuses_owner_annotations() {
    OwnerStamp stamp{};
    stamp.incarnation = "fixed-owner-context";
    auto epoch = fixed_epoch_id(stamp.incarnation, stamp.generation + 1);
    auto digest = std::get<std::string>(prompt_context::digest(epoch));
    ir::Message system;
    system.role = ir::Role::system;
    system.prompt_region = ir::Region::stable_system;
    system.message_id = "preamble:" + digest + ":system";
    system.parts.emplace_back(ir::Text{"stable policy"});
    auto make = [&](ir::Message message) {
        auto sealed = ir::NativeValues::seal_messages({std::move(message)});
        check(std::holds_alternative<ir::MessageBatch>(sealed));
        return FixedPreambleCommit{epoch, std::get<ir::MessageBatch>(std::move(sealed)),
                                   ir::Json::object()};
    };
    auto clean = make(system);
    check(bool(validate_fixed_preamble_commit(&stamp, &clean)));
    system.owner.context.fields.push_back({ir::ContextField::authored, true});
    auto annotated = make(system);
    check(validate_fixed_preamble_commit(&stamp, &annotated).code == TableCode::schema);
}
void continuity_anchor_contract() {
    for (bool eligible : {false, true}) {
        TurnTable table;
        auto payload = [](std::string id, std::string message, std::string body,
                          bool summary = false) {
            auto row = ir::Json::parse(turn(std::move(id), "settled"), nullptr, false);
            auto value = ir::Json::parse(fragment(std::move(message), std::move(body),
                                                  summary ? ir::Role::assistant : ir::Role::user),
                                         nullptr, false);
            if (summary)
                value["semantic_kind"] = "runtime_context_summary";
            row["messages"].push_back(std::move(value));
            return row.dump();
        };
        for (auto row : {payload("summary", "seed", "old summary", true),
                         payload("first", "one", "first"), payload("later", "two", "later")}) {
            auto item = table.prepare(TableChange::append, {{std::move(row)}});
            check(bool(item.outcome) && bool(table.publish(item.ticket)));
        }
        auto before = table.summary_identity();
        check(before.outcome && before.value.source_id == "seed");
        auto request = [&] {
            return ContinuityAnchorRequest{true,
                                           before.value.turn_id,
                                           before.value.source_id,
                                           {before.value.token},
                                           eligible
                                               ? std::vector<std::string>{"two", "transient", "one"}
                                               : std::vector<std::string>{"transient"},
                                           true};
        };
        auto original = table.read("summary", {before.value.token}).payload;
        auto prepared = table.prepare_continuity_anchor(request());
        check(prepared.mutation.outcome && prepared.mutation.ticket.value &&
              prepared.mutation.references.value);
        auto expected = eligible ? "one" : "continuity:seed";
        check(prepared.anchor == expected &&
              table.summary_identity().value.token == before.value.token);
        check(bool(table.abort(prepared.mutation.ticket)) &&
              table.read("summary", {before.value.token}).payload == original);
        // An intervening table publication cannot publish a detached candidate
        // against a changed observation.
        prepared = table.prepare_continuity_anchor(request());
        auto extra =
            table.prepare(TableChange::append, {{payload("extra", "extra-user", "later input")}});
        check(extra.outcome && table.publish(extra.ticket));
        check(table.publish(prepared.mutation.ticket).code == TableCode::stale);
        check(bool(table.abort(prepared.mutation.ticket)));
        check(table.summary_identity().value.token == before.value.token);
        prepared = table.prepare_continuity_anchor(request());
        check(prepared.mutation.outcome && table.publish(prepared.mutation.ticket));
        auto after = table.summary_identity();
        check(after.outcome && after.value.token == prepared.mutation.token.value &&
              after.value.source_id == before.value.source_id);
        auto stored =
            ir::Json::parse(table.read("summary", {after.value.token}).payload, nullptr, false);
        auto prior = ir::Json::parse(original, nullptr, false);
        check(stored["revision"] == 1 && stored["metadata"]["continuity_anchor"] == expected &&
              stored["messages"] == prior["messages"]);
        check(table.prepare_continuity_anchor(request()).mutation.outcome.code == TableCode::stale);
        auto repeated = request();
        repeated.expected = {after.value.token};
        repeated.visible = {"two"};
        auto unchanged = table.prepare_continuity_anchor(std::move(repeated));
        check(unchanged.mutation.outcome && !unchanged.mutation.ticket.value &&
              unchanged.mutation.token.value == after.value.token && unchanged.anchor == expected);
    }
}
void selected_seed_contract() {
    auto summary_row = [](std::uint64_t revision, std::string body) {
        auto row = ir::Json::parse(turn("seed-turn", "settled", revision), nullptr, false);
        row["messages"].push_back(
            ir::Json::parse(fragment("seed", std::move(body)), nullptr, false));
        row["messages"][0]["semantic_kind"] = "runtime_context_summary";
        return row.dump();
    };
    TurnTable table;
    auto pending = table.prepare(TableChange::append, {{summary_row(0, "original")}});
    check(bool(pending.outcome) && bool(table.publish(pending.ticket)));
    pending = table.prepare(TableChange::append, {{turn("later", "settled", 0, "later")}});
    check(bool(pending.outcome) && bool(table.publish(pending.ticket)));
    auto selected = table.select_history("");
    check(bool(selected.outcome));
    auto facts = table.selected_seed_facts(selected.token, ProjectionScope::ordinary);
    check(facts && facts->selected && !facts->duplicate && facts->head);
    auto project = [](auto const* seed) {
        return compact_continuity(seed, pal::native_v1::model::replay::window_schema);
    };
    auto query = [&](SubmissionPosition cut, std::optional<ProjectionHead> active = {}) {
        return table.project_selected_request_seed(
            {true, *facts, "seed", cut, std::move(active), false}, project);
    };
    check(query({0, 0}).wire.outcome.code == TableCode::unsupported);
    auto issued = query({2, 0});
    check(bool(issued.wire.outcome) &&
          issued.wire.ids == std::vector<std::string>{"continuity:seed"} && issued.raw);
    auto original = ir::encode_message(&issued.raw->front());
    check(std::holds_alternative<ir::Json>(original));
    auto other = table.select_history("other");
    check(bool(other.outcome) && other.token.value != selected.token.value);
    check(bool(query({2, 0}).wire.outcome));
    TurnTable foreign;
    check(foreign.project_selected_request_seed({true, *facts, "seed", {2, 0}, {}, false}, project)
              .wire.outcome.code == TableCode::invalid);
    ir::Message duplicate;
    duplicate.role = ir::Role::user;
    duplicate.message_id = "continuity:seed";
    duplicate.parts.emplace_back(ir::Text{"duplicate"});
    auto active =
        std::get<ir::MessageBatch>(ir::NativeValues::seal_messages({std::move(duplicate)}));
    check(query({2, 0}, ProjectionHead(active)).wire.outcome.code == TableCode::unsupported);
    pending = table.prepare(TableChange::replace, {{summary_row(1, "changed")}});
    check(bool(pending.outcome) && bool(table.publish(pending.ticket)));
    check(query({2, 0}).wire.outcome.code == TableCode::stale);
    auto retained = ir::encode_message(&issued.raw->front());
    check(std::holds_alternative<ir::Json>(retained) &&
          std::get<ir::Json>(retained) == std::get<ir::Json>(original));
}
void summary_index_publication_contract() {
    auto summary_turn = [](std::string id, std::string source, std::string body,
                           std::uint64_t revision = 0) {
        auto row = ir::Json::parse(turn(std::move(id), "settled", revision), nullptr, false);
        ir::Message message;
        message.role = ir::Role::assistant;
        message.semantic_kind = "runtime_context_summary";
        message.message_id = std::move(source);
        message.parts.emplace_back(ir::Text{std::move(body)});
        row["messages"].push_back(std::get<ir::Json>(ir::encode_message(&message)));
        return row.dump();
    };
    TurnTable table;
    auto first = summary_turn("summary-a", "a", "first");
    auto second = summary_turn("summary-b", "b", "second");
    auto pending = table.prepare(TableChange::append, {{first}});
    check(bool(pending.outcome) && table.summary_identity().value.source_id.empty());
    check(bool(table.abort(pending.ticket)) && table.summary_identity().value.turn_id.empty());
    pending = table.prepare(TableChange::append, {{first}});
    check(bool(pending.outcome) && bool(table.publish(pending.ticket)));
    auto selected = table.summary_identity();
    check(bool(selected.outcome) && selected.value.turn_id == "summary-a" &&
          selected.value.source_id == "a");
    auto display = table.read_summary("summary-a", "a", {selected.value.token});
    check(bool(display.outcome) && display.rendered == "first" &&
          display.standalone == "<conversation_summary>\nfirst\n</conversation_summary>\n\n" &&
          display.metadata == "{}");

    pending = table.prepare(TableChange::append, {{second}});
    check(bool(pending.outcome) && bool(table.publish(pending.ticket)));
    check(table.summary_identity().value.token == selected.value.token);
    auto changed = summary_turn("summary-a", "a2", "new", 1);
    pending = table.prepare(TableChange::replace, {{changed}});
    check(bool(pending.outcome) && table.summary_identity().value.source_id == "a");
    check(bool(table.publish(pending.ticket)) && table.summary_identity().value.source_id == "a2");
    check(table.summary_identity().value.token != selected.value.token);
    check(table.read_summary("summary-a", "a", {selected.value.token}).outcome.code ==
          TableCode::stale);

    pending =
        table.prepare(TableChange::replace, {{turn("summary-a", "settled", 2, "not summary")}});
    check(bool(pending.outcome) && bool(table.publish(pending.ticket)));
    check(table.summary_identity().value.turn_id == "summary-a" &&
          table.summary_identity().value.source_id.empty());
    pending = table.prepare(TableChange::append, {{summary_turn("summary-c", "c", "third")}});
    check(bool(pending.outcome) && bool(table.publish(pending.ticket)) &&
          table.summary_identity().value.source_id == "c");
    pending = table.prepare(TableChange::replace_all, {{second, first}});
    check(bool(pending.outcome) && table.summary_identity().value.source_id == "c");
    check(bool(table.publish(pending.ticket)) && table.summary_identity().value.source_id == "b");
    pending = table.prepare(TableChange::replace_all, {});
    check(bool(pending.outcome) && bool(table.publish(pending.ticket)) &&
          table.summary_identity().value.turn_id.empty());

    TurnTable cold;
    auto restored = cold.prepare_cold_records({{second, first}}, "");
    check(bool(restored.outcome) && restored.summary_turn == "summary-b" &&
          cold.summary_identity().value.turn_id.empty());
    check(restored.summary && restored.summary->source_id == "b" &&
          restored.summary->rendered == "second");

    check(bool(cold.publish(restored.ticket)) && cold.summary_identity().value.source_id == "b");
}
void restored_stamp_contract() {
    TurnTable table;
    auto original = turn("settled", "settled", 2, "text");
    auto prepared = table.prepare(TableChange::append, {{original}});
    check(bool(prepared.outcome) && bool(table.publish(prepared.ticket)));
    auto keys = table.index().keys;
    OwnerStamp stamp{"incarnation", "cut", 1, 0, 5, 7};
    auto unchanged = table.prepare_restored_stamp({{original}}, stamp);
    check(bool(unchanged.outcome) && unchanged.stamp == stamp);
    ir::Json root = {
        {"incarnation", "incarnation"},
        {"left_generation", 7},
        {"cut", {{"turn_count", 1}, {"intra_messages", 0}, {"revision", 5}, {"cut_id", "cut"}}}};
    auto imported = table.prepare_restored_root({{original}}, root.dump());
    check(bool(imported.outcome) && imported.stamp == stamp);
    root["cut"]["revision"] = true;
    auto invalid = table.prepare_restored_root({{original}}, root.dump());
    check(invalid.outcome.code == TableCode::schema && !invalid.stamp);

    auto old = turn("settled", "settled", 2, "older");
    auto changed = table.prepare_restored_stamp({{old}}, stamp);
    check(bool(changed.outcome) && changed.stamp && changed.stamp->revision == 6 &&
          changed.stamp->generation == 8 && changed.stamp->whole == 1 &&
          changed.stamp->intra == 0 && changed.stamp->cut_id.starts_with("recovery-"));
    auto wrong = table.prepare_restored_stamp({{turn("different", "settled", 2, "text")}}, stamp);
    check(wrong.outcome.code == TableCode::schema && !wrong.stamp);
    stamp.generation = std::numeric_limits<std::uint64_t>::max();
    auto exhausted = table.prepare_restored_stamp({{old}}, stamp);
    check(exhausted.outcome.code == TableCode::exhausted && !exhausted.stamp);
    check(table.index().keys == keys);

    TurnTable detached;
    auto tail = turn("right", "settled", 2, "tail");
    auto rejected = detached.prepare_cold_snapshot({{original, tail}}, "", root.dump());
    check(rejected.records.outcome.code == TableCode::schema && !rejected.records.ticket.value &&
          !rejected.stamp);
    check(detached.index().keys.empty());
    root["cut"]["revision"] = 5;
    auto joined = detached.prepare_cold_snapshot({{original, tail}}, "", root.dump());
    check(bool(joined.records.outcome) && joined.stamp && joined.stamp->whole == 1 &&
          joined.stamp->cut_id == "cut");
    check(detached.index().keys.empty());
    check(bool(detached.publish(joined.records.ticket)) && detached.index().keys.size() == 2);
}
#ifdef PAL_NATIVE_CHECKPOINT_GRAPH_TEST
void checkpoint_owner_graph() {
    namespace storage = pal::native_v1::persistence;
    namespace manifest = storage::manifest;
    namespace ledger = storage::memory_metadata;
    // Private fixture only. The real journal, manifest, History and Memory
    // implementations must compose without Portal or a Python interpreter.
    std::error_code error;
    auto path = std::filesystem::temp_directory_path(error) / "pal-cold-graph-XXXXXX";
    check(!error);
    auto directory = path.string();
    check(::mkdtemp(directory.data()) != nullptr);
    auto descriptors = manifest::Query{
        "pal:resident", {{"memory", "6", {"6"}, 100}}, manifest::Mode::compile, {}, {}};
    manifest::Owner manifest_owner(1);
    auto compiled = manifest_owner.query(descriptors);
    check(compiled.code == manifest::Code::ok);
    auto records = storage::Json::array(
        {storage::Json::parse(turn("left", "settled", 2, "saved"), nullptr, false),
         storage::Json::parse(turn("right", "settled", 3, "tail"), nullptr, false)});
    auto root = storage::Json{
        {"incarnation", "fixture"},
        {"left_generation", 7},
        {"cut", {{"turn_count", 1}, {"intra_messages", 0}, {"revision", 5}, {"cut_id", "cut"}}}};
    auto memory = storage::Json{{"l1_turns", records},
                                {"history_root", root},
                                {"context_epoch", 8},
                                {"background_handoff_ids", storage::Json::array({"background"})}};
    storage::Json snapshot = {
        {"schema_version", "1"},
        {"logical_coroutine_id", "pal:resident"},
        {"workflow_id", "resident"},
        {"stage_key", "snapshot"},
        {"sequence", 1},
        {"producer_fencing_token", 1},
        {"runtime_spec_hash", compiled.digest},
        {"modules", {{"memory", {{"schema_version", "6"}, {"payload", memory}}}}}};
    // A valid record, a semantically invalid cut, and a malformed owner ledger
    // all have authenticated journal receipts. Only the first may prepare.
    storage::Hash key{};
    key[0] = 123;
    storage::Journal writer(directory, storage::Key(key), false);
    for (unsigned sequence = 1; sequence <= 3; ++sequence) {
        auto candidate = snapshot;
        candidate["sequence"] = sequence;
        auto& payload = candidate["modules"]["memory"]["payload"];
        if (sequence == 2)
            payload["history_root"]["cut"]["revision"] = true;
        if (sequence == 3)
            payload["context_epoch"] = -1;
        auto encoded = storage::encode_value(std::move(candidate));
        check(encoded.failure.ok());
        auto saved = writer.save({std::move(encoded.value)}, false);
        check(saved.failure.ok() && saved.sequence == sequence);
        storage::Journal reader(directory, storage::Key(key), true);
        auto journal = reader.read();
        reader.close();
        check(journal.failure.ok() && journal.sequence == sequence);
        auto composed =
            pal::native_v1::bootstrap::prepare_cold_restore(journal, {descriptors, {}, ""});
        using BootstrapCode = pal::native_v1::bootstrap::ColdRestoreCode;
        if (sequence == 1) {
            check(composed.code == BootstrapCode::prepared && composed.sequence == 1 &&
                  composed.memory);
            check(composed.memory->cut->read().stamp == OwnerStamp{"fixture", "cut", 1, 0, 5, 7});
            check(composed.memory->metadata->read().context_epoch == 8);
            check(composed.memory->references.count == 2 &&
                  composed.memory->references.references.empty());
        } else if (sequence == 2) {
            check(composed.code == BootstrapCode::history &&
                  composed.history_failure.code == TableCode::schema && !composed.memory);
        } else {
            check(composed.code == BootstrapCode::memory_metadata &&
                  composed.metadata_failure == ledger::Code::invalid_epoch && !composed.memory);
        }
        auto admitted =
            manifest_owner.admit_recovery({descriptors, journal.sequence, journal.runtime_spec_hash,
                                           std::move(journal.snapshot), true});
        check(admitted.code == manifest::RecoveryCode::ok && !admitted.upgraded &&
              admitted.history_count == 2);
        auto shell = storage::decode_value<ir::Json>(std::move(admitted.snapshot));
        check(shell.failure.ok());
        auto& restored = shell.value["modules"]["memory"]["payload"];
        check(restored.is_object() && restored.empty() && !admitted.history_root.empty());
        auto root_value = storage::decode_value<ir::Json>(admitted.history_root);
        check(root_value.failure.ok());
        ledger::Owner metadata;
        auto meta = metadata.restore(
            {std::move(admitted.memory_metadata), ledger::Projection::detached_retired});
        TurnTable table;
        if (sequence == 3) {
            check(meta.code == ledger::Code::invalid_epoch && metadata.read().context_epoch == 0 &&
                  table.index().keys.empty());
            continue;
        }
        auto state = metadata.read();
        check(meta.code == ledger::Code::ok && state.context_epoch == 8 &&
              state.background_ids == std::vector<std::string>{"background"});
        auto refs = read_packed_recovery_references(admitted.history);
        check(bool(refs.outcome) && refs.count == 2 && refs.references.empty() && !refs.legacy);
        auto prepared =
            prepare_detached_checkpoint_packed(&table, admitted.history, "", admitted.history_root);
        check(table.index().keys.empty());
        if (sequence == 2) {
            check(prepared.records.outcome.code == TableCode::schema &&
                  !prepared.records.ticket.value && !prepared.stamp);
            continue;
        }
        check(bool(prepared.records.outcome) &&
              prepared.stamp == OwnerStamp{"fixture", "cut", 1, 0, 5, 7});
        // The old Portal text adapter produces exactly the same private candidate.
        TurnTable legacy;
        auto old = legacy.prepare_cold_snapshot(
            {{turn("left", "settled", 2, "saved"), turn("right", "settled", 3, "tail")}}, "",
            root_value.value.dump());
        check(bool(old.records.outcome) && old.stamp == prepared.stamp &&
              old.records.tokens == prepared.records.tokens);
        TurnTable packed;
        auto whole = prepare_packed_checkpoint(
            &packed,
            ir::Json::to_msgpack(ir::Json::array(
                {ir::Json::from_msgpack(admitted.history, true, false), root_value.value})),
            "");
        check(bool(whole.records.outcome) && whole.stamp == prepared.stamp);
        check(bool(packed.abort(whole.records.ticket)) && packed.index().keys.empty());
        auto malformed = prepare_detached_checkpoint_packed(&packed, {0xc1}, "", {0xc1});
        check(malformed.records.outcome.code == TableCode::syntax);
        check(bool(table.publish(prepared.records.ticket)) &&
              bool(legacy.publish(old.records.ticket)));
        check(table.index().keys == legacy.index().keys && table.index().keys.size() == 2);
        check(composed.memory->records->index().keys == table.index().keys);
        check(composed.memory->records
                  ->read_base("left", composed.memory->records->lookup("left").token)
                  .payload == table.read_base("left", table.lookup("left").token).payload);
        check(table.read_base("left", table.lookup("left").token).payload ==
              legacy.read_base("left", legacy.lookup("left").token).payload);
        check(
            prepare_detached_checkpoint_packed(&table, admitted.history, "", admitted.history_root)
                .records.outcome.code == TableCode::invalid);
    }
    // Additional real journal receipts exercise the complete owner graph,
    // including the explicit legacy no-cut migration and owner facts that
    // must not be treated as permission or silently discarded.
    for (unsigned sequence = 4; sequence <= 7; ++sequence) {
        auto candidate = snapshot;
        candidate["sequence"] = sequence;
        auto& payload = candidate["modules"]["memory"]["payload"];
        if (sequence == 4)
            payload.erase("history_root");
        if (sequence == 5 || sequence == 6) {
            payload["l1_turns"][0]["messages"][0]["metadata"]["result_snapshots"] =
                storage::Json::array(
                    {{{"snapshot_id", "private-ref"},
                      {"path", "not-opened-by-restore"},
                      {"digest", "private-digest"},
                      {"size_bytes", sequence == 5 ? storage::Json(7u) : storage::Json("7")},
                      {"origin_call_id", "call"},
                      {"coverage", "unknown"}}});
        }
        if (sequence == 7) {
            ir::Message message;
            message.role = ir::Role::assistant;
            message.message_id = "replay-check";
            message.parts.emplace_back(ir::Text{"stored body"});
            message.replay =
                ir::Replay{{"fixture-shape"}, "local", "model", ir::Json::object(), {}};
            payload["l1_turns"][0]["messages"][0] =
                std::get<ir::Json>(ir::encode_message(&message));
        }
        auto encoded = storage::encode_value(std::move(candidate));
        check(encoded.failure.ok());
        auto saved = writer.save({std::move(encoded.value)}, false);
        check(saved.failure.ok() && saved.sequence == sequence);
        storage::Journal reader(directory, storage::Key(key), true);
        auto journal = reader.read();
        reader.close();
        check(journal.failure.ok() && journal.sequence == sequence);
        using BootstrapCode = pal::native_v1::bootstrap::ColdRestoreCode;
        auto composed =
            pal::native_v1::bootstrap::prepare_cold_restore(journal, {descriptors, {}, ""});
        if (sequence == 4) {
            check(composed.code == BootstrapCode::prepared && composed.memory);
            auto cut = composed.memory->cut->read();
            check(cut.status == Status::ok && cut.stamp && cut.stamp->whole == 2 &&
                  cut.stamp->intra == 0 && cut.stamp->revision == 1 && cut.stamp->generation == 0 &&
                  cut.stamp->incarnation.starts_with("inc-"));
        } else if (sequence == 5) {
            check(composed.code == BootstrapCode::prepared && composed.memory);
            auto const& refs = composed.memory->references.references;
            check(refs.size() == 1 && refs.front().snapshot_id == "private-ref" &&
                  refs.front().size_bytes == 7);
        } else if (sequence == 6) {
            check(composed.code == BootstrapCode::legacy_reference && !composed.memory &&
                  composed.module_shell.empty());
        } else {
            check(composed.code == BootstrapCode::replay_identity && !composed.memory &&
                  composed.module_shell.empty());
            auto accepted = pal::native_v1::bootstrap::prepare_cold_restore(
                std::move(journal), {descriptors, {"fixture-shape"}, ""});
            check(accepted.code == BootstrapCode::prepared && accepted.memory);
        }
    }
    writer.close();
    std::filesystem::remove_all(directory, error);
    check(!error);
}
#endif
void checkpoint_streaming_parity() {
    CheckpointCursor cursor{7, {{"turn", 1}}};
    CheckpointCursor prior{7, {{"previous", 2}}};
    for (auto count : {0u, 1u, 15u, 16u, 65535u, 65536u}) {
        auto rows = ir::Json::array();
        rows.get_ref<ir::Json::array_t&>().resize(count);
        auto expected = ir::Json::to_msgpack(checkpoint_payload(&cursor, &prior, rows));
        CheckpointBufferSink exact(expected.size());
        check(exact.begin(&cursor, &prior, count));
        for (auto const& row : rows)
            check(exact.append(&row));
        check(exact.size() == expected.size() && exact.finish() == expected);
        CheckpointBufferSink short_buffer(expected.size() - 1);
        auto ok = short_buffer.begin(&cursor, &prior, count);
        for (auto const& row : rows) {
            if (!ok)
                break;
            ok = short_buffer.append(&row);
        }
        check(!ok && short_buffer.exceeded() && short_buffer.size() < expected.size());
    }
    // Header's direct string/integer codecs cover each size class, with
    // embedded NUL/non-ASCII bytes and the greatest unsigned token.
    CheckpointCursor wide{std::numeric_limits<std::uint64_t>::max(), {}};
    for (auto size : {0u, 1u, 31u, 32u, 255u, 256u, 65535u, 65536u})
        for (auto token : {std::uint64_t{0}, std::uint64_t{127}, std::uint64_t{128},
                           std::uint64_t{255}, std::uint64_t{256}, std::uint64_t{65535},
                           std::uint64_t{65536}, std::uint64_t{0xffffffff},
                           std::uint64_t{0x100000000}, std::numeric_limits<std::uint64_t>::max()}) {
            std::string name(size, 'x');
            if (size >= 4)
                name.replace(0, 4, std::string("中\0", 4));
            wide.keys.push_back({std::move(name), token});
        }
    auto expected_header =
        ir::Json::to_msgpack(checkpoint_payload(&wide, &wide, ir::Json::array()));
    CheckpointBufferSink wide_header(expected_header.size());
    check(wide_header.begin(&wide, &wide, 0));
    check(wide_header.finish() == expected_header);
    CheckpointCursor foreign{wide.table - 1, wide.keys};
    auto expected_foreign =
        ir::Json::to_msgpack(checkpoint_payload(&wide, &foreign, ir::Json::array()));
    CheckpointBufferSink foreign_header(expected_foreign.size());
    check(foreign_header.begin(&wide, &foreign, 0));
    check(foreign_header.finish() == expected_foreign);
    // Independent legacy whole-DOM oracle, with exact changed-row ordering.
    TurnTable table;
    auto oracle = [&](CheckpointCursor base) {
        auto capture = table.checkpoint(base);
        check(bool(capture.outcome));
        auto rows = ir::Json::array();
        for (auto const& key : capture.cursor.keys) {
            if (base.table == capture.cursor.table &&
                std::ranges::find(base.keys, key) != base.keys.end())
                continue;
            auto record = table.read(key.id, {key.token});
            check(bool(record.outcome));
            rows.push_back(ir::Json::parse(record.payload, nullptr, false));
        }
        check(capture.payload ==
              ir::Json::to_msgpack(checkpoint_payload(&capture.cursor, &base, std::move(rows))));
        return capture.cursor;
    };
    auto base = oracle({});
    TurnInputs inputs;
    for (unsigned i = 0; i < 20; ++i)
        inputs.payloads.push_back(
            turn("stream-" + std::to_string(i), "settled", i, "中文 testing"));
    auto initial = table.prepare(TableChange::replace_all, std::move(inputs));
    check(bool(initial.outcome) && bool(table.publish(initial.ticket)));
    base = oracle(base);
    check(oracle(base).keys == base.keys);
    auto changed =
        table.prepare(TableChange::replace, {{turn("stream-5", "settled", 6, "new content")}});
    check(bool(changed.outcome) && bool(table.publish(changed.ticket)));
    auto delta = oracle(base);
    auto appended = table.prepare(TableChange::append, {{turn("new", "active", 0, "tail")}});
    check(bool(appended.outcome) && bool(table.publish(appended.ticket)));
    delta = oracle(delta);
    check(bool(table.stream_assistant("new", fragment("draft", "active draft")).outcome));
    oracle(delta);
    auto removed =
        table.prepare(TableChange::replace_all, {{turn("stream-6", "settled", 6, "retained")}});
    check(bool(removed.outcome) && bool(table.publish(removed.ticket)));
    oracle(delta);
    base.table += 1;
    oracle(base);
}
void reset_recovery_proof_parity() {
    auto value = ir::Json{{"unicode", "中文"},
                          {"numbers", {-33, -32, 127, 128, 65536, 1.5, 1e100}},
                          {"null", nullptr}};
    auto bytes = ir::Json::to_msgpack(value).size();
    check(checkpoint_packed_size(&value, bytes) == bytes);
    check(checkpoint_packed_size(&value, std::numeric_limits<std::size_t>::max()) == bytes);
    check(!checkpoint_packed_size(&value, bytes - 1));
    for (auto count : {15u, 16u, 65535u, 65536u}) {
        auto array = ir::Json::array();
        array.get_ref<ir::Json::array_t&>().resize(count);
        auto expected = count + (count <= 15 ? 1 : count <= 65535 ? 3 : 5);
        check(checkpoint_packed_size(&array, expected) == expected);
    }
    for (auto count : {0u, 1u, 15u, 16u, 257u}) {
        TurnTable table;
        TurnInputs input;
        for (unsigned i = 0; i < count; ++i)
            input.payloads.push_back(
                turn("pin-" + std::to_string(i), "settled", i, "immutable recovery"));
        auto installed = table.prepare(TableChange::replace_all, std::move(input));
        check(bool(installed.outcome) && bool(table.publish(installed.ticket)));
        auto expected = table.checkpoint({});
        auto proof = table.capture_reset_recovery();
        check(bool(proof.outcome) && proof.turns.size() == count &&
              proof.packed_size == expected.payload.size());
        auto bad = proof;
        bad.packed_size = max_checkpoint_capture_bytes + 1;
        check(read_reset_recovery({std::move(bad)}).outcome.code == TableCode::invalid);
        if (count) {
            bad = proof;
            bad.turns.pop_back();
            check(read_reset_recovery({std::move(bad)}).outcome.code == TableCode::invalid);
        }
        auto cleared = table.prepare(TableChange::replace_all, {});
        check(bool(cleared.outcome) && bool(table.publish(cleared.ticket)));
        auto restored = read_reset_recovery({std::move(proof)});
        check(bool(restored.outcome) && restored.cursor.table == expected.cursor.table &&
              restored.cursor.keys == expected.cursor.keys &&
              restored.payload == expected.payload && restored.references == expected.references);
    }
    TurnTable streaming;
    auto opening = streaming.prepare(TableChange::append, {{turn("active", "active", 0, "input")}});
    check(bool(opening.outcome) && bool(streaming.publish(opening.ticket)));
    check(bool(streaming.stream_assistant("active", fragment("draft", "original draft")).outcome));
    auto expected = streaming.checkpoint({});
    auto proof = streaming.capture_reset_recovery();
    check(bool(proof.outcome) && proof.packed_size == expected.payload.size());
    check(bool(streaming.stream_assistant("active", fragment("draft", "changed draft")).outcome));
    auto restored = read_reset_recovery({std::move(proof)});
    check(bool(restored.outcome) && restored.payload == expected.payload &&
          restored.references == expected.references);
}
void exact_control_projection() {
    TurnTable table;
    auto record = [](std::string id, std::vector<ir::Message> messages) {
        auto out = ir::Json::parse(turn(std::move(id), "settled"), nullptr, false);
        for (auto& message : messages)
            out["messages"].push_back(std::get<ir::Json>(ir::encode_message(&message)));
        return out.dump();
    };
    auto project = [](auto const* seed) {
        return compact_continuity(seed, pal::native_v1::model::replay::window_schema);
    };
    ir::Message seed;
    seed.role = ir::Role::assistant;
    seed.message_id = "summary";
    seed.semantic_kind = "runtime_context_summary";
    seed.parts.emplace_back(ir::Text{"old summary"});
    ir::Message user;
    user.role = ir::Role::user;
    user.message_id = "user";
    user.parts.emplace_back(ir::Text{"question"});
    ir::Message scoped;
    scoped.role = ir::Role::developer;
    scoped.message_id = "scope";
    scoped.instruction_scope = ir::Scope::next_user_message;
    scoped.parts.emplace_back(ir::Text{"scoped instruction"});
    auto initial = table.prepare(TableChange::replace_all,
                                 {{record("summary", {seed}), record("ordinary", {user})}});
    check(initial.outcome && table.publish(initial.ticket));
    auto selected = table.select_history("", ProjectionScope::preserve);
    check(bool(selected.outcome));
    auto anchored = table.control_projection(selected.token, {0, 0}, project);
    check(anchored.outcome && anchored.adjustment && !anchored.seed &&
          !anchored.adjustment->inserted);
    check(anchored.adjustment->batch_index == 1 && anchored.adjustment->absolute_offset == 0);
    check(anchored.adjustment->series.local(0) == selected.series.local(0));
    check(anchored.adjustment->series.local(1) != selected.series.local(1));
    check(anchored.adjustment->raw->front().message_id == "user" &&
          anchored.adjustment->raw->front().parts.size() == 2);
    auto anchored_again = table.control_projection(selected.token, {0, 0}, project);
    check(anchored_again.adjustment &&
          anchored_again.adjustment->series == anchored.adjustment->series);
    auto retired_adjustment = anchored.adjustment->raw.identity();
    anchored = {};
    anchored_again = {};
    check(!retired_adjustment.expired());
    auto first = table.control_projection(selected.token, {1, 0}, project);
    check(first.outcome && first.seed && first.seed->raw &&
          first.seed->wire.ids == std::vector<std::string>{"continuity:summary"});
    auto warm = table.control_projection(selected.token, {1, 0}, project);
    check(warm.outcome && warm.seed && warm.seed->raw == first.seed->raw &&
          warm.seed->wire.messages == first.seed->wire.messages);
    auto active = table.prepare(TableChange::append, {{turn("active")}});
    check(active.outcome && table.publish(active.ticket));
    check(table.control_projection(selected.token, {1, 0}, project).outcome.code ==
          TableCode::unsupported);
    auto scoped_only =
        table.prepare(TableChange::replace_all, {{record("scoped", {scoped, user})}});
    check(scoped_only.outcome && table.publish(scoped_only.ticket));
    check(retired_adjustment.expired());
    check(table.control_projection(selected.token, {0, 0}, project).outcome.code ==
          TableCode::stale);
    auto ordinary = table.select_history("");
    check(table.control_selection(ordinary.token).outcome.code == TableCode::unsupported);
    selected = table.select_history("", ProjectionScope::preserve);
    check(selected.outcome &&
          selected.records[0].projection.ids == std::vector<std::string>({"scope", "user"}));
    auto preserved = table.control_projection(selected.token, {}, project);
    check(preserved.outcome && !preserved.seed);
    ir::Message assistant;
    assistant.role = ir::Role::assistant;
    assistant.message_id = "assistant";
    assistant.parts.emplace_back(ir::Text{"answer"});
    auto header_history =
        table.prepare(TableChange::replace_all,
                      {{record("summary", {seed}), record("header", {scoped, assistant})}});
    check(header_history.outcome && table.publish(header_history.ticket));
    selected = table.select_history("", ProjectionScope::preserve);
    auto inserted = table.control_projection(selected.token, {}, project);
    check(inserted.outcome && inserted.adjustment && inserted.adjustment->inserted &&
          inserted.adjustment->absolute_offset == 1);
    check(inserted.adjustment->batch.ids ==
          std::vector<std::string>({"scope", "continuity:summary", "assistant"}));
    user.message_id = "continuity:summary";
    auto duplicate = table.prepare(TableChange::replace_all,
                                   {{record("summary", {seed}), record("duplicate", {user})}});
    check(duplicate.outcome && table.publish(duplicate.ticket));
    selected = table.select_history("", ProjectionScope::preserve);
    check(table.control_projection(selected.token, {1, 0}, project).outcome.code ==
          TableCode::unsupported);
}
#ifdef PAL_NATIVE_CHECKPOINT_GRAPH_TEST
void conversation_stamps_owned() {
    TurnTable table;
    auto tracked = ir::Json::parse(turn("tracked", "active", 0, "input"), nullptr, false);
    tracked["metadata"]["conversation_tracking"] = true;
    auto initial = table.prepare(TableChange::replace_all,
                                 {{tracked.dump(), turn("untracked", "active", 0, "input")}});
    check(bool(initial.outcome) && bool(table.publish(initial.ticket)));
    auto plain = table.conversation_stamp("untracked", "a", std::string("ignored"));
    check(bool(plain.outcome) && !plain.payload);
    auto initial_stamp = table.conversation_stamp("tracked", "a", std::string("first"));
    check(bool(initial_stamp.outcome) &&
          initial_stamp.payload == ir::ConversationAnnotation{std::string("first")});
    auto first =
        table.stream_delta<true>("tracked", "a", {1}, delta_pin(ir::Text{"one"}), "different");
    check(bool(first.outcome));
    auto second = table.stream_delta<true>("tracked", "a", {2}, delta_pin(ir::Text{"two"}), {});
    check(bool(second.outcome));
    auto round = table.read("tracked", second.token);
    check(bool(round.outcome));
    auto payload = ir::Json::parse(round.payload, nullptr, false);
    check(payload["messages"].back()["metadata"]["conversation_timestamp"] == "first");
    check(table.conversation_stamp("tracked", "a", std::string("new")).payload ==
          ir::ConversationAnnotation{std::string("first")});
    auto clock = table.conversation_stamp("tracked", "clock", {});
    check(bool(clock.outcome) && clock.payload &&
          std::get<std::string>(*clock.payload).ends_with("+00:00"));
    bool refused = false;
    std::thread foreign([&] {
        refused = table.conversation_stamp("tracked", "x", std::string("none")).outcome.code ==
                  TableCode::wrong_owner;
    });
    foreign.join();
    check(refused);
    auto reset = table.prepare(TableChange::replace_all, {});
    check(bool(reset.outcome) && bool(table.publish(reset.ticket)));
    auto reopened = table.prepare(TableChange::append, {{tracked.dump()}});
    check(bool(reopened.outcome) && bool(table.publish(reopened.ticket)));
    check(table.conversation_stamp("tracked", "a", std::string("after-reset")).payload ==
          ir::ConversationAnnotation{std::string("after-reset")});
}
#endif

int main(int argc, char** argv) {
    warm_coverage_contract();
    if (argc == 2 && std::string_view(argv[1]) == "--warm-coverage")
        return 0;
    selected_seed_contract();
    if (argc == 2 && std::string_view(argv[1]) == "--selected-seed")
        return 0;
    continuity_anchor_contract();
    if (argc == 2 && std::string_view(argv[1]) == "--continuity-anchor")
        return 0;
#ifdef PAL_NATIVE_CHECKPOINT_GRAPH_TEST
    conversation_stamps_owned();
#endif
    exact_control_projection();
#ifdef PAL_NATIVE_CHECKPOINT_GRAPH_TEST
    if (argc == 2 && std::string_view(argv[1]) == "--checkpoint-graph") {
        checkpoint_owner_graph();
        return 0;
    }
#endif
    summary_owner_equality();
    prompt_provenance_owner_equality();
    typed_owner_equality_and_projection_reuse();
    fixed_preamble_refuses_owner_annotations();
    summary_index_publication_contract();
    checkpoint_streaming_parity();
    reset_recovery_proof_parity();
    restored_stamp_contract();
    if (argc == 2 && std::string_view(argv[1]) == "--diagnostic-right") {
        diagnostic_right_contract();
        return 0;
    }
    pinned_history_range_contract();
    if (argc == 2 && std::string_view(argv[1]) == "--pinned-range")
        return 0;
    message_series_contract();
    if (argc == 3 && std::string_view(argv[1]) == "--repair-root") {
        shape_repair_contract(argv[2]);
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--benchmark-deltas") {
        delta_benchmark();
        return 0;
    }
    delta_round_parity();
    typed_tool_result_fields();
    tool_result_publication();
    frozen_span_contract();
    diagnostic_right_contract();
    compact_install_contract();
    semantic_checkpoint_contract();
    tool_context_pin_publication();
    context_publication_and_active_facts();
    frozen_preamble_batches();
    opening_publication();
    effort_opening_publication();
    interjection_publication();
    prompt_text_digest();
    typed_checklist_history_details();
    prompt_plan_publication();
    turn_conversation_import_export();
    record_actions();

    TurnTable table;
    auto a = table.prepare(TableChange::append, {{turn("L", "settled", 0, "original")}});
    check(bool(a.outcome) && a.tokens.size() == 1);
    check(table.index().keys.empty());
    check(table.publish(a.ticket).code == TableCode::ok);
    check(table.publish(a.ticket).code == TableCode::wrong_ticket);
    auto key = table.lookup("L");
    check(key.outcome.code == TableCode::ok && key.token.value == a.tokens[0]);
    check(table.read("L", key.token).payload == turn("L", "settled", 0, "original"));
    auto sealed = std::get<MessageSeries>(table.read_messages("L", key.token));
    check(bool(sealed) && sealed == std::get<MessageSeries>(table.read_messages("L", key.token)));
    SubmissionFence fence{"inc", "cut", 0, {0, 0}};
    auto submission = table.prepare_submission(fence, {{"m"}});
    check(bool(submission.outcome) && submission.pin.value->target == SubmissionPosition{1, 0});
    check(submission.pin.value->count == 1);
    check(table.validate_submission(submission.pin, fence, {1, 0}, {{"m"}}).seen);
    check(!table.validate_submission(submission.pin, fence, {1, 0}, {}).seen);
    check(!table.validate_submission(submission.pin, fence, {0, 1}, {{"m"}}).seen);
    auto selection = table.select_history("");
    auto control = table.control_selection(selection.token);
    check(bool(control.outcome) && control.handoff && !control.unbound_opaque);
    check(bool(selection.outcome) && selection.token.value && !selection.unchanged &&
          selection.records.size() == 1);
    auto warm = table.cached_selection("", selection.token);
    check(warm && bool(warm->outcome) && warm->unchanged && warm->records.empty());
    check(!table.cached_selection("different", selection.token));
    auto raw = selection.records[0].raw;
    check(raw.value && encode_turn(&*raw.value).payload == turn("L", "settled", 0, "original"));
    auto dup = table.prepare(TableChange::append, {{turn("L")}});
    check(dup.outcome.code == TableCode::duplicate);
    auto invalid = table.prepare(TableChange::replace_all, {{turn("X"), "bad json"}});
    check(invalid.outcome.code == TableCode::syntax && table.index().keys.size() == 1);
    auto old = table.prepare(TableChange::replace_all, {{turn("new", "settled")}});
    auto reentrant = table.prepare(TableChange::append, {{turn("R")}});
    check(bool(old.outcome) && bool(reentrant.outcome));
    check(table.publish(reentrant.ticket).code == TableCode::ok);
    check(table.cached_selection("", selection.token)->unchanged);
    check(table.control_selection(selection.token).outcome.code == TableCode::unsupported);
    check(table.publish(old.ticket).code == TableCode::stale);
    check(table.abort(old.ticket).code == TableCode::ok);
    check(table.abort(old.ticket).code == TableCode::wrong_ticket);
    check(table.index().keys.size() == 2);
    auto new_l = table.prepare(TableChange::replace, {{turn("L", "settled", 1)}});
    check(bool(new_l.outcome) && bool(table.publish(new_l.ticket)));
    check(!table.cached_selection("", selection.token));
    check(table.control_selection(selection.token).outcome.code == TableCode::stale);
    check(!table.validate_submission(submission.pin, fence, {1, 0}, {{"m"}}).seen);
    check(std::get<ir::Text>(submission.pin.value->spans[0].at(0)->parts[0]).text == "original");
    auto renewed = table.select_history("");
    check(bool(renewed.outcome) && renewed.token.value != selection.token.value &&
          renewed.records.size() == 1);
    check(encode_turn(&*raw.value).payload == turn("L", "settled", 0, "original"));
    check(table.read("L", key.token).outcome.code == TableCode::stale);
    check(std::get<TableOutcome>(table.read_messages("L", key.token)).code == TableCode::stale);
    check(sealed->size() == 1 &&
          std::get<ir::Text>(sealed->front()->parts.front()).text == "original");
    auto rollback = table.prepare(TableChange::replace, {{turn("L", "settled", 0)}});
    check(bool(rollback.outcome) && bool(table.publish(rollback.ticket)));
    check(table.lookup("L").token.value != key.token.value);
    auto batch = table.prepare(TableChange::replace_all, {{turn("a"), turn("a")}});
    check(batch.outcome.code == TableCode::duplicate);
    std::thread other([&] {
        check(table.index().outcome.code == TableCode::wrong_owner);
        check(table.cached_selection("", selection.token)->outcome.code == TableCode::wrong_owner);
        check(table.select_history("").outcome.code == TableCode::wrong_owner);
        check(table.prepare(TableChange::replace_all, {}).outcome.code == TableCode::wrong_owner);
        check(table.publish({1}).code == TableCode::wrong_owner);
    });
    other.join();
    auto base = table.prepare(TableChange::replace, {{turn("R", "active", 0, "prefix")}});
    check(bool(base.outcome) && bool(table.publish(base.ticket)));
    auto base_token = table.lookup("R").token;
    check(!table.cached_active_projection("R", base_token));
    auto active = table.project_active("R", base_token);
    check(bool(active.batch.outcome) && active.active && !active.batch.messages &&
          active.active->count == 1 &&
          active.active->slices().front().messages().front().prompt_region ==
              ir::Region::active_input);
    auto active_hit = table.cached_active_projection("R", base_token);
    check(active_hit && active_hit->active == active.active &&
          active_hit->raw.value == active.raw.value);
    auto prefix = std::get<MessageSeries>(table.read_messages("R", base_token));
    auto before_draft = table.select_history("");
    auto one = table.stream_assistant("R", fragment("a", "first"));
    check(table.cached_selection("", before_draft.token)->unchanged);
    check(bool(one.outcome) && table.open_round("R").token.value == one.token.value);
    check(table.project_active("R", base_token).batch.outcome.code == TableCode::stale);
    auto with_draft = table.project_active("R", one.token);
    check(bool(with_draft.batch.outcome) && with_draft.active->count == 2 &&
          with_draft.active->slices().back().messages().front().prompt_region ==
              ir::Region::active_history);
    check(active.active->count == 1 && active.raw.value->messages->size() == 1);
    check(active.active->slices().front().identity().matches(with_draft.active->slices().front()));
    SubmissionFence draft_fence{"inc", "cut2", 1, {1, 1}};
    auto candidates = table.submission_candidates({1, 1});
    check(bool(candidates.outcome) && candidates.ids == std::vector<std::string>{"a"});
    auto draft_proof = table.prepare_submission(draft_fence, {{"a"}}, candidates.epoch.value);
    check(bool(draft_proof.outcome) && draft_proof.pin.value->target == SubmissionPosition{1, 2});
    check(table.validate_submission(draft_proof.pin, draft_fence, {1, 2}, {{"a"}}).seen);
    check(table.promotable({1, 1}, true).position == SubmissionPosition{1, 2});
    auto split = std::get<VisibleMessages>(table.project_messages("R", one.token));
    check(split.base == prefix && split.prefix_count == 1 && split.revision == 1 &&
          split.draft->message_id == "a");
    auto snapshot = std::get<MessageSeries>(table.read_messages("R", one.token));
    auto pending = table.prepare(TableChange::replace_all, {{turn("new")}});
    ir::Message typed;
    typed.role = ir::Role::assistant;
    typed.message_id = "a";
    typed.parts.emplace_back(ir::Text{"second"});
    auto value = std::get<ir::MessageBatch>(ir::NativeValues::seal_messages({std::move(typed)}));
    auto two = table.stream_assistant_value("R", &value);
    check(bool(two.outcome) && table.publish(pending.ticket).code == TableCode::stale);
    check(!table.validate_submission(draft_proof.pin, draft_fence, {1, 2}, {{"a"}}).seen);
    check(std::get<ir::Text>(with_draft.active->slices().back().messages().front().parts[0]).text ==
          "first");
    check(std::get<ir::Text>(with_draft.raw.value->messages->back()->parts[0]).text == "first");
    check(table.prepare_submission(draft_fence, {{"a"}}, candidates.epoch.value).outcome.code ==
          TableCode::stale);
    check(bool(table.abort(pending.ticket)));
    check(table.read_round("R", one.token).outcome.code == TableCode::stale);
    auto second_wire = table.project_active("R", two.token);
    check(bool(second_wire.batch.outcome) && second_wire.active->count == 2);
    check(active.active->slices().front().identity().matches(second_wire.active->slices().front()));
    check(!with_draft.active->slices().back().identity().matches(
        second_wire.active->slices().back()));
    check(
        std::get<ir::Text>(second_wire.active->slices().back().messages().front().parts[0]).text ==
        "second");
    auto second = std::get<VisibleMessages>(table.project_messages("R", two.token));
    check(second.base == prefix && second.revision == 2 &&
          std::get<ir::Text>(second.draft->parts[0]).text == "second");
    check(std::get<ir::Text>(snapshot->back()->parts[0]).text == "first");
    check(table.read_base("R", base_token).payload == turn("R", "active", 0, "prefix"));
    check(table.stream_assistant("R", fragment("a", "invalid", ir::Role::user)).outcome.code ==
          TableCode::schema);
    check(table.lookup("R").token.value == two.token.value);
    auto captured = table.checkpoint({});
    check(bool(captured.outcome) && captured.cursor.table && captured.cursor.keys.size() == 2);
    auto export_value = ir::Json::from_msgpack(captured.payload, true, false);
    check(export_value["changed"].size() == 2);
    auto unchanged = table.checkpoint(captured.cursor);
    check(bool(unchanged.outcome) &&
          ir::Json::from_msgpack(unchanged.payload, true, false)["changed"].empty());
    auto next_round = table.stream_assistant("R", fragment("b", "third"));
    check(bool(next_round.outcome));
    auto after_advance = table.prepare_submission(draft_fence, {{"a", "b"}});
    check(bool(after_advance.outcome) &&
          after_advance.pin.value->target == SubmissionPosition{1, 3});
    check(table.validate_submission(after_advance.pin, draft_fence, {1, 3}, {{"a", "b"}}).seen);
    check(table.promotable({1, 1}, true).position == SubmissionPosition{1, 3});
    auto changed = table.checkpoint(captured.cursor);
    auto delta_value = ir::Json::from_msgpack(changed.payload, true, false);
    check(bool(changed.outcome) && delta_value["changed"].size() == 1 &&
          delta_value["changed"][0]["turn_id"] == "R");
    check(delta_value["changed"][0]["messages"].size() == 3);
    auto advanced = std::get<VisibleMessages>(table.project_messages("R", next_round.token));
    check(advanced.prefix_count == 2 && advanced.revision == 3 && advanced.base != prefix);
    check(advanced.base.shared_prefix(prefix, 2) == prefix->size());
    check(advanced.base->front() == prefix->front());
    check(table.stream_assistant("R", fragment("a", "late")).outcome.code == TableCode::schema);
    auto settled = table.prepare(TableChange::replace, {{turn("R", "settled", 4)}});
    check(bool(settled.outcome) && bool(table.publish(settled.ticket)));
    check(!table.cached_selection("", before_draft.token));
    auto after_settle = table.select_history("");
    check(bool(after_settle.outcome) && after_settle.records.size() == 2);
    check(table.open_round("R").token.value == 0);
    check(table.stream_assistant("R", fragment("c", "late")).outcome.code == TableCode::invalid);
    auto another = table.prepare(TableChange::append, {{turn("live")}});
    check(bool(another.outcome) && bool(table.publish(another.ticket)));
    check(bool(table.stream_assistant("live", fragment("live-a", "pending")).outcome));
    auto reset = table.prepare(TableChange::replace_all, {});
    check(bool(reset.outcome) && bool(table.publish(reset.ticket)));
    check(table.index().keys.empty() && table.lookup("L").outcome.code == TableCode::missing);
    check(!table.cached_selection("", after_settle.token));
    auto empty = table.select_history("");
    check(bool(empty.outcome) && empty.records.empty() &&
          table.cached_selection("", empty.token)->unchanged);
    check(encode_turn(&*raw.value).payload == turn("L", "settled", 0, "original"));
    TurnTable exhausted({std::numeric_limits<std::uint64_t>::max()});
    check(exhausted.prepare(TableChange::append, {{turn("R")}}).outcome.code ==
          TableCode::exhausted);
    {
        pal::native_v1::execution::OwnerCell<TurnTable> owner;
        auto prepared = owner.write([](TurnTable& t) {
            return t.prepare(TableChange::append, {{turn("owned", "settled")}});
        });
        check(bool(prepared.outcome));
        check(bool(
            owner.write([ticket = prepared.ticket](TurnTable& t) { return t.publish(ticket); })));
        auto index = owner.read([](TurnTable const& t) { return t.index(); });
        check(index.keys.size() == 1);
        auto value = owner.write([](TurnTable& t) { return t.checkpoint({}); });
        check(bool(value.outcome) && value.cursor.keys == index.keys);
    }
    {
        // The retained R may reference an ID that also occurred in L. It
        // must survive the exact cut, even when both appearances are old
        // continuation metadata rather than physical snapshot references.
        TurnTable history;
        auto left = std::get<ir::Json>(ir::parse_json(turn("left", "settled")));
        auto right = std::get<ir::Json>(ir::parse_json(turn("right", "settled")));
        left["metadata"]["compact_retained_result_refs"] = {"left-only", "shared"};
        right["metadata"]["compact_retained_result_refs"] = {"shared", "right-only"};
        auto offered = history.prepare(TableChange::replace_all, {{left.dump(), right.dump()}});
        check(bool(offered.outcome) && bool(history.publish(offered.ticket)));
        auto cut = std::get<LogicalResultCut>(history.logical_result_cut(1));
        check(cut.whole == 1 &&
              cut.before == std::vector<std::string>{"left-only", "shared", "right-only"} &&
              cut.removed == std::vector<std::string>{"left-only"});
        auto no_cut = std::get<LogicalResultCut>(history.logical_result_cut(0));
        check(no_cut.removed.empty() && no_cut.before == cut.before);
        auto reset = std::get<LogicalResultCut>(history.logical_result_cut());
        check(!reset.whole && reset.removed == cut.before);
        check(std::get<TableOutcome>(history.logical_result_cut(3)).code == TableCode::invalid);
    }
    std::cout << "native L1 table detached publication, stale guard and rollback passed\n";
}
