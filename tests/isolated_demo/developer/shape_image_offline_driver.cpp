// Exercise the actual production image through its native ABI. The owner
// port is a finite in-memory fixture; no network, runtime or model SDK.
#include <utility>
#include "pal_native/model_service.hpp"
#include "ir_test_support.hpp"
#include <dlfcn.h>
#include <algorithm>
#include <deque>
#include <iterator>
#include <source_location>
#include "pal_native/json_values.hpp"
#include "../../../src/transport/upload_cursor.hpp"

using namespace pal::native_v1;
namespace m = pal::native_v1::model;

void check(bool value, std::source_location loc = std::source_location::current()) {
    if (!value) {
        std::cerr << "offline shape check failed at line " << loc.line() << '\n';
        std::abort();
    }
}
struct FixtureHttp final : m::HttpIo {
    std::optional<http::Request> request;
    bool stream_fixture = false;
    std::deque<http::Observation> observations;
    std::optional<http::ReceiverPin> pending;
    http::Admission submit(http::Request value) noexcept override {
        check(!request);
        request.emplace(std::move(value));
        return http::RequestId{1};
    }
    http::NextAdmission next(http::RequestId id, http::ReceiverPin pin) noexcept override {
        check(id.value == 1 && request && pin && !pending);
        pending.emplace(std::move(pin));
        return http::NextAdmission::queued;
    }
    bool cancel(http::RequestId id) noexcept override {
        check(stream_fixture && id.value == 1 && request && !pending && !observations.empty());
        observations.clear();
        observations.emplace_back(http::Cancelled{});
        return true;
    }
    void deliver() {
        check(pending && !observations.empty());
        auto pin = std::move(*pending);
        pending.reset();
        auto value = std::move(observations.front());
        observations.pop_front();
        std::move(pin).resume(std::move(value));
    }
};

namespace pal::native_v1::http {
// Use the resident sealing contract with the driver's own allocation owners.
UploadChunk Pool::seal_upload_text_chunk(std::string bytes) {
    if (!utf8::valid_utf8(bytes))
        return {};
    return UploadChunk(pal::native_v1::transfer::move(bytes), true);
}
}
struct FixtureWireStorage final : m::WireStorage {
    std::size_t arenas = 0, max_arena = 0;
    http::UploadChunk seal(std::string bytes) override {
        return http::Pool::seal_upload_text_chunk(std::move(bytes));
    }
    std::unique_ptr<http::UploadArena> reserve_upload(std::size_t size) override {
        ++arenas;
        max_arena = std::max(max_arena, size);
        auto bytes = pal::native_v1::storage::try_array<char>(size);
        check(bool(bytes));
        return pal::native_v1::storage::try_owner<http::UploadArena>(
            pal::native_v1::transfer::move(bytes), size);
    }
};

template <class R> R run(pal::native_v1::lane::Invocation<R> invocation, FixtureHttp& io) {
    std::optional<R> result;
    std::move(invocation).start([&](portal::async_result<R> receipt) noexcept {
        check(receipt.has_value() && !result);
        result.emplace(std::move(*receipt.value));
    });
    // The fixture completes owner-port callbacks only after next() returns,
    // mirroring the non-reentrant owner loop contract.
    while (!result)
        io.deliver();
    return std::move(*result);
}

struct Fixture {
    std::string_view shape, path, payload, expected_request;
};
constexpr Fixture fixtures[] = {
    {"openai_completion", "/v1/chat/completions",
     R"({"id":"generation","model":"offline","choices":[{"index":0,"message":{"role":"assistant","content":"hello back"},"finish_reason":"stop"}],"usage":{"prompt_tokens":3,"completion_tokens":2}})",
     R"({"model":"offline","messages":[{"role":"user","content":[{"type":"text","text":"hello"}]}],"max_tokens":128})"},
    {"anthropic_messages", "/v1/messages",
     R"({"id":"generation","model":"offline","type":"message","role":"assistant","content":[{"type":"text","text":"hello back"}],"stop_reason":"end_turn","usage":{"input_tokens":3,"output_tokens":2}})",
     R"({"model":"offline","messages":[{"role":"user","content":[{"type":"text","text":"hello"}]}],"max_tokens":128})"},
    {"openai_response", "/v1/responses",
     R"({"id":"generation","model":"offline","status":"completed","output":[{"id":"item","type":"message","role":"assistant","status":"completed","content":[{"type":"output_text","text":"hello back","annotations":[]}]}],"usage":{"input_tokens":3,"output_tokens":2}})",
     R"({"model":"offline","input":[{"role":"user","content":[{"type":"input_text","text":"hello"}]}],"max_output_tokens":128,"store":false,"include":["reasoning.encrypted_content"]})"},
    {"gemini_interactions", "/v1/interactions",
     R"({"id":"generation","status":"completed","steps":[{"type":"model_output","content":[{"type":"text","text":"hello back"}]}],"usage":{"total_input_tokens":3,"total_output_tokens":2}})",
     R"({"model":"offline","input":[{"type":"user_input","content":[{"type":"text","text":"hello"}]}],"generation_config":{"max_output_tokens":128},"store":true})"},
};

ir::Json request_input() {
    return ir_test::take(ir::parse_json(
        R"({"messages":[{"role":"user","parts":[{"kind":"text","text":"hello"}],"message_id":"u","state":"complete","semantic_kind":"","prompt_region":"unspecified","replay":null,"metadata":{}}],"tools":[],"policy":{"max_output_tokens":128,"temperature":null,"thinking_level":null,"thinking_budget_tokens":null,"tool_choice":"auto","thinking_selection":"configured","reasoning_context":null},"model_hint":null,"logical_scope_id":"","metadata":{},"request_instructions":""})"));
}

