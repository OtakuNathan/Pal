#include <pal_native/transfer.hpp>
#if __has_include(<flux_foundry/memory/inplace_t.h>)
#include <flux_foundry/memory/inplace_t.h>
#else
#include <memory/inplace_t.h>
#endif
#include <pal_native/loop_commands.hpp>
#include <pal_native/interop/posix/loader/credit.hpp>
#include <lease/lease.hpp>
#include <pal_native/json_write.hpp>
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

void check(bool value, std::source_location loc) {
    if (!value) {
        std::cerr << "offline shape check failed at line " << loc.line() << '\n';
        std::abort();
    }
}
#define CHECK(expr) check((expr), std::source_location::current())

struct FixtureHttp final {
    std::optional<http::Request> request;
    bool stream_fixture = false;
    std::deque<http::Observation> observations;
    flux_foundry::inplace_t<http::ReceiverPin> pending;
    http::Admission submit(http::Request value) noexcept {
        CHECK(!request);
        request.emplace(transfer::move(value));
        return http::RequestId{1};
    }
    http::NextAdmission next(http::RequestId id, http::ReceiverPin pin) noexcept {
        CHECK(id.value == 1 && request && pin && !pending);
        pending.emplace(transfer::move(pin));
        return http::NextAdmission::queued;
    }
    bool cancel(http::RequestId id) noexcept {
        CHECK(stream_fixture && id.value == 1 && request && !pending && !observations.empty());
        observations.clear();
        observations.emplace_back(http::Cancelled{});
        return true;
    }
    void deliver() {
        CHECK(pending && !observations.empty());
        auto pin = pending.steal();
        auto value = std::exchange(observations.front(), http::End{});
        observations.pop_front();
        transfer::move(pin).resume(transfer::move(value));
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
struct FixtureWireStorage final {
    std::size_t arenas = 0, max_arena = 0;
    http::UploadChunk seal(std::string bytes) {
        return http::Pool::seal_upload_text_chunk(transfer::move(bytes));
    }
    std::unique_ptr<http::UploadArena> reserve_upload(std::size_t size) {
        ++arenas;
        max_arena = std::max(max_arena, size);
        auto bytes = pal::native_v1::storage::try_array<char>(size);
        CHECK(bool(bytes));
        return pal::native_v1::storage::try_owner<http::UploadArena>(
            pal::native_v1::transfer::move(bytes), size);
    }
};

using HttpPort = flux_foundry::lite_ptr<FixtureHttp>;
using ServiceOwner = std::unique_ptr<m::Service, decltype(m::ModuleV1::destroy)>;
template <class R> struct Reply final {
    std::optional<R> result;
    LoopCommands<Reply> commands{lease::access::make_rw(*this)};
    void finish(portal::async_result<R> receipt) noexcept {
        CHECK(receipt.has_value() && !result);
        result.emplace(*transfer::move(receipt).value);
    }
    void start(lane::Invocation<R> invocation) {
        transfer::move(invocation)
            .start([route = commands.port()](portal::async_result<R> receipt) noexcept {
                route->template call<&Reply::finish>(transfer::move(receipt));
            });
    }
};
template <class R> R run(lane::Invocation<R> invocation, HttpPort io) {
    Reply<R> reply;
    reply.start(transfer::move(invocation));
    // Deliver only after next() returns, as on the non-reentrant owner loop.
    while (!reply.result)
        io->deliver();
    return std::exchange(reply.result, {}).value();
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
    CHECK(events.is_array());
    auto io = flux_foundry::make_lite_ptr<FixtureHttp>();
    io->stream_fixture = true;
    io->observations.emplace_back(http::Head{200, {}, http::ReceivedFraming::sse});
    for (auto event : events) {
        CHECK(event.is_object() && event.contains("data") && event.at("data").is_string());
        io->observations.emplace_back(http::SseEvent{
            event.value("event", std::string{}), {}, event.at("data").get<std::string>(), {}});
    }
    io->observations.emplace_back(http::End{});
    m::EndpointConfig config{"fixture", "fixture", "https://example.invalid/v1",
                             {shape},   {},        ir::Json::object()};
    if (stateless) {
        CHECK(shape == "gemini_interactions");
        wire_json::put(&config.model_options, "store", false);
    }
    auto service = std::unique_ptr<m::Service, decltype(descriptor.destroy)>(
        descriptor.create(config, {m::IoPort<m::HttpIo>(io)}), descriptor.destroy);
    CHECK(bool(service));
    auto opened = run(service->generate({ir_test::take(ir::decode_request(request_input())),
                                         "sdk-fixture", true, 1000}),
                      io);
    CHECK(std::holds_alternative<m::StreamOpened>(opened));
    auto id = std::get<m::StreamOpened>(opened).id;
    std::string text, reasoning;
    std::size_t tool_observations = 0, tool_commits = 0;
    ir::Json output;
    for (std::size_t i = 0; i < 32 + events.size() * 16 && output.is_null(); ++i) {
        auto value = run(service->next({id}), io);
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
            wire_json::replace(
                &output,
                {{"status", "completed"},
                 {"response", ir_test::take(ir::encode_response(&*completed->response.get()))}});
        else if (auto* failure = std::get_if<m::Failure>(&value))
            wire_json::replace(&output, {{"status", "failed"},
                                         {"kind", static_cast<int>(failure->kind)},
                                         {"extent", static_cast<int>(failure->extent)},
                                         {"diagnostic", failure->diagnostic},
                                         {"reported_output_tokens",
                                          failure->evidence.usage
                                              ? ir::Json(failure->evidence.usage->output_tokens)
                                              : ir::Json(nullptr)}});
        else
            CHECK(std::holds_alternative<m::Activity>(value) ||
                  std::holds_alternative<m::ItemCommitted>(value));
    }
    CHECK(output.is_object());
    wire_json::put(&output, "text", transfer::move(text));
    wire_json::put(&output, "reasoning", transfer::move(reasoning));
    wire_json::put(&output, "tool_observations", tool_observations);
    wire_json::put(&output, "tool_commits", tool_commits);
    CHECK((std::holds_alternative<m::Joined>(run(service->close({id}), io))));
    CHECK(service->quiescent() && io->observations.empty() && !io->pending);
    service.reset();
    std::cout << output.dump() << '\n';
    return 0;
}

std::string body_bytes(http::Request request) {
    if (request.body)
        return transfer::move(request).body.value();
    CHECK(bool(request.chunk_body));
    http::detail::UploadCursor cursor(*request.chunk_body);
    CHECK(cursor.status() == http::detail::UploadCode::ok);
    std::array<char, 257> block{};
    std::string text;
    text.reserve(cursor.size());
    while (auto bytes = cursor.read(block))
        text.append(block.data(), bytes);
    CHECK(text.size() == cursor.size());
    return text;
}

m::MarkerSelection fixture_paths(m::MarkerSelectionFacts facts) noexcept {
    std::vector<m::MarkerPath> paths;
    if (facts.stable)
        paths.push_back(*facts.stable);
    if (!facts.recent.empty() && facts.recent.back() != facts.stable)
        paths.push_back(facts.recent.back());
    std::sort(paths.begin(), paths.end());
    return {facts.stable, pal::native_v1::transfer::move(paths)};
}
struct PrefixCase {
    bool arena_expected{};
    bool rollover{};
    bool capped{};
    bool emit{};
    static PrefixCase growth(std::string_view mode) {
        return {.arena_expected = true,
                .rollover = true,
                .capped = mode == "capped" || mode == "emit-capped",
                .emit = mode.starts_with("emit-")};
    }
};
int responses_prefix_corpus(m::ModuleV1 descriptor, PrefixCase scenario, bool diagnostics) {
    constexpr auto strategy = m::CommonStrategy::bind<fixture_paths>();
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
    config.strategy.emplace(lease::access::make_ro(strategy));
    auto service = std::unique_ptr<m::Service, decltype(descriptor.destroy)>(
        descriptor.create(config,
                          {m::IoPort<m::HttpIo>(io), {}, m::IoPort<m::WireStorage>(storage)}),
        descriptor.destroy);
    CHECK(bool(service));
    auto seed = ir_test::take(ir::decode_request(request_input()));
    auto batch = [](std::string id, std::string text, ir::Region region) {
        ir::Message msg;
        msg.role = region == ir::Region::stable_system ? ir::Role::system : ir::Role::user;
        msg.message_id.assign(transfer::move(id));
        msg.prompt_region = region;
        msg.parts.emplace_back(ir::Text{transfer::move(text)});
        return ir_test::take(ir::NativeValues::seal_messages({transfer::move(msg)}));
    };
    auto add = [](ir::FrozenLeftRef parent, std::uint64_t revision, std::uint64_t epoch,
                  ir::MessageBatch segment) {
        return ir_test::take(ir::NativeValues::seal_left(
            {"prefix", std::to_string(epoch) + "/" + std::to_string(revision), revision, epoch},
            transfer::move(segment), transfer::move(parent)));
    };
    struct ResponseRun final {
        HttpPort io;
        ServiceOwner service;
        bool diagnostics;
        unsigned response_number{};
        auto receive(m::GenerateResult opened) {
            if (auto* error = std::get_if<m::Failure>(&opened))
                std::cerr << error->diagnostic << '\n';
            CHECK(std::holds_alternative<m::StreamOpened>(opened));
            auto id = std::get<m::StreamOpened>(opened).id;
            io->observations.emplace_back(
                http::Head{200,
                           {{"X-Request-Id", "req_fixture"}, {"X-Other", "never-log-fixture"}},
                           http::ReceivedFraming::bytes});
            std::string payload(fixtures[2].payload);
            if (diagnostics) {
                auto response = ir_test::take(ir::parse_json(payload));
                wire_json::put(&response, "id",
                               "fixture-response-" + std::to_string(++response_number));
                if (response_number == 2) {
                    wire_json::put(&response["usage"], "input_tokens_details",
                                   {{"cached_tokens", 0}, {"cache_write_tokens", 0}});
                    wire_json::put(&response, "prompt_cache_diagnostics",
                                   {{"type", "cache_miss"},
                                    {"reason", "tools_changed"},
                                    {"comparison_reusable_tokens", 42},
                                    {"cache_missed_tokens", 40},
                                    {"private", "never-log-fixture"}});
                }
                payload.assign(response.dump());
            }
            io->observations.emplace_back(http::Chunk{transfer::move(payload)});
            io->observations.emplace_back(http::End{});
            bool heartbeat = false;
            for (int i = 0; i < 16; ++i) {
                auto next = run(service->next({id}), io);
                heartbeat = std::holds_alternative<m::KeepaliveCompleted>(next);
                if (heartbeat || std::holds_alternative<m::Completed>(next))
                    break;
                if (auto* error = std::get_if<m::Failure>(&next))
                    std::cerr << error->diagnostic << '\n';
                CHECK(i < 15 && !std::holds_alternative<m::Failure>(next));
            }
            CHECK(bool(io->request));
            auto request = std::exchange(io->request, {});
            auto disposition =
                heartbeat ? m::GenerationDisposition::discard : m::GenerationDisposition::accept;
            auto closed = run(service->close({id, disposition}), io);
            if (auto* error = std::get_if<m::Failure>(&closed))
                std::cerr << error->diagnostic << '\n';
            CHECK(std::holds_alternative<m::Joined>(closed));
            return std::pair{transfer::move(request).value(),
                             std::get<m::Joined>(transfer::move(closed))};
        }
        auto send(m::Generate command) {
            return receive(run(service->generate(transfer::move(command)), io));
        }
    };
    ResponseRun sender{io, transfer::move(service), diagnostics};
    std::vector<ir::MessageSlice> snapshot;
    for (std::uint64_t i = 1; i <= 32; ++i) {
        auto part = batch("f" + std::to_string(i), "frozen bytes " + std::string(64, 'x') + " 中文",
                          i == 1 ? ir::Region::stable_system : ir::Region::settled_history);
        snapshot.push_back(ir_test::take(ir::MessageSlice::select(part, 0, 1)));
    }
    auto detached = ir_test::take(ir::NativeValues::seal_input(snapshot));
    auto initial = *seed.get();
    lease::access::make_rw(initial.frozen_input).assign(detached);
    initial.logical_scope_id.assign("pal:resident");
    lease::access::make_rw(initial.messages)
        .assign(batch("right", "ordinary R", ir::Region::active_input));
    auto gen = [](ir::Request message, std::string id) {
        return m::Generate{ir_test::take(ir::NativeValues::seal_request(transfer::move(message))),
                           transfer::move(id), true, 1000};
    };
    // The body fixture uses non-SSE completion, but prep need not stream to
    // exercise the marker and retained heartbeat wire.
    auto cmd = gen(initial, "ordinary-1");
    cmd.streaming = false;
    cmd.cache_scope.emplace(m::GenerationCacheScope{"turn", "turn", true});
    auto [original, joined] = sender.send(transfer::move(cmd));
    const auto original_bytes = body_bytes(original);
    CHECK(original.chunk_body &&
          original_bytes.find("prompt_cache_breakpoint") != std::string::npos);
    if (!diagnostics)
        CHECK((storage->arenas > 0) == scenario.arena_expected);

    auto grow_part = batch(
        "grow", std::string(scenario.rollover ? 5 * 1024 * 1024 + 333 : 320 * 1024, 'z') + " 中文",
        ir::Region::settled_history);
    snapshot.push_back(ir_test::take(ir::MessageSlice::select(grow_part, 0, 1)));
    lease::access::make_rw(initial.frozen_input)
        .assign(ir_test::take(ir::NativeValues::seal_input(snapshot)));
    auto grow = gen(initial, "ordinary-2");
    grow.streaming = false;
    if (diagnostics)
        grow.cache_scope.emplace(m::GenerationCacheScope{"turn", "turn", true});
    auto [next, joined_next] = sender.send(transfer::move(grow));
    CHECK(body_bytes(original) == original_bytes);
    CHECK(!scenario.arena_expected || storage->arenas >= 2);
    if (scenario.capped) {
        CHECK(storage->max_arena <= 4 * 1024 * 1024);
        CHECK(storage->max_arena == 4 * 1024 * 1024);
        CHECK(next.chunk_body && next.chunk_body->chunks.size() > 2);
    }
    const auto growth_allocations = storage->arenas;

    auto carrier = diagnostics ? joined_next.carrier : joined.carrier;
    CHECK(bool(carrier));
    auto [heartbeat, ignored_ping] =
        sender.receive(run(sender.service->prepare_keepalive({*carrier, 1000}), io));
    const auto ping = ir_test::take(ir::parse_json(body_bytes(heartbeat)));
    CHECK(ping.at("max_output_tokens") == 16 && !ping.contains("stream"));
    CHECK(body_bytes(heartbeat).find("Reply only with PING") != std::string::npos);
    if (diagnostics) {
        const auto compare = "comparison_response_id";
        auto first_options =
            ir_test::take(ir::parse_json(original_bytes)).at("prompt_cache_options");
        auto next_options =
            ir_test::take(ir::parse_json(body_bytes(next))).at("prompt_cache_options");
        CHECK(!first_options.contains(compare) && next_options.at(compare) == "fixture-response-1");
        next_options.erase(compare);
        CHECK(ping.at("prompt_cache_options") == next_options);
        auto refused = initial;
        ir::Message image;
        image.role = ir::Role::user;
        image.message_id.assign("sensitive-message-id");
        image.parts.emplace_back(
            ir::Image{"https://example.invalid/private?signature=never-log-fixture", "image/png"});
        lease::access::make_rw(refused.messages)
            .assign(ir_test::take(ir::NativeValues::seal_messages({transfer::move(image)})));
        auto rejected = run(sender.service->generate(gen(transfer::move(refused), "refusal")), io);
        auto error = std::get<m::Failure>(transfer::move(rejected));
        CHECK(error.extent == m::Extent::not_submitted &&
              error.diagnostic.find("part[0] kind=image source_bytes=") != std::string::npos);
        CHECK(error.diagnostic.find("never-log-fixture") == std::string::npos &&
              error.diagnostic.find("sensitive-message-id") == std::string::npos && !io->request);
    } else
        CHECK((body_bytes(heartbeat).find(std::string(128, 'z')) == std::string::npos));
    auto side = *seed.get();
    lease::access::make_rw(side.frozen_input).assign(detached);
    side.logical_scope_id.assign("side:fixture");
    lease::access::make_rw(side.messages)
        .assign(batch("btw", "private BTW", ir::Region::active_input));
    auto before = gen(side, "side-1");
    before.streaming = false;
    before.context.purpose = m::GenerationPurpose::side_question;
    auto [btw1, ignored] = sender.send(transfer::move(before));

    auto later =
        batch("later", "main advanced while BTW was suspended", ir::Region::settled_history);
    snapshot.push_back(ir_test::take(ir::MessageSlice::select(later, 0, 1)));
    lease::access::make_rw(initial.frozen_input)
        .assign(ir_test::take(ir::NativeValues::seal_input(transfer::move(snapshot))));
    auto intervening = gen(initial, "ordinary-during-btw");
    intervening.streaming = false;
    auto [interleave, ignored_main] = sender.send(transfer::move(intervening));
    if (!scenario.rollover || scenario.capped)
        CHECK(storage->arenas == growth_allocations);
    auto after = gen(side, "side-2");
    after.streaming = false;
    after.context.purpose = m::GenerationPurpose::side_question;
    auto [btw2, ignored_after] = sender.send(transfer::move(after));
    CHECK(body_bytes(btw1) == body_bytes(btw2));
    // Replacement represents a successfully published compact cut. The
    // Dialogue barrier and its failure semantics are not changed by this test.
    lease::access::make_rw(initial.frozen_input).assign(ir::FrozenInput{});
    lease::access::make_rw(initial.left)
        .assign(add({}, 1, 2, batch("summary", "compact summary", ir::Region::settled_history)));
    auto compacted = gen(initial, "ordinary-3");
    compacted.streaming = false;
    auto [replacement, ignored_compact] = sender.send(transfer::move(compacted));
    CHECK(body_bytes(original) == original_bytes);
    if (!scenario.rollover || scenario.emit)
        for (auto const* req :
             {&original, &next, &heartbeat, &btw1, &interleave, &btw2, &replacement})
            std::cout << body_bytes(*req) << '\n';
    CHECK(sender.service->quiescent());
    return 0;
}

int ordinary_prefix_corpus(m::ModuleV1 descriptor, Fixture spec, bool arena_expected) {
    const bool chat = spec.shape == "openai_completion";
    const bool gemini = spec.shape == "gemini_interactions";
    const bool anthropic = spec.shape == "anthropic_messages";
    CHECK(chat || gemini || anthropic);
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
    CHECK(bool(service));
    auto seed = ir_test::take(ir::decode_request(request_input()));
    auto range = [](std::string id, std::string text, ir::Role role, ir::Region region) {
        ir::Message msg;
        msg.role = role;
        msg.message_id.assign(transfer::move(id));
        msg.prompt_region = region;
        msg.parts.emplace_back(ir::Text{transfer::move(text)});
        auto part = ir_test::take(ir::NativeValues::seal_messages({transfer::move(msg)}));
        return ir_test::take(ir::MessageSlice::select(part, 0, 1));
    };
    auto gen = [seed, range, chat](ir::FrozenInput left, std::string id, std::string tail,
                                   bool side) {
        auto request = *seed.get();
        lease::access::make_rw(request.messages)
            .assign(ir_test::take(ir::NativeValues::seal_messages({})));
        lease::access::make_rw(request.frozen_input).assign(transfer::move(left));
        lease::access::make_rw(request.active_input)
            .assign(ir_test::take(ir::NativeValues::seal_active_input(
                {range(id, transfer::move(tail), ir::Role::user, ir::Region::active_input)})));
        request.logical_scope_id.assign(side ? "side:fixture" : "pal:resident");
        if (!chat)
            request.request_instructions.assign("per-request \"instructions\" 中文");
        m::Generate input{ir_test::take(ir::NativeValues::seal_request(transfer::move(request))),
                          id + "-response", false, 1000};
        if (side)
            input.context.purpose = m::GenerationPurpose::side_question;
        return input;
    };
    struct ShapeRun final {
        HttpPort io;
        ServiceOwner service;
        Fixture spec;
        auto send(m::Generate command, bool interrupt) {
            const auto opened = run(service->generate(transfer::move(command)), io);
            if (auto* error = std::get_if<m::Failure>(&opened))
                std::cerr << error->diagnostic << '\n';
            CHECK(std::holds_alternative<m::StreamOpened>(opened));
            auto id = std::get<m::StreamOpened>(opened).id;
            io->observations.emplace_back(http::Head{200, {}, http::ReceivedFraming::bytes});
            io->observations.emplace_back(http::Chunk{std::string(spec.payload)});
            io->observations.emplace_back(http::End{});
            if (interrupt) {
                io->stream_fixture = true;
                (void)run(service->next({id}), io); // lower request submitted, no model draft
                CHECK(bool(io->request));
                CHECK((std::holds_alternative<m::CancelSignalled>(run(service->cancel({id}), io))));
                CHECK((std::holds_alternative<m::Cancelled>(run(service->next({id}), io))));
                CHECK((std::holds_alternative<m::Joined>(run(service->close({id}), io))));
                io->stream_fixture = false;
            } else {
                for (int i = 0; i < 16; ++i) {
                    auto next = run(service->next({id}), io);
                    if (std::holds_alternative<m::Completed>(next))
                        break;
                    if (auto* failure = std::get_if<m::Failure>(&next))
                        std::cerr << failure->diagnostic << '\n';
                    CHECK(i < 15 && !std::holds_alternative<m::Failure>(next));
                }
                CHECK((std::holds_alternative<m::Joined>(
                    run(service->close({id, m::GenerationDisposition::discard}), io))));
            }
            CHECK(bool(io->request) && io->observations.empty());
            return *std::exchange(io->request, {});
        }
    };
    ShapeRun sender{io, transfer::move(service), spec};
    std::vector<ir::MessageSlice> slices;
    slices.push_back(
        range("system", "fixed rules　 ", ir::Role::system, ir::Region::stable_system));
    std::vector<http::Request> head_bodies;
    if (!chat) {
        auto first_system = ir_test::take(ir::NativeValues::seal_input(slices));
        head_bodies.push_back(
            sender.send(gen(first_system, "header-one", "only system one", false), false));
        slices.push_back(
            range("system2", "第二条 \"规则\"", ir::Role::system, ir::Region::stable_system));
        auto two_systems = ir_test::take(ir::NativeValues::seal_input(slices));
        head_bodies.push_back(
            sender.send(gen(two_systems, "header-two", "two fixed systems", false), false));
    }
    for (int i = 0; i < 32; ++i)
        slices.push_back(range("settled-" + std::to_string(i), "stable message 中文",
                               i % 2 ? ir::Role::assistant : ir::Role::user,
                               ir::Region::settled_history));
    slices.push_back(range("a", "未答的 A", ir::Role::user, ir::Region::settled_history));
    auto snapshot = ir_test::take(ir::NativeValues::seal_input(slices));
    auto original = sender.send(gen(snapshot, "b", "新的 B", false), false);
    const auto before = body_bytes(original);
    auto root = ir_test::take(ir::parse_json(before));
    auto rows = root.at(gemini ? "input" : "messages");
    if (gemini) {
        CHECK(rows.size() == 34 && rows.back().at("type") == "user_input");
        CHECK(rows[32].at("content")[0].at("text") == "未答的 A" &&
              rows[33].at("content")[0].at("text") == "新的 B");
        CHECK(root.at("system_instruction") ==
              "fixed rules　 \n\n第二条 \"规则\"\n\nper-request \"instructions\" 中文");
        CHECK(!root.contains("previous_interaction_id"));
    } else {
        CHECK(rows.size() == (anthropic ? 33 : 34) && rows.back().at("role") == "user");
        auto joined = rows.back().at("content");
        CHECK(joined.size() == 2 && joined[0].at("text") == "未答的 A" &&
              joined[1].at("text") == "新的 B");
        if (anthropic) {
            auto system = root.at("system");
            CHECK(system.size() == 3 && system[0].at("text") == "fixed rules　 " &&
                  system[1].at("text") == "第二条 \"规则\"" &&
                  system[2].at("text") == "per-request \"instructions\" 中文");
            CHECK(before.find("cache_control") == std::string::npos);
        }
    }
    CHECK((storage->arenas > 0) == arena_expected);
    auto cancelled = sender.send(gen(snapshot, "cancel-r", "interrupt this draft", false), true);
    auto repeated = sender.send(gen(snapshot, "b", "新的 B", false), false);
    CHECK(body_bytes(repeated) == before);
    auto side_before = sender.send(gen(snapshot, "side-r", "private BTW", true), false);

    if (!chat) {
        slices.push_back(
            range("warm-a", "closed reply", ir::Role::assistant, ir::Region::settled_history));
        slices.push_back(range("warm-u", "new user", ir::Role::user, ir::Region::settled_history));
        auto warmed = ir_test::take(ir::NativeValues::seal_input(slices));
        head_bodies.push_back(sender.send(gen(warmed, "warm-tail", "small append", false), false));
        CHECK(!arena_expected || storage->arenas >= 2);
    }
    const auto before_growth = storage->arenas;
    slices.push_back(range("big-assistant", std::string(360 * 1024, 'z'), ir::Role::assistant,
                           ir::Region::settled_history));
    if (!chat)
        slices.push_back(range("close-big", "seal the preceding message", ir::Role::user,
                               ir::Region::settled_history));
    auto long_left = ir_test::take(ir::NativeValues::seal_input(slices));
    auto grown =
        sender.send(gen(long_left, "new-r", "after the large committed reply", false), false);
    CHECK(!arena_expected || storage->arenas > before_growth);
    auto allocated = storage->arenas;
    slices.push_back(range("c", "未答的 C", ir::Role::user, ir::Region::settled_history));
    auto advanced =
        sender.send(gen(ir_test::take(ir::NativeValues::seal_input(transfer::move(slices))), "d",
                        "新的 D", false),
                    false);
    CHECK(storage->arenas == allocated);
    auto side_after = sender.send(gen(snapshot, "side-r", "private BTW", true), false);
    CHECK(body_bytes(side_before) == body_bytes(side_after));
    CHECK(body_bytes(original) == before);
    auto fresh = ir_test::take(ir::NativeValues::seal_input({range(
        "compact", "compact replacement", ir::Role::assistant, ir::Region::settled_history)}));
    auto replaced = sender.send(gen(fresh, "post-compact", "new epoch", false), false);
    CHECK(body_bytes(replaced).find("未答的 A") == std::string::npos);
    CHECK(body_bytes(original) == before);
    CHECK(sender.service->quiescent());
    for (auto it = head_bodies.begin(); it != head_bodies.end(); ++it)
        std::cout << body_bytes(*it) << '\n';
    for (auto const* request : {&original, &cancelled, &repeated, &side_before, &grown, &advanced,
                                &side_after, &replaced})
        std::cout << body_bytes(*request) << '\n';
    return 0;
}

int sealed_round_corpus(m::ModuleV1 descriptor, Fixture spec, PrefixCase scenario) {
    constexpr auto strategy = m::CommonStrategy::bind<fixture_paths>();
    const bool responses = spec.shape == "openai_response";
    m::EndpointConfig config{
        "fixture", "offline",         "http://127.0.0.1:1/v1", {std::string(spec.shape)},
        {},        ir::Json::object()};
    if (responses) {
        wire_json::replace(&config.model_options,
                           {{"cache_affinity", {{"kind", "key"}, {"profile", ""}}},
                            {"cache_marker_policy",
                             {{"mode", "explicit"}, {"gateway", false}, {"lookup_limit", 4}}},
                            {"response_keepalive", true}});
        config.strategy.emplace(lease::access::make_ro(strategy));
    }
    auto seed = ir_test::take(ir::decode_request(request_input()));
    auto make_message = [](ir::Role role, std::string id, ir::Region region) {
        ir::Message value;
        value.role = role;
        value.message_id.assign(transfer::move(id));
        value.prompt_region = region;
        return value;
    };
    auto slice = [](std::vector<ir::Message> messages) {
        auto batch = ir_test::take(ir::NativeValues::seal_messages(transfer::move(messages)));
        return ir_test::take(ir::MessageSlice::select(batch, 0, batch->size()));
    };
    auto text = [slice, make_message](ir::Role role, std::string id, ir::Region region,
                                      std::string value) {
        auto message = make_message(role, transfer::move(id), region);
        message.parts.emplace_back(ir::Text{transfer::move(value)});
        return slice({transfer::move(message)});
    };
    std::vector<ir::MessageSlice> history;
    history.push_back(text(ir::Role::system, "stable", ir::Region::stable_system, "rules 中文"));
    for (int row = 0; row < 12; ++row)
        history.push_back(text(row % 2 ? ir::Role::assistant : ir::Role::user,
                               "old-" + std::to_string(row), ir::Region::settled_history,
                               "settled-" + std::to_string(row)));
    auto frozen = ir_test::take(ir::NativeValues::seal_input(transfer::move(history)));
    auto seed_active = text(ir::Role::user, "turn-u", ir::Region::active_input, "current turn");
    auto interjection = text(ir::Role::user, "turn-u2", ir::Region::active_input, "插话");
    auto tail = text(ir::Role::user, "next-unsealed", ir::Region::active_input, "next round");
    auto corpus = [=](bool advertise_boundary) {
        auto io = flux_foundry::make_lite_ptr<FixtureHttp>();
        auto storage = flux_foundry::make_lite_ptr<FixtureWireStorage>();
        auto service = std::unique_ptr<m::Service, decltype(descriptor.destroy)>(
            descriptor.create(config,
                              {m::IoPort<m::HttpIo>(io), {}, m::IoPort<m::WireStorage>(storage)}),
            descriptor.destroy);
        CHECK(bool(service));
        struct RoundRun final {
            HttpPort io;
            ServiceOwner service;
            Fixture spec;
            ir::RequestRef seed;
            ir::FrozenInput frozen;
            bool responses;
            bool advertise_boundary;
            auto send(std::vector<ir::MessageSlice> r, std::string boundary, std::string id,
                      bool side) {
                auto req = *seed.get();
                lease::access::make_rw(req.messages)
                    .assign(ir_test::take(ir::NativeValues::seal_messages({})));
                lease::access::make_rw(req.frozen_input).assign(frozen);
                lease::access::make_rw(req.active_input)
                    .assign(ir_test::take(ir::NativeValues::seal_active_input(transfer::move(r))));
                req.logical_scope_id.assign(side ? "side:fixture" : "pal:resident");
                m::Generate gen{ir_test::take(ir::NativeValues::seal_request(transfer::move(req))),
                                transfer::move(id), false, 1000};
                if (responses && !side)
                    gen.cache_scope.emplace(
                        m::GenerationCacheScope{"same-user-turn", "same-user-turn", true});
                if (side)
                    gen.context.purpose = m::GenerationPurpose::side_question;
                if (advertise_boundary)
                    gen.context.sealed_round_through.assign(transfer::move(boundary));
                auto opened = run(service->generate(transfer::move(gen)), io);
                if (auto* error = std::get_if<m::Failure>(&opened))
                    std::cerr << error->diagnostic << '\n';
                CHECK(std::holds_alternative<m::StreamOpened>(opened));
                auto stream = std::get<m::StreamOpened>(opened).id;
                io->observations.emplace_back(http::Head{200, {}, http::ReceivedFraming::bytes});
                io->observations.emplace_back(http::Chunk{std::string(spec.payload)});
                io->observations.emplace_back(http::End{});
                for (int i = 0; i < 16; ++i) {
                    auto next = run(service->next({stream}), io);
                    if (std::holds_alternative<m::Completed>(next))
                        break;
                    CHECK(i < 15 && !std::holds_alternative<m::Failure>(next));
                }
                CHECK((std::holds_alternative<m::Joined>(
                    run(service->close({stream, responses ? m::GenerationDisposition::accept
                                                          : m::GenerationDisposition::discard}),
                        io))));
                CHECK(bool(io->request) && io->observations.empty());
                return *std::exchange(io->request, {});
            }
        };
        RoundRun sender{io,        transfer::move(service), spec, seed, frozen,
                        responses, advertise_boundary};
        std::vector<ir::MessageSlice> r{seed_active};
        std::vector<std::string> wire;
        auto before = sender.send(r, {}, "opening", false);
        wire.push_back(body_bytes(before));
        // Unknown boundaries are not an authorization to move bytes.
        wire.push_back(body_bytes(sender.send(r, "unverified", "opening", false)));
        CHECK(wire[0] == wire[1]);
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
            batch.push_back(transfer::move(assistant));
            std::string boundary;
            for (int j = 0; j < 3; ++j) {
                auto call = id + "-" + std::to_string(j);
                boundary.assign("result-" + call);
                auto tool = make_message(ir::Role::tool, boundary, ir::Region::active_history);
                ir::ToolResult result;
                result.call_id.assign(call);
                result.name.assign("fixture_tool");
                if (scenario.rollover && i == 1 && j == 1) {
                    // Force a single JSON item larger than the cap, including
                    // UTF-8 on both sides of the nominal chunk boundary.
                    result.content.reserve(5 * 1024 * 1024);
                    for (std::size_t k = 0; k < 900000; ++k)
                        result.content += "中文";
                } else
                    result.content.assign(i == 0 && j == 1 ? std::string(350 * 1024, 'z')
                                                           : "result " + call);
                tool.parts.emplace_back(transfer::move(result));
                batch.push_back(transfer::move(tool));
            }
            r.push_back(slice(transfer::move(batch)));
            if (i == 0)
                r.push_back(interjection);
            auto request = sender.send(r, boundary, "next-" + id, false);
            auto body = body_bytes(request);
            CHECK(body.find("result " + id + "-2") != body.npos);
            if (i == 0) {
                CHECK(body.find("插话") != body.npos);
                CHECK((storage->arenas > opened_arenas) ==
                      (advertise_boundary && scenario.arena_expected));
            }
            wire.push_back(transfer::move(body));
            if (i == 2) {
                auto unsealed = r;
                // The request still carries R; even a very large R must not
                // grow a committed arena before its own round is sealed.
                unsealed.push_back(text(ir::Role::user, "unsealed-large", ir::Region::active_input,
                                        std::string(2 * 1024 * 1024, 'x')));
                auto before_tail = storage->arenas;
                auto pending = body_bytes(
                    sender.send(transfer::move(unsealed), boundary, "pending-round", false));
                CHECK((pending.find(std::string(128, 'x')) != pending.npos));
                CHECK(storage->arenas == before_tail);
                wire.push_back(transfer::move(pending));
            }
            if (i == 1) {
                auto pinned = storage->arenas;
                auto side =
                    body_bytes(sender.send({seed_active, tail}, "next-unsealed", "side", true));
                CHECK(side.find("next round") != side.npos);
                CHECK(storage->arenas == pinned);
                wire.push_back(transfer::move(side));
            }
        }
        CHECK(body_bytes(before) == wire.front()); // arena rollover does not mutate the old pin
        if (scenario.capped)
            CHECK(storage->max_arena <= 4 * 1024 * 1024);
        CHECK(sender.service->quiescent());
        return wire;
    };
    auto held = corpus(false);
    auto promoted = corpus(true);
    CHECK(held == promoted);
    if (scenario.emit)
        for (auto it = promoted.begin(); it != promoted.end(); ++it)
            std::cout << *it << '\n';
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
    CHECK(corpus ? argc == 4 || (argc == 5 &&
                                 (responses_prefix || chat_prefix || round_prefix || rollover ||
                                  heartbeat_rollover || std::string_view(argv[4]) == "stateless"))
                 : argc == 3);
    auto shape = argv[corpus ? 2 : 1];
    auto path = argv[corpus ? 3 : 2];
    auto found = std::find_if(std::begin(fixtures), std::end(fixtures),
                              [shape](auto value) { return value.shape == shape; });
    CHECK(found != std::end(fixtures));
    auto spec = *found;
    // The caller supplies only CMake's exact built target; this is not a
    // general module loader. Destroy every module-owned value before dlclose.
    struct Image final {
        interop::Library handle;
        ~Image() {
            CHECK(handle.close());
        }
    };
    Image image{{path, RTLD_NOW | RTLD_LOCAL}};
    CHECK(bool(image.handle));
    auto entry = image.handle.entry<m::ModuleEntry>("pal_model_module_v1");
    CHECK(entry != nullptr);
    auto descriptor = entry();
    CHECK(descriptor && descriptor->version == m::module_abi &&
          descriptor->size == sizeof(m::ModuleV1) && descriptor->shape_id == spec.shape);
    CHECK(descriptor->create && descriptor->destroy);
    if (rollover) {
        std::string_view mode(argv[4]);
        return sealed_round_corpus(*descriptor, spec, PrefixCase::growth(mode));
    }
    if (heartbeat_rollover) {
        CHECK(spec.shape == "openai_response");
        std::string_view mode(argv[4]);
        return responses_prefix_corpus(*descriptor, PrefixCase::growth(mode), false);
    }
    if (round_prefix)
        return sealed_round_corpus(*descriptor, spec,
                                   {.arena_expected = std::string_view(argv[4]) == "arena"});
    if (responses_prefix) {
        CHECK(spec.shape == "openai_response");
        auto mode = std::string_view(argv[4]);
        return responses_prefix_corpus(*descriptor, {.arena_expected = mode == "arena"},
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
        CHECK(bool(service));
        auto input = request_input();
        wire_json::put(&input["policy"], "thinking_level", data.at("level"));
        wire_json::put(&input["policy"], "temperature", 0.3);
        auto opened =
            run(service->generate({ir_test::take(ir::decode_request(transfer::move(input))),
                                   "assistant", false, 1000}),
                io);
        CHECK(std::holds_alternative<m::StreamOpened>(opened));
        auto id = std::get<m::StreamOpened>(opened).id;
        io->observations.emplace_back(http::Head{200, {}, http::ReceivedFraming::bytes});
        io->observations.emplace_back(http::Chunk{std::string(spec.payload)});
        io->observations.emplace_back(http::End{});
        for (int i = 0; i < 16; ++i) {
            auto next = run(service->next({id}), io);
            if (!std::holds_alternative<m::Activity>(next))
                break;
        }
        CHECK(io->request && io->request->body);
        std::cout << *io->request->body << '\n';
        CHECK((std::holds_alternative<m::Joined>(
            run(service->close({id, m::GenerationDisposition::discard}), io))));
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
        CHECK(bool(service));
        auto input = request_input();
        if (annotated)
            wire_json::put(&input, "metadata",
                           ir::Json{{"arbitrary_local_diagnostic",
                                     {{"revision", 42}, {"detail", "owner only"}}}});
        auto request = ir_test::take(ir::decode_request(transfer::move(input)));
        auto opened =
            run(service->generate({transfer::move(request), "assistant", false, 1000}), io);
        CHECK(std::holds_alternative<m::StreamOpened>(opened));
        auto id = std::get<m::StreamOpened>(opened).id;
        std::optional<ir::Json> response;
        for (unsigned i = 0; i < 16 && !response; ++i) {
            auto receipt = run(service->next({id}), io);
            if (auto* completed = std::get_if<m::Completed>(&receipt)) {
                response.emplace(ir_test::take(ir::encode_response(&*completed->response.get())));
            } else {
                CHECK(std::holds_alternative<m::Activity>(receipt));
            }
        }
        CHECK(response && response->at("finish_reason") == "stop");
        CHECK((response->at("message").at("parts") ==
               ir::Json::array({{{"kind", "text"}, {"text", "hello back"}}})));
        CHECK(response->at("usage").at("input_tokens") == 3 &&
              response->at("usage").at("output_tokens") == 2);
        CHECK(io->request && io->request->method == "POST" &&
              io->request->url == std::string("https://example.invalid") + std::string(spec.path));
        CHECK(io->request->body && !io->request->chunk_body);
        if (baseline_body)
            CHECK(*io->request->body == *baseline_body);
        else
            baseline_body.emplace(*io->request->body);
        auto body = ir_test::take(ir::parse_json(*io->request->body));
        auto expected_request = ir_test::take(ir::parse_json(spec.expected_request));
        if (body != expected_request)
            std::cerr << "unexpected fixture request: " << body.dump() << '\n';
        CHECK(body == expected_request);
        CHECK((std::holds_alternative<m::Joined>(run(service->close({id}), io))));
        CHECK(service->quiescent() && io->observations.empty() && !io->pending);
        service.reset();
    }
}