int stream_corpus(m::ModuleV1 descriptor, std::string shape, bool stateless) {
    std::string input(std::istreambuf_iterator<char>(std::cin), {});
    auto events = ir_test::take(ir::parse_json(input));
    check(events.is_array());
    auto io = flux_foundry::make_lite_ptr<FixtureHttp>();
    io->stream_fixture = true;
    io->observations.emplace_back(http::Head{200, {}, http::ReceivedFraming::sse});
    for (auto const& event : events) {
        check(event.is_object() && event.contains("data") && event.at("data").is_string());
        io->observations.emplace_back(http::SseEvent{
            event.value("event", std::string{}), {}, event.at("data").get<std::string>(), {}});
    }
    io->observations.emplace_back(http::End{});
    m::EndpointConfig config{"fixture", "fixture", "https://example.invalid/v1",
                             {shape},   {},        ir::Json::object()};
    if (stateless) {
        check(shape == "gemini_interactions");
        config.model_options["store"] = false;
    }
    auto service = std::unique_ptr<m::Service, decltype(descriptor.destroy)>(
        descriptor.create(config, {m::IoPort<m::HttpIo>(io)}), descriptor.destroy);
    check(bool(service));
    auto opened = run(service->generate({ir_test::take(ir::decode_request(request_input())),
                                         "sdk-fixture", true, 1000}),
                      *io);
    check(std::holds_alternative<m::StreamOpened>(opened));
    auto id = std::get<m::StreamOpened>(opened).id;
    std::string text, reasoning;
    std::size_t tool_observations = 0, tool_commits = 0;
    ir::Json output;
    for (std::size_t i = 0; i < 32 + events.size() * 16 && output.is_null(); ++i) {
        auto value = run(service->next({id}), *io);
        if (auto* delta = std::get_if<m::TextDelta>(&value))
            text += delta->text;
        else if (auto* delta = std::get_if<m::ReasoningDelta>(&value))
            reasoning += delta->text;
        else if (std::holds_alternative<m::ToolDelta>(value))
            ++tool_observations;
        else if (auto* commit = std::get_if<m::ItemCommitted>(&value);
                 commit && commit->kind == m::ItemKind::tool_call)
            ++tool_commits;
        else if (auto* completed = std::get_if<m::Completed>(&value))
            output = {
                {"status", "completed"},
                {"response", ir_test::take(ir::encode_response(&*completed->response.get()))}};
        else if (auto* failure = std::get_if<m::Failure>(&value))
            output = {{"status", "failed"},
                      {"kind", static_cast<int>(failure->kind)},
                      {"extent", static_cast<int>(failure->extent)},
                      {"diagnostic", failure->diagnostic},
                      {"reported_output_tokens",
                       failure->evidence.usage ? ir::Json(failure->evidence.usage->output_tokens)
                                               : ir::Json(nullptr)}};
        else
            check(std::holds_alternative<m::Activity>(value) ||
                  std::holds_alternative<m::ItemCommitted>(value));
    }
    check(output.is_object());
    output["text"] = std::move(text);
    output["reasoning"] = std::move(reasoning);
    output["tool_observations"] = tool_observations;
    output["tool_commits"] = tool_commits;
    check(std::holds_alternative<m::Joined>(run(service->close({id}), *io)));
    check(service->quiescent() && io->observations.empty() && !io->pending);
    service.reset();
    std::cout << output.dump() << '\n';
    return 0;
}

std::string body_bytes(http::Request const& request) {
    if (request.body)
        return *request.body;
    check(bool(request.chunk_body));
    http::detail::UploadCursor cursor(*request.chunk_body);
    check(cursor.status() == http::detail::UploadCode::ok);
    std::array<char, 257> block{};
    std::string text;
    text.reserve(cursor.size());
    while (auto bytes = cursor.read(block))
        text.append(block.data(), bytes);
    check(text.size() == cursor.size());
    return text;
}

int responses_prefix_corpus(m::ModuleV1 descriptor, bool arena_expected, bool rollover = false,
                            bool capped = false, bool emit = false, bool diagnostics = false) {
    struct FixtureStrategy final : m::CommonStrategy {
        m::MarkerSelection select_markers(m::MarkerSelectionFacts facts) const noexcept override {
            std::vector<m::MarkerPath> paths;
            if (facts.stable)
                paths.push_back(*facts.stable);
            if (!facts.recent.empty() && facts.recent.back() != facts.stable)
                paths.push_back(facts.recent.back());
            std::sort(paths.begin(), paths.end());
            return {facts.stable, std::move(paths)};
        }
    };
    const FixtureStrategy strategy;
    auto io = flux_foundry::make_lite_ptr<FixtureHttp>();
    auto storage = flux_foundry::make_lite_ptr<FixtureWireStorage>();
    m::EndpointConfig config{
        "fixture",
        "offline",
        "http://127.0.0.1:1/v1",
        {"openai_response"},
        {},
        {{"cache_affinity", {{"kind", "key"}, {"profile", ""}}},
         {"cache_marker_policy", {{"mode", "explicit"}, {"gateway", false}, {"lookup_limit", 4}}},
         {"response_keepalive", true}}};
    config.strategy.emplace(
        lease::access::make_ro(static_cast<m::CommonStrategy const&>(strategy)));
    auto service = std::unique_ptr<m::Service, decltype(descriptor.destroy)>(
        descriptor.create(config,
                          {m::IoPort<m::HttpIo>(io), {}, m::IoPort<m::WireStorage>(storage)}),
        descriptor.destroy);
    check(bool(service));
    auto seed = ir_test::take(ir::decode_request(request_input()));
    auto batch = [](std::string id, std::string text, ir::Region region) {
        ir::Message msg;
        msg.role = region == ir::Region::stable_system ? ir::Role::system : ir::Role::user;
        msg.message_id = std::move(id);
        msg.prompt_region = region;
        msg.parts.emplace_back(ir::Text{std::move(text)});
        return ir_test::take(ir::NativeValues::seal_messages({std::move(msg)}));
    };
    auto add = [](ir::FrozenLeftRef parent, std::uint64_t revision, std::uint64_t epoch,
                  ir::MessageBatch segment) {
        return ir_test::take(ir::NativeValues::seal_left(
            {"prefix", std::to_string(epoch) + "/" + std::to_string(revision), revision, epoch},
            std::move(segment), std::move(parent)));
    };
    unsigned response_number = 0;
    auto receive = [&](m::GenerateResult const& opened) {
        if (auto* error = std::get_if<m::Failure>(&opened))
            std::cerr << error->diagnostic << '\n';
        check(std::holds_alternative<m::StreamOpened>(opened));
        auto id = std::get<m::StreamOpened>(opened).id;
        io->observations.emplace_back(
            http::Head{200,
                       {{"X-Request-Id", "req_fixture"}, {"X-Other", "never-log-fixture"}},
                       http::ReceivedFraming::bytes});
        std::string payload(fixtures[2].payload);
        if (diagnostics) {
            auto response = ir_test::take(ir::parse_json(payload));
            response["id"] = "fixture-response-" + std::to_string(++response_number);
            if (response_number == 2) {
                response["usage"]["input_tokens_details"] = {{"cached_tokens", 0},
                                                             {"cache_write_tokens", 0}};
                response["prompt_cache_diagnostics"] = {{"type", "cache_miss"},
                                                        {"reason", "tools_changed"},
                                                        {"comparison_reusable_tokens", 42},
                                                        {"cache_missed_tokens", 40},
                                                        {"private", "never-log-fixture"}};
            }
            payload = response.dump();
        }
        io->observations.emplace_back(http::Chunk{std::move(payload)});
        io->observations.emplace_back(http::End{});
        bool heartbeat = false;
        for (int i = 0; i < 16; ++i) {
            auto next = run(service->next({id}), *io);
            heartbeat = std::holds_alternative<m::KeepaliveCompleted>(next);
            if (heartbeat || std::holds_alternative<m::Completed>(next))
                break;
            if (auto* error = std::get_if<m::Failure>(&next))
                std::cerr << error->diagnostic << '\n';
            check(i < 15 && !std::holds_alternative<m::Failure>(next));
        }
        check(bool(io->request));
        auto request = std::exchange(io->request, {});
        auto disposition =
            heartbeat ? m::GenerationDisposition::discard : m::GenerationDisposition::accept;
        auto closed = run(service->close({id, disposition}), *io);
        if (auto* error = std::get_if<m::Failure>(&closed))
            std::cerr << error->diagnostic << '\n';
        check(std::holds_alternative<m::Joined>(closed));
        return std::pair{std::move(*request), std::get<m::Joined>(std::move(closed))};
    };
    auto send = [&](m::Generate command) {
        return receive(run(service->generate(std::move(command)), *io));
    };
    std::vector<ir::MessageSlice> snapshot;
    for (std::uint64_t i = 1; i <= 32; ++i) {
        auto part = batch("f" + std::to_string(i), "frozen bytes " + std::string(64, 'x') + " 中文",
                          i == 1 ? ir::Region::stable_system : ir::Region::settled_history);
        snapshot.push_back(ir_test::take(ir::MessageSlice::select(part, 0, 1)));
    }
    auto detached = ir_test::take(ir::NativeValues::seal_input(snapshot));
    auto initial = *seed.get();
    initial.frozen_input = detached;
    initial.logical_scope_id = "pal:resident";
    initial.messages = batch("right", "ordinary R", ir::Region::active_input);
    auto gen = [](ir::Request message, std::string id) {
        return m::Generate{ir_test::take(ir::NativeValues::seal_request(std::move(message))),
                           std::move(id), true, 1000};
    };
    // The body fixture uses non-SSE completion, but prep need not stream to
    // exercise the marker and retained heartbeat wire.
    auto cmd = gen(initial, "ordinary-1");
    cmd.streaming = false;
    cmd.cache_scope = m::GenerationCacheScope{"turn", "turn", true};
    auto [original, joined] = send(std::move(cmd));
    const auto original_bytes = body_bytes(original);
    check(original.chunk_body &&
          original_bytes.find("prompt_cache_breakpoint") != std::string::npos);
    if (!diagnostics)
        check((storage->arenas > 0) == arena_expected);

    auto grow_part =
        batch("grow", std::string(rollover ? 5 * 1024 * 1024 + 333 : 320 * 1024, 'z') + " 中文",
              ir::Region::settled_history);
    snapshot.push_back(ir_test::take(ir::MessageSlice::select(grow_part, 0, 1)));
    initial.frozen_input = ir_test::take(ir::NativeValues::seal_input(snapshot));
    auto grow = gen(initial, "ordinary-2");
    grow.streaming = false;
    if (diagnostics)
        grow.cache_scope = m::GenerationCacheScope{"turn", "turn", true};
    auto [next, joined_next] = send(std::move(grow));
    check(body_bytes(original) == original_bytes);
    check(!arena_expected || storage->arenas >= 2);
    if (capped) {
        check(storage->max_arena <= 4 * 1024 * 1024);
        check(storage->max_arena == 4 * 1024 * 1024);
        check(next.chunk_body && next.chunk_body->chunks.size() > 2);
    }
    const auto growth_allocations = storage->arenas;

    auto carrier = diagnostics ? joined_next.carrier : joined.carrier;
    check(bool(carrier));
    auto [heartbeat, ignored_ping] =
        receive(run(service->prepare_keepalive({*carrier, 1000}), *io));
    const auto ping = ir_test::take(ir::parse_json(body_bytes(heartbeat)));
    check(ping.at("max_output_tokens") == 16 && !ping.contains("stream"));
    check(body_bytes(heartbeat).find("Reply only with PING") != std::string::npos);
    if (diagnostics) {
        const auto compare = "comparison_response_id";
        auto first_options =
            ir_test::take(ir::parse_json(original_bytes)).at("prompt_cache_options");
        auto next_options =
            ir_test::take(ir::parse_json(body_bytes(next))).at("prompt_cache_options");
        check(!first_options.contains(compare) && next_options.at(compare) == "fixture-response-1");
        next_options.erase(compare);
        check(ping.at("prompt_cache_options") == next_options);
        auto refused = initial;
        ir::Message image;
        image.role = ir::Role::user;
        image.message_id = "sensitive-message-id";
        image.parts.emplace_back(
            ir::Image{"https://example.invalid/private?signature=never-log-fixture", "image/png"});
        refused.messages = ir_test::take(ir::NativeValues::seal_messages({std::move(image)}));
        auto rejected = run(service->generate(gen(std::move(refused), "refusal")), *io);
        const auto& error = std::get<m::Failure>(rejected);
        check(error.extent == m::Extent::not_submitted &&
              error.diagnostic.find("part[0] kind=image source_bytes=") != std::string::npos);
        check(error.diagnostic.find("never-log-fixture") == std::string::npos &&
              error.diagnostic.find("sensitive-message-id") == std::string::npos && !io->request);
    } else
        check(body_bytes(heartbeat).find(std::string(128, 'z')) == std::string::npos);
    auto side = *seed.get();
    side.frozen_input = detached;
    side.logical_scope_id = "side:fixture";
    side.messages = batch("btw", "private BTW", ir::Region::active_input);
    auto before = gen(side, "side-1");
    before.streaming = false;
    before.context.purpose = m::GenerationPurpose::side_question;
    auto [btw1, ignored] = send(std::move(before));

    auto later =
        batch("later", "main advanced while BTW was suspended", ir::Region::settled_history);
    snapshot.push_back(ir_test::take(ir::MessageSlice::select(later, 0, 1)));
    initial.frozen_input = ir_test::take(ir::NativeValues::seal_input(std::move(snapshot)));
    auto intervening = gen(initial, "ordinary-during-btw");
    intervening.streaming = false;
    auto [interleave, ignored_main] = send(std::move(intervening));
    if (!rollover || capped)
        check(storage->arenas == growth_allocations);
    auto after = gen(side, "side-2");
    after.streaming = false;
    after.context.purpose = m::GenerationPurpose::side_question;
    auto [btw2, ignored_after] = send(std::move(after));
    check(body_bytes(btw1) == body_bytes(btw2));
    // Replacement represents a successfully published compact cut. The
    // Dialogue barrier and its failure semantics are not changed by this test.
    initial.frozen_input = {};
    initial.left = add({}, 1, 2, batch("summary", "compact summary", ir::Region::settled_history));
    auto compacted = gen(initial, "ordinary-3");
    compacted.streaming = false;
    auto [replacement, ignored_compact] = send(std::move(compacted));
    check(body_bytes(original) == original_bytes);
    if (!rollover || emit)
        for (auto const* req :
             {&original, &next, &heartbeat, &btw1, &interleave, &btw2, &replacement})
            std::cout << body_bytes(*req) << '\n';
    check(service->quiescent());
    return 0;
}

int ordinary_prefix_corpus(m::ModuleV1 descriptor, Fixture spec, bool arena_expected) {
    const bool chat = spec.shape == "openai_completion";
    const bool gemini = spec.shape == "gemini_interactions";
    const bool anthropic = spec.shape == "anthropic_messages";
    check(chat || gemini || anthropic);
    auto io = flux_foundry::make_lite_ptr<FixtureHttp>();
    auto storage = flux_foundry::make_lite_ptr<FixtureWireStorage>();
    m::EndpointConfig config{"fixture",
                             chat ? "deepseek-fixture" : "offline",
                             "http://127.0.0.1:1/v1",
                             {std::string(spec.shape)},
                             {},
                             chat ? ir::Json::object() : ir::Json{{"instructions", true}}};
    auto service = std::unique_ptr<m::Service, decltype(descriptor.destroy)>(
        descriptor.create(config,
                          {m::IoPort<m::HttpIo>(io), {}, m::IoPort<m::WireStorage>(storage)}),
        descriptor.destroy);
    check(bool(service));
    auto seed = ir_test::take(ir::decode_request(request_input()));
    auto range = [](std::string id, std::string text, ir::Role role, ir::Region region) {
        ir::Message msg;
        msg.role = role;
        msg.message_id = std::move(id);
        msg.prompt_region = region;
        msg.parts.emplace_back(ir::Text{std::move(text)});
        auto part = ir_test::take(ir::NativeValues::seal_messages({std::move(msg)}));
        return ir_test::take(ir::MessageSlice::select(part, 0, 1));
    };
    auto gen = [&](ir::FrozenInput left, std::string id, std::string tail, bool side = false) {
        auto request = *seed.get();
        request.messages = ir_test::take(ir::NativeValues::seal_messages({}));
        request.frozen_input = std::move(left);
        request.active_input = ir_test::take(ir::NativeValues::seal_active_input(
            {range(id, std::move(tail), ir::Role::user, ir::Region::active_input)}));
        request.logical_scope_id = side ? "side:fixture" : "pal:resident";
        if (!chat)
            request.request_instructions = "per-request \"instructions\" 中文";
        m::Generate input{ir_test::take(ir::NativeValues::seal_request(std::move(request))),
                          id + "-response", false, 1000};
        if (side)
            input.context.purpose = m::GenerationPurpose::side_question;
        return input;
    };
    auto send = [&](m::Generate command, bool interrupt = false) {
        const auto opened = run(service->generate(std::move(command)), *io);
        if (auto* error = std::get_if<m::Failure>(&opened))
            std::cerr << error->diagnostic << '\n';
        check(std::holds_alternative<m::StreamOpened>(opened));
        auto id = std::get<m::StreamOpened>(opened).id;
        io->observations.emplace_back(http::Head{200, {}, http::ReceivedFraming::bytes});
        io->observations.emplace_back(http::Chunk{std::string(spec.payload)});
        io->observations.emplace_back(http::End{});
        if (interrupt) {
            io->stream_fixture = true;
            (void)run(service->next({id}), *io); // lower request submitted, no model draft
            check(bool(io->request));
            check(std::holds_alternative<m::CancelSignalled>(run(service->cancel({id}), *io)));
            check(std::holds_alternative<m::Cancelled>(run(service->next({id}), *io)));
            check(std::holds_alternative<m::Joined>(run(service->close({id}), *io)));
            io->stream_fixture = false;
        } else {
            for (int i = 0; i < 16; ++i) {
                auto next = run(service->next({id}), *io);
                if (std::holds_alternative<m::Completed>(next))
                    break;
                if (auto* failure = std::get_if<m::Failure>(&next))
                    std::cerr << failure->diagnostic << '\n';
                check(i < 15 && !std::holds_alternative<m::Failure>(next));
            }
            check(std::holds_alternative<m::Joined>(
                run(service->close({id, m::GenerationDisposition::discard}), *io)));
        }
        check(bool(io->request) && io->observations.empty());
        return *std::exchange(io->request, {});
    };

    std::vector<ir::MessageSlice> slices;
    slices.push_back(
        range("system", "fixed rules　 ", ir::Role::system, ir::Region::stable_system));
    std::vector<http::Request> head_bodies;
    if (!chat) {
        auto first_system = ir_test::take(ir::NativeValues::seal_input(slices));
        head_bodies.push_back(send(gen(first_system, "header-one", "only system one")));
        slices.push_back(
            range("system2", "第二条 \"规则\"", ir::Role::system, ir::Region::stable_system));
        auto two_systems = ir_test::take(ir::NativeValues::seal_input(slices));
        head_bodies.push_back(send(gen(two_systems, "header-two", "two fixed systems")));
    }
    for (int i = 0; i < 32; ++i)
        slices.push_back(range("settled-" + std::to_string(i), "stable message 中文",
                               i % 2 ? ir::Role::assistant : ir::Role::user,
                               ir::Region::settled_history));
    slices.push_back(range("a", "未答的 A", ir::Role::user, ir::Region::settled_history));
    auto snapshot = ir_test::take(ir::NativeValues::seal_input(slices));
    auto original = send(gen(snapshot, "b", "新的 B"));
    const auto before = body_bytes(original);
    auto root = ir_test::take(ir::parse_json(before));
    auto const& rows = root.at(gemini ? "input" : "messages");
    if (gemini) {
        check(rows.size() == 34 && rows.back().at("type") == "user_input");
        check(rows[32].at("content")[0].at("text") == "未答的 A" &&
              rows[33].at("content")[0].at("text") == "新的 B");
        check(root.at("system_instruction") ==
              "fixed rules　 \n\n第二条 \"规则\"\n\nper-request \"instructions\" 中文");
        check(!root.contains("previous_interaction_id"));
    } else {
        check(rows.size() == (anthropic ? 33 : 34) && rows.back().at("role") == "user");
        auto const& joined = rows.back().at("content");
        check(joined.size() == 2 && joined[0].at("text") == "未答的 A" &&
              joined[1].at("text") == "新的 B");
        if (anthropic) {
            auto const& system = root.at("system");
            check(system.size() == 3 && system[0].at("text") == "fixed rules　 " &&
                  system[1].at("text") == "第二条 \"规则\"" &&
                  system[2].at("text") == "per-request \"instructions\" 中文");
            check(before.find("cache_control") == std::string::npos);
        }
    }
    check((storage->arenas > 0) == arena_expected);
    auto cancelled = send(gen(snapshot, "cancel-r", "interrupt this draft"), true);
    auto repeated = send(gen(snapshot, "b", "新的 B"));
    check(body_bytes(repeated) == before);
    auto side_before = send(gen(snapshot, "side-r", "private BTW", true));

    if (!chat) {
        slices.push_back(
            range("warm-a", "closed reply", ir::Role::assistant, ir::Region::settled_history));
        slices.push_back(range("warm-u", "new user", ir::Role::user, ir::Region::settled_history));
        auto warmed = ir_test::take(ir::NativeValues::seal_input(slices));
        head_bodies.push_back(send(gen(warmed, "warm-tail", "small append")));
        check(!arena_expected || storage->arenas >= 2);
    }
    const auto before_growth = storage->arenas;
    slices.push_back(range("big-assistant", std::string(360 * 1024, 'z'), ir::Role::assistant,
                           ir::Region::settled_history));
    if (!chat)
        slices.push_back(range("close-big", "seal the preceding message", ir::Role::user,
                               ir::Region::settled_history));
    auto long_left = ir_test::take(ir::NativeValues::seal_input(slices));
    auto grown = send(gen(long_left, "new-r", "after the large committed reply"));
    check(!arena_expected || storage->arenas > before_growth);
    auto allocated = storage->arenas;
    slices.push_back(range("c", "未答的 C", ir::Role::user, ir::Region::settled_history));
    auto advanced =
        send(gen(ir_test::take(ir::NativeValues::seal_input(std::move(slices))), "d", "新的 D"));
    check(storage->arenas == allocated);
    auto side_after = send(gen(snapshot, "side-r", "private BTW", true));
    check(body_bytes(side_before) == body_bytes(side_after));
    check(body_bytes(original) == before);
    auto fresh = ir_test::take(ir::NativeValues::seal_input({range(
        "compact", "compact replacement", ir::Role::assistant, ir::Region::settled_history)}));
    auto replaced = send(gen(fresh, "post-compact", "new epoch"));
    check(body_bytes(replaced).find("未答的 A") == std::string::npos);
    check(body_bytes(original) == before);
    check(service->quiescent());
    for (auto const& request : head_bodies)
        std::cout << body_bytes(request) << '\n';
    for (auto const* request : {&original, &cancelled, &repeated, &side_before, &grown, &advanced,
                                &side_after, &replaced})
        std::cout << body_bytes(*request) << '\n';
    return 0;
}

int sealed_round_corpus(m::ModuleV1 descriptor, Fixture spec, bool arena_expected,
                        bool rollover = false, bool capped = false, bool emit = false) {
    struct Strategy final : m::CommonStrategy {
        m::MarkerSelection select_markers(m::MarkerSelectionFacts facts) const noexcept override {
            std::vector<m::MarkerPath> points;
            if (facts.stable)
                points.push_back(*facts.stable);
            if (!facts.recent.empty() && facts.recent.back() != facts.stable)
                points.push_back(facts.recent.back());
            std::sort(points.begin(), points.end());
            return {facts.stable, std::move(points)};
        }
    };
    const Strategy strategy;
    const bool responses = spec.shape == "openai_response";
    m::EndpointConfig config{
        "fixture", "offline",         "http://127.0.0.1:1/v1", {std::string(spec.shape)},
        {},        ir::Json::object()};
    if (responses) {
        config.model_options = {{"cache_affinity", {{"kind", "key"}, {"profile", ""}}},
                                {"cache_marker_policy",
                                 {{"mode", "explicit"}, {"gateway", false}, {"lookup_limit", 4}}},
                                {"response_keepalive", true}};
        config.strategy.emplace(
            lease::access::make_ro(static_cast<m::CommonStrategy const&>(strategy)));
    }
    auto seed = ir_test::take(ir::decode_request(request_input()));
    auto make_message = [](ir::Role role, std::string id, ir::Region region) {
        ir::Message value;
        value.role = role;
        value.message_id = std::move(id);
        value.prompt_region = region;
        return value;
    };
    auto slice = [](std::vector<ir::Message> messages) {
        auto batch = ir_test::take(ir::NativeValues::seal_messages(std::move(messages)));
        return ir_test::take(ir::MessageSlice::select(batch, 0, batch->size()));
    };
    auto text = [&](ir::Role role, std::string id, ir::Region region, std::string value) {
        auto message = make_message(role, std::move(id), region);
        message.parts.emplace_back(ir::Text{std::move(value)});
        return slice({std::move(message)});
    };
    std::vector<ir::MessageSlice> history;
    history.push_back(text(ir::Role::system, "stable", ir::Region::stable_system, "rules 中文"));
    for (int row = 0; row < 12; ++row)
        history.push_back(text(row % 2 ? ir::Role::assistant : ir::Role::user,
                               "old-" + std::to_string(row), ir::Region::settled_history,
                               "settled-" + std::to_string(row)));
    auto frozen = ir_test::take(ir::NativeValues::seal_input(std::move(history)));
    auto seed_active = text(ir::Role::user, "turn-u", ir::Region::active_input, "current turn");
    auto interjection = text(ir::Role::user, "turn-u2", ir::Region::active_input, "插话");
    auto tail = text(ir::Role::user, "next-unsealed", ir::Region::active_input, "next round");
    auto corpus = [&](bool advertise_boundary) {
        auto io = flux_foundry::make_lite_ptr<FixtureHttp>();
        auto storage = flux_foundry::make_lite_ptr<FixtureWireStorage>();
        auto service = std::unique_ptr<m::Service, decltype(descriptor.destroy)>(
            descriptor.create(config,
                              {m::IoPort<m::HttpIo>(io), {}, m::IoPort<m::WireStorage>(storage)}),
            descriptor.destroy);
        check(bool(service));
        auto send = [&](std::vector<ir::MessageSlice> r, std::string boundary, std::string id,
                        bool side = false) {
            auto req = *seed.get();
            req.messages = ir_test::take(ir::NativeValues::seal_messages({}));
            req.frozen_input = frozen;
            req.active_input = ir_test::take(ir::NativeValues::seal_active_input(std::move(r)));
            req.logical_scope_id = side ? "side:fixture" : "pal:resident";
            m::Generate gen{ir_test::take(ir::NativeValues::seal_request(std::move(req))),
                            std::move(id), false, 1000};
            if (responses && !side)
                gen.cache_scope = m::GenerationCacheScope{"same-user-turn", "same-user-turn", true};
            if (side)
                gen.context.purpose = m::GenerationPurpose::side_question;
            if (advertise_boundary)
                gen.context.sealed_round_through = std::move(boundary);
            auto opened = run(service->generate(std::move(gen)), *io);
            if (auto* error = std::get_if<m::Failure>(&opened))
                std::cerr << error->diagnostic << '\n';
            check(std::holds_alternative<m::StreamOpened>(opened));
            auto stream = std::get<m::StreamOpened>(opened).id;
            io->observations.emplace_back(http::Head{200, {}, http::ReceivedFraming::bytes});
            io->observations.emplace_back(http::Chunk{std::string(spec.payload)});
            io->observations.emplace_back(http::End{});
            for (int i = 0; i < 16; ++i) {
                auto next = run(service->next({stream}), *io);
                if (std::holds_alternative<m::Completed>(next))
                    break;
                check(i < 15 && !std::holds_alternative<m::Failure>(next));
            }
            check(std::holds_alternative<m::Joined>(
                run(service->close({stream, responses ? m::GenerationDisposition::accept
                                                      : m::GenerationDisposition::discard}),
                    *io)));
            check(bool(io->request) && io->observations.empty());
            return *std::exchange(io->request, {});
        };
        std::vector<ir::MessageSlice> r{seed_active};
        std::vector<std::string> wire;
        auto before = send(r, {}, "opening");
        wire.push_back(body_bytes(before));
        // Unknown boundaries are not an authorization to move bytes.
        wire.push_back(body_bytes(send(r, "unverified", "opening")));
        check(wire[0] == wire[1]);
        const auto opened_arenas = storage->arenas;
        for (int i = 0; i < 3; ++i) {
            auto id = std::to_string(i);
            std::vector<ir::Message> batch;
            auto assistant =
                make_message(ir::Role::assistant, "assistant-" + id, ir::Region::active_history);
            for (int j = 0; j < 3; ++j) {
                auto call = id + "-" + std::to_string(j);
                assistant.parts.emplace_back(
                    ir::ToolCall{call, "fixture_tool", ir::Json::object()});
            }
            batch.push_back(std::move(assistant));
            std::string boundary;
            for (int j = 0; j < 3; ++j) {
                auto call = id + "-" + std::to_string(j);
                boundary = "result-" + call;
                auto tool = make_message(ir::Role::tool, boundary, ir::Region::active_history);
                ir::ToolResult result;
                result.call_id = call;
                result.name = "fixture_tool";
                if (rollover && i == 1 && j == 1) {
                    // Force a single JSON item larger than the cap, including
                    // UTF-8 on both sides of the nominal chunk boundary.
                    result.content.reserve(5 * 1024 * 1024);
                    for (std::size_t k = 0; k < 900000; ++k)
                        result.content += "中文";
                } else
                    result.content =
                        i == 0 && j == 1 ? std::string(350 * 1024, 'z') : "result " + call;
                tool.parts.emplace_back(std::move(result));
                batch.push_back(std::move(tool));
            }
            r.push_back(slice(std::move(batch)));
            if (i == 0)
                r.push_back(interjection);
            auto request = send(r, boundary, "next-" + id);
            auto body = body_bytes(request);
            check(body.find("result " + id + "-2") != body.npos);
            if (i == 0) {
                check(body.find("插话") != body.npos);
                check((storage->arenas > opened_arenas) == (advertise_boundary && arena_expected));
            }
            wire.push_back(std::move(body));
            if (i == 2) {
                auto unsealed = r;
                // The request still carries R; even a very large R must not
                // grow a committed arena before its own round is sealed.
                unsealed.push_back(text(ir::Role::user, "unsealed-large", ir::Region::active_input,
                                        std::string(2 * 1024 * 1024, 'x')));
                auto before_tail = storage->arenas;
                auto pending = body_bytes(send(std::move(unsealed), boundary, "pending-round"));
                check(pending.find(std::string(128, 'x')) != pending.npos);
                check(storage->arenas == before_tail);
                wire.push_back(std::move(pending));
            }
            if (i == 1) {
                auto pinned = storage->arenas;
                auto side = body_bytes(send({seed_active, tail}, "next-unsealed", "side", true));
                check(side.find("next round") != side.npos);
                check(storage->arenas == pinned);
                wire.push_back(std::move(side));
            }
        }
        check(body_bytes(before) == wire.front()); // arena rollover does not mutate the old pin
        if (capped)
            check(storage->max_arena <= 4 * 1024 * 1024);
        check(service->quiescent());
        return wire;
    };
    auto held = corpus(false);
    auto promoted = corpus(true);
    check(held == promoted);
    if (emit)
        for (auto const& request : promoted)
            std::cout << request << '\n';
    return 0;
}

int main(int argc, char** argv) {
    bool encode = argc == 4 && std::string_view(argv[1]) == "--encode-policy";
    bool responses_prefix = argc == 5 && std::string_view(argv[1]) == "--responses-prefix";
    bool chat_prefix = argc == 5 && (std::string_view(argv[1]) == "--chat-prefix" ||
                                     std::string_view(argv[1]) == "--ordinary-prefix");
    bool round_prefix = argc == 5 && std::string_view(argv[1]) == "--sealed-round-prefix";
    bool rollover = argc == 5 && std::string_view(argv[1]) == "--capped-wire-corpus";
    bool heartbeat_rollover = argc == 5 && std::string_view(argv[1]) == "--responses-rollover";
    bool corpus = encode || responses_prefix || chat_prefix || round_prefix || rollover ||
                  heartbeat_rollover || (argc >= 4 && std::string_view(argv[1]) == "--sdk-fixture");
    check(corpus ? argc == 4 || (argc == 5 &&
                                 (responses_prefix || chat_prefix || round_prefix || rollover ||
                                  heartbeat_rollover || std::string_view(argv[4]) == "stateless"))
                 : argc == 3);
    auto shape = argv[corpus ? 2 : 1];
    auto path = argv[corpus ? 3 : 2];
    auto found = std::find_if(std::begin(fixtures), std::end(fixtures),
                              [&](auto value) { return value.shape == shape; });
    check(found != std::end(fixtures));
    auto spec = *found;
    // The caller supplies only CMake's exact built target; this is not a
    // general module loader. Destroy every module-owned value before dlclose.
    auto unload = [](void* value) noexcept { check(dlclose(value) == 0); };
    auto image =
        std::unique_ptr<void, decltype(unload)>(dlopen(path, RTLD_NOW | RTLD_LOCAL), unload);
    check(bool(image));
    auto entry = reinterpret_cast<m::ModuleEntry>(dlsym(image.get(), "pal_model_module_v1"));
    check(entry != nullptr);
    auto descriptor = entry();
    check(descriptor && descriptor->version == m::module_abi &&
          descriptor->size == sizeof(m::ModuleV1) && descriptor->shape_id == spec.shape);
    check(descriptor->create && descriptor->destroy);
    if (rollover) {
        std::string_view mode(argv[4]);
        return sealed_round_corpus(*descriptor, spec, true, true,
                                   mode == "capped" || mode == "emit-capped",
                                   mode.starts_with("emit-"));
    }
    if (heartbeat_rollover) {
        check(spec.shape == "openai_response");
        std::string_view mode(argv[4]);
        return responses_prefix_corpus(*descriptor, true, true,
                                       mode == "capped" || mode == "emit-capped",
                                       mode.starts_with("emit-"));
    }
    if (round_prefix)
        return sealed_round_corpus(*descriptor, spec, std::string_view(argv[4]) == "arena");
    if (responses_prefix) {
        check(spec.shape == "openai_response");
        auto mode = std::string_view(argv[4]);
        return responses_prefix_corpus(*descriptor, mode == "arena", false, false, false,
                                       mode == "diagnostics");
    }
    if (chat_prefix)
        return ordinary_prefix_corpus(*descriptor, spec, std::string_view(argv[4]) == "arena");
    if (encode) {
        auto data = ir_test::take(
            ir::parse_json(std::string(std::istreambuf_iterator<char>(std::cin), {})));
        auto io = flux_foundry::make_lite_ptr<FixtureHttp>();
        m::EndpointConfig config{"fixture",
                                 data.at("model").get<std::string>(),
                                 "https://example.invalid/v1",
                                 {std::string(spec.shape)},
                                 {},
                                 data.at("options")};
        auto service = std::unique_ptr<m::Service, decltype(descriptor->destroy)>(
            descriptor->create(config, {m::IoPort<m::HttpIo>(io)}), descriptor->destroy);
        check(bool(service));
        auto input = request_input();
        input["policy"]["thinking_level"] = data.at("level");
        input["policy"]["temperature"] = 0.3;
        auto opened = run(service->generate({ir_test::take(ir::decode_request(std::move(input))),
                                             "assistant", false, 1000}),
                          *io);
        check(std::holds_alternative<m::StreamOpened>(opened));
        auto id = std::get<m::StreamOpened>(opened).id;
        io->observations.emplace_back(http::Head{200, {}, http::ReceivedFraming::bytes});
        io->observations.emplace_back(http::Chunk{std::string(spec.payload)});
        io->observations.emplace_back(http::End{});
        for (int i = 0; i < 16; ++i) {
            auto next = run(service->next({id}), *io);
            if (!std::holds_alternative<m::Activity>(next))
                break;
        }
        check(io->request && io->request->body);
        std::cout << *io->request->body << '\n';
        check(std::holds_alternative<m::Joined>(
            run(service->close({id, m::GenerationDisposition::discard}), *io)));
        return 0;
    }
    if (corpus)
        return stream_corpus(*descriptor, shape, argc == 5);
    std::optional<std::string> baseline_body;
    for (bool annotated : {false, true}) {
        auto io = flux_foundry::make_lite_ptr<FixtureHttp>();
        io->observations.emplace_back(http::Head{200, {}, http::ReceivedFraming::bytes});
        io->observations.emplace_back(http::Chunk{std::string(spec.payload)});
        io->observations.emplace_back(http::End{});

        m::EndpointConfig config{
            "fixture", "offline",         "https://example.invalid/v1", {std::string(spec.shape)},
            {},        ir::Json::object()};
        auto service = std::unique_ptr<m::Service, decltype(descriptor->destroy)>(
            descriptor->create(config, {m::IoPort<m::HttpIo>(io)}), descriptor->destroy);
        check(bool(service));
        auto input = request_input();
        if (annotated)
            input["metadata"] = ir::Json{
                {"arbitrary_local_diagnostic", {{"revision", 42}, {"detail", "owner only"}}}};
        auto request = ir_test::take(ir::decode_request(std::move(input)));
        auto opened = run(service->generate({std::move(request), "assistant", false, 1000}), *io);
        check(std::holds_alternative<m::StreamOpened>(opened));
        auto id = std::get<m::StreamOpened>(opened).id;
        std::optional<ir::Json> response;
        for (unsigned i = 0; i < 16 && !response; ++i) {
            auto receipt = run(service->next({id}), *io);
            if (auto* completed = std::get_if<m::Completed>(&receipt)) {
                response.emplace(ir_test::take(ir::encode_response(&*completed->response.get())));
            } else {
                check(std::holds_alternative<m::Activity>(receipt));
            }
        }
        check(response && response->at("finish_reason") == "stop");
        check(response->at("message").at("parts") ==
              ir::Json::array({{{"kind", "text"}, {"text", "hello back"}}}));
        check(response->at("usage").at("input_tokens") == 3 &&
              response->at("usage").at("output_tokens") == 2);
        check(io->request && io->request->method == "POST" &&
              io->request->url == std::string("https://example.invalid") + std::string(spec.path));
        check(io->request->body && !io->request->chunk_body);
        if (baseline_body)
            check(*io->request->body == *baseline_body);
        else
            baseline_body = *io->request->body;
        auto body = ir_test::take(ir::parse_json(*io->request->body));
        auto expected_request = ir_test::take(ir::parse_json(spec.expected_request));
        if (body != expected_request)
            std::cerr << "unexpected fixture request: " << body.dump() << '\n';
        check(body == expected_request);
        check(std::holds_alternative<m::Joined>(run(service->close({id}), *io)));
        check(service->quiescent() && io->observations.empty() && !io->pending);
        service.reset();
    }
}
