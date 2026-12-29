#include "pal_native/interop/posix/mapping.hpp"
#include "pal_native/drain.hpp"
#include <iomanip>
#define PAL_OFFICIAL_WIRE_VERIFY
#include "shape_validation.hpp"
#include "json_exchange.hpp"
#include "semantic_draft.hpp"
#include "completion_decoder.hpp"
#include "anthropic_decoder.hpp"
#include "responses_decoder.hpp"
#include "gemini_decoder.hpp"
#include "frozen_projection.hpp"
#include "anthropic_compact_proof.hpp"
#include <type_traits>
#include <cstdlib>
#include <chrono>
#include <cstdio>
#include <random>
#include <bit>
#include <ctime>
#include <source_location>
#include <iostream>
#include <iterator>
#if defined(__unix__) || defined(__APPLE__)
#include <sys/mman.h>
#include <unistd.h>
#endif
namespace wire_json = pal::native_v1::wire_json;
namespace transfer = pal::native_v1::transfer;
namespace m = pal::native_v1::model;
namespace s = m::shapes;
namespace ir = pal::native_v1::ir;
namespace http = pal::native_v1::http;
#define check(...) check_at((__VA_ARGS__), std::source_location::current())
void check_at(bool ok, std::source_location location) {
    if (!ok) {
        std::cerr << "shape validation check failed at line " << (location.line()) << "\n";
        std::abort();
    }
}
struct FrameSample {
    http::SseEvent event;
    template <class Decoder> auto feed(Decoder* decoder, m::EndpointConfig const* config) {
        return decoder->feed(config, &event);
    }
};
template <class Decoder>
auto feed_frame(Decoder* decoder, m::EndpointConfig const* config, http::SseEvent event) {
    return FrameSample{transfer::move(event)}.feed(decoder, config);
}
struct JsonSample {
    ir::Json value;
    auto identity(s::SemanticDraftCore* draft) {
        return draft->identity_result(&value);
    }
    auto dump() {
        return s::dump_wire(&value);
    }
};
auto draft_identity(s::SemanticDraftCore* draft, ir::Json value) {
    return JsonSample{transfer::move(value)}.identity(draft);
}
auto dump_sample(ir::Json value) {
    return JsonSample{transfer::move(value)}.dump();
}
struct Io final {
    std::optional<http::ReceiverPin> pending;
    unsigned refusals = 0, cancels = 0;
    http::Admission submit(http::Request) noexcept {
        return http::RequestId{1};
    }
    http::NextAdmission next(http::RequestId id, http::ReceiverPin pin) noexcept {
        check(id.value == 1 && bool(pin) && !pending);
        if (refusals) {
            --refusals;
            return http::NextAdmission::busy;
        }
        pending.emplace(transfer::move(pin));
        return http::NextAdmission::queued;
    }
    bool cancel(http::RequestId id) noexcept {
        check(id.value == 1);
        ++cancels;
        return true;
    }
    void emit(http::Observation value) {
        check(pending.has_value());
        auto pin = *std::exchange(pending, std::nullopt);
        transfer::move(pin).resume(transfer::move(value));
    }
};
m::CountResult decode(ir::Json value) noexcept {
    return s::decode_count_value(transfer::move(value), "input_tokens");
}
struct Settlement {
    std::optional<m::CountResult> result;
    s::JoinState state = s::JoinState::unresolved;
};
struct TestExchangeOwner {
    std::optional<s::JsonExchangeOwner> value;
    void start(http::RequestId id) {
        (*value)->start(id);
    }
    void resume(http::Observation observation) {
        (*value)->resume(transfer::move(observation));
    }
};
auto exchange(flux_foundry::lite_ptr<Io> io, Settlement* settled) {
    auto owner = std::make_unique<TestExchangeOwner>();
    auto complete = [settled](m::CountResult value, s::JoinState state) noexcept {
        check(!settled->result);
        settled->result.emplace(transfer::move(value));
        settled->state = state;
    };
    auto receiver = [route = owner.get()]() noexcept {
        return http::owned_receiver(
            [route](http::Observation value) noexcept { route->resume(transfer::move(value)); });
    };
    using Operation =
        s::JsonExchange<m::CountResult, decode, decltype(complete), decltype(receiver)>;
    auto slot = m::image::create<s::JsonExchangePort, Operation>(
        m::IoPort<m::HttpIo>(transfer::move(io)), transfer::move(complete),
        transfer::move(receiver));
    check(bool(slot));
    owner->value.emplace(transfer::move(slot));
    return owner;
}
namespace rw = s::responses_wire;
void responses_parser_contract() {
    auto parse = [](std::string_view v) { return rw::parse(v); };
    // The tag may appear last, keys can be escaped, and envelope extensions
    // remain admitted without affecting the generated required-field rules.
    auto value = parse(
        R"({"delta":"hi \uD83C\uDF31","item_id":"m","output_index":0,"content_index":1,"extension":{"list":[null,1,{"x":true}]},"sequence_number":17,"t\u0079pe":"response.output_text.delta"})");
    auto* event = std::get_if<rw::Event>(&value);
    check(event && event->kind == rw::Kind::text_delta &&
          event->name == "response.output_text.delta" && event->sequence == 17 &&
          event->item_id == "m" && event->output == 0 && event->content == 1 &&
          event->delta == "hi 🌱");
    for (
        auto invalid :
        {R"({"type":"response.output_text.delta","output_index":0,"content_index":0})",
         R"({"type":"response.output_text.delta","output_index":0,"content_index":0,"delta":null})",
         R"({"type":"response.output_text.delta","output_index":0,"content_index":0,"delta":{}})",
         R"({"type":"response.output_text.delta","output_index":-1,"content_index":0,"delta":"hi"})",
         R"({"type":"response.output_text.delta","output_index":0.0,"content_index":0,"delta":"hi"})",
         R"({"type":"response.output_text.delta","output_index":9223372036854775808,"content_index":0,"delta":"hi"})",
         R"({"type":"response.output_text.delta","output_index":0,"content_index":0,"delta":"hi","item_id":{}})",
         R"({"type":"response.output_text.delta","output_index":0,"content_index":0,"delta":"hi","sequence_number":false})",
         R"({"type":"response.output_text.delta","output_index":0,"content_index":0,"delta":"hi","d\u0065lta":"dup"})",
         R"({"type":"response.output_text.delta","output_index":0,"content_index":0,"delta":"hi","extension":[{"x":1,"x":2}]})",
         R"({"type":"response.output_text.delta","output_index":0,"content_index":0,"delta":"\uD800"})",
         R"({"type":"response.output_text.delta","output_index":0,"content_index":0,"delta":"hi"} {})",
         R"({"type":"response.output_text.delta","output_index":0,"content_index":0,"delta":"hi","unknown":1,"unknown":2})",
         R"({"type":"response.output_text.delta.extra","output_index":0,"content_index":0,"delta":"hi"})",
         R"({"type":"response.output_item.added","output_index":0,"item":[]})",
         R"({"type":"response.created","response":null})", R"([])", R"(null)", R"({"type":42})"})
        check(std::holds_alternative<ir::Error>(parse(invalid)));
    std::string nul = R"({"type":"error"})";
    nul.push_back('\0');
    check(std::holds_alternative<ir::Error>(parse(nul)));
    std::string deep = R"({"type":"error","extra":)";
    deep.append(128, '[');
    deep += "null";
    deep.append(128, ']');
    deep += '}';
    auto depth = parse(deep);
    check(std::holds_alternative<ir::Error>(depth) &&
          std::get<ir::Error>(depth).kind == ir::ErrorKind::limit);
    auto complex = parse(
        R"({"item":{"id":"x","type":"function_call","arguments":{"q":[1,2]}},"output_index":0,"type":"response.output_item.added"})");
    auto* item = std::get_if<rw::Event>(&complex);
    check(item && item->kind == rw::Kind::item_added &&
          item->payload.at("arguments").at("q").at(1) == 2);
}
namespace aw = s::anthropic_wire;
namespace gw = s::gemini_wire;
namespace cw = s::completion_wire;
void three_parser_contract() {
    auto anthropic = aw::parse(
        R"({"delta":{"text":"hi \uD83C\uDF31","type":"text_delta","empty":[],"null":null},"index":7,"extension":{"k":[1,{"x":2}]},"t\u0079pe":"content_block_delta"})");
    auto* a = std::get_if<aw::Event>(&anthropic);
    check(a && a->kind == aw::Kind::block_delta && a->delta_kind == aw::DeltaKind::text &&
          a->index == 7 && a->text == "hi 🌱");
    auto metadata = aw::parse(
        R"({"type":"message_delta","delta":{"stop_reason":null,"stop_sequence":null,"future":{}},"usage":{"output_tokens":3}})");
    auto* am = std::get_if<aw::Event>(&metadata);
    check(am && !am->stop_reason && am->usage.at("output_tokens") == 3);
    auto evidence = aw::parse(
        R"({"type":"message_delta","delta":{},"content":null,"id":"outer","sequence_number":3,
                               "response":{"id":"nested"},"usage":{"output_tokens":9},"prompt_cache_diagnostics":{"reason":"x"}})");
    auto* receipt = std::get_if<aw::Event>(&evidence);
    check(receipt && receipt->sequence == 3 && receipt->identity.generation == "outer" &&
          receipt->nested.at("id") == "nested" && receipt->usage.at("output_tokens") == 9 &&
          receipt->diagnostics.at("reason") == "x");
    auto block = aw::parse(
        R"({"content_block":{"type":"tool_use","id":"x","name":"f","input":{"a":[1,2]}},"index":0,"type":"content_block_start"})");
    auto* ab = std::get_if<aw::Event>(&block);
    check(ab && ab->payload.at("input").at("a").at(1) == 2);
    for (
        auto bad :
        {R"({"type":"content_block_delta","index":0,"delta":{"type":"text_delta"}})",
         R"({"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":null}})",
         R"({"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"x","future":false}})",
         R"({"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"x","future":""}})",
         R"({"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"x","future":[null]}})",
         R"({"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"x","t\u0065xt":"duplicate"}})",
         R"({"type":"content_block_delta","index":-1,"delta":{"type":"text_delta","text":"x"}})",
         R"({"type":"content_block_delta","index":9223372036854775808,"delta":{"type":"text_delta","text":"x"}})",
         R"({"type":"message_delta","delta":{"stop_reason":7}})",
         R"({"type":"message_start","message":{"content":[],"duplicate":1,"duplicate":2}})",
         R"({"type":"ping","extra":{"x":1,"x":2}})", R"({"type":"content_block_delta.extra"})",
         R"([])"})
        check(std::holds_alternative<ir::Error>(aw::parse(bad)));

    auto gemini = gw::parse(
        R"({"delta":{"text":"hi \uD83C\uDF31","type":"text","empty":{}},"index":3,"event\u005ftype":"step.delta"})");
    auto* g = std::get_if<gw::Event>(&gemini);
    check(g && g->kind == gw::Kind::step_delta && g->delta_kind == gw::DeltaKind::text &&
          g->index == 3 && g->text == "hi 🌱");
    auto summary = gw::parse(
        R"({"event_type":"step.delta","delta":{"content":{"type":"text","text":"thought","extra":null},"type":"thought_summary"},"index":1})");
    auto* gs = std::get_if<gw::Event>(&summary);
    check(gs && gs->delta_kind == gw::DeltaKind::summary &&
          gs->payload.dump() == R"({"type":"text","text":"thought","extra":null})");
    auto bare = gw::parse(R"({"event_type":null,"status":"completed","steps":[]})");
    check(std::get<gw::Event>(bare).kind == gw::Kind::bare);
    for (
        auto bad :
        {R"({"event_type":"step.delta","index":0,"delta":{"type":"text","text":0}})",
         R"({"event_type":"step.delta","index":0,"delta":{"type":"text","text":"x","unused":0}})",
         R"({"event_type":"step.delta","index":0,"delta":{"type":"text","text":"x","unused":""}})",
         R"({"event_type":"step.delta","index":0,"delta":{"type":"text","text":"x","unused":{"empty":null}}})",
         R"({"event_type":"step.delta","index":0,"delta":{"type":"text","text":"x","unused":[],"unused":[]}})",
         R"({"event_type":"step.delta","index":0.0,"delta":{"type":"text","text":"x"}})",
         R"({"event_type":"step.delta","index":0,"delta":{"type":"thought_summary","content":[]}})",
         R"({"event_type":"interaction.created","interaction":{"id":"one","id":"two"}})",
         R"({"event_type":"step.delta","index":0,"delta":{"type":"text","text":"\uD800"}})",
         R"({"event_type":false})"})
        check(std::holds_alternative<ir::Error>(gw::parse(bad)));

    auto completion = cw::parse(
        R"({"choices":[{"delta":{"future":[],"content":"hello","unused":null,"reasoning_content":null,"role":"assistant","object":{}},"index":0,"finish_reason":"stop"}],"id":"g","model":"m","usage":{"prompt_tokens":5},"extra":{"a":[1,2]}})");
    auto* c = std::get_if<cw::Event>(&completion);
    check(c && c->choice_present && c->identity.generation == "g" && c->identity.model == "m" &&
          c->finish == cw::FinishKind::stop && c->delta && c->delta->assistant_role &&
          c->delta->content.kind == cw::TextKind::text && c->delta->content.value == "hello" &&
          c->delta->reasoning.kind == cw::TextKind::null &&
          c->delta->extras.dump() == R"({"future":[],"unused":null,"object":{}})" &&
          c->usage.at("prompt_tokens") == 5);
    auto calls = cw::parse(
        R"({"choices":[{"delta":{"tool_calls":[{"index":0,"id":"c","function":{"arguments":"{\"x\":1}"}}]}}]})");
    auto* cc = std::get_if<cw::Event>(&calls);
    check(cc && cc->delta && cc->delta->tool_calls_present &&
          cc->delta->tool_calls.at(0).at("function").at("arguments") == R"({"x":1})");
    auto e = cw::parse(R"({"choices":[null,{}],"id":false,"error":{"message":"provider error"}})");
    check(std::get<cw::Event>(e).provider_error); // provider error retains precedence
    auto usage = cw::parse(R"({"choices":[],"usage":{"prompt_tokens":7}})");
    check(!std::get<cw::Event>(usage).choice_present);
    for (auto bad : {R"({})",
                     R"({"choices":null})",
                     R"({"choices":[null]})",
                     R"({"choices":[{},{}]})",
                     R"({"choices":[{"index":null}]})",
                     R"({"choices":[{"index":1}]})",
                     R"({"choices":[{"message":null}]})",
                     R"({"choices":[{"delta":[]} ]})",
                     R"({"choices":[{"delta":{"role":false}}]})",
                     R"({"choices":[{"delta":{"content":"ok","content":"duplicate"}}]})",
                     R"({"choices":[{"delta":{"reasoning_content":false}}]})",
                     R"({"choices":[{"delta":{"content":"ok","future":false}}]})",
                     R"({"choices":[{"delta":{"content":"ok","future":""}}]})",
                     R"({"choices":[{"delta":{"content":"ok","future":[null]}}]})",
                     R"({"choices":[{"delta":{"content":"ok","future":{},"future":{}}}]})",
                     R"({"choices":[{"delta":{"tool_calls":[{"id":"c","id":"dup"}]}}]})",
                     R"({"choices":[{"finish_reason":"future"}]})",
                     R"({"choices":[],"provider":42})",
                     R"({"choices":[],"extra":{"x":1,"x":2}})",
                     R"({"error":{},"choices":[{},{"x":1,"x":2}]})",
                     R"({"choices":[],"ch\u006fices":[]})"})
        check(std::holds_alternative<ir::Error>(cw::parse(bad)));
}
void legacy_extension_contract() {
    // Compare the new field admission directly with the former DOM predicate.
    // In nlohmann, an empty string is still a primitive and does not satisfy
    // Json::empty(); retain the previous contract rather than guessing from
    // the spelling of an empty value.
    for (auto raw : {"null", "false", "true", "0", "1.5", "\"\"", "\"x\"", "[]", "{}", "[null]",
                     "{\"x\":null}"}) {
        auto value = ir::parse_json(raw);
        check(std::holds_alternative<ir::Json>(value));
        ir::Json delta = {
            {"text", "x"}, {"type", "text_delta"}, {"future", std::get<ir::Json>(value)}};
        const auto permitted = !s::require_fields_result(&delta, {"text", "type"});
        ir::Json a = {{"type", "content_block_delta"}, {"index", 0}, {"delta", delta}};
        check(std::holds_alternative<aw::Event>(aw::parse(a.dump())) == permitted);
        wire_json::replace(&delta["type"], "text");
        ir::Json g = {{"event_type", "step.delta"}, {"index", 0}, {"delta", delta}};
        check(std::holds_alternative<gw::Event>(gw::parse(g.dump())) == permitted);
        ir::Json cdelta = {{"content", "x"}, {"future", std::get<ir::Json>(transfer::move(value))}};
        ir::Json c = {{"choices", ir::Json::array({{{"delta", cdelta}}})}};
        check(std::holds_alternative<cw::Event>(cw::parse(c.dump())) == permitted);
    }
}
using ScanMode = ir::JsonScanMode;
constexpr std::array scanner_modes{ScanMode::reference, ScanMode::scalar, ScanMode::scalar_batch,
                                   ScanMode::avx2,      ScanMode::avx512, ScanMode::neon,
                                   ScanMode::automatic};
constexpr std::array scanner_names{"reference", "scalar", "scalar_batch", "avx2",
                                   "avx512",    "neon",   "automatic"};
bool equal_wire(aw::Event const* a, aw::Event const* b) {
    return a->kind == b->kind && a->name == b->name && a->index == b->index &&
           a->payload.dump() == b->payload.dump() && a->usage.dump() == b->usage.dump() &&
           a->delta_kind == b->delta_kind && a->text == b->text &&
           a->stop_reason == b->stop_reason && a->report_payload == b->report_payload &&
           a->diagnostics.dump() == b->diagnostics.dump() && a->nested.dump() == b->nested.dump() &&
           a->sequence == b->sequence && a->identity.generation == b->identity.generation &&
           a->identity.model == b->identity.model && a->identity.provider == b->identity.provider &&
           a->identity.tier == b->identity.tier;
}
bool equal_wire(gw::Event const* a, gw::Event const* b) {
    return a->kind == b->kind && a->name == b->name && a->index == b->index &&
           a->payload.dump() == b->payload.dump() && a->delta_kind == b->delta_kind &&
           a->text == b->text;
}
bool equal_wire(cw::Event const* a, cw::Event const* b) {
    if (a->provider_error != b->provider_error || a->choice_present != b->choice_present ||
        a->identity.generation != b->identity.generation ||
        a->identity.model != b->identity.model || a->identity.tier != b->identity.tier ||
        a->identity.provider != b->identity.provider || a->usage.dump() != b->usage.dump() ||
        a->finish != b->finish || bool(a->delta) != bool(b->delta))
        return false;
    if (!a->delta)
        return true;
    auto const* x = &*a->delta;
    auto const* y = &*b->delta;
    return x->assistant_role == y->assistant_role && x->reasoning.kind == y->reasoning.kind &&
           x->reasoning.value == y->reasoning.value && x->content.kind == y->content.kind &&
           x->content.value == y->content.value && x->tool_calls_present == y->tool_calls_present &&
           x->tool_calls.dump() == y->tool_calls.dump() && x->extras.dump() == y->extras.dump();
}
template <class Event, class Parse> void compare_shape_modes(std::string_view wire, Parse parse) {
    auto reference = parse(wire, ScanMode::reference);
    for (auto mode : scanner_modes) {
        if (!ir::json_scan_available(mode) || mode == ScanMode::reference)
            continue;
        auto actual = parse(wire, mode);
        auto* a = std::get_if<Event>(&reference);
        auto* b = std::get_if<Event>(&actual);
        if ((a == nullptr) != (b == nullptr) || (a && !equal_wire(a, b))) {
            std::cerr << "shape scanner parity mismatch mode=" << (int(mode))
                      << " bytes=" << (wire.size()) << "\n";
            std::abort();
        }
    }
}
void three_scanner_contract() {
    std::mt19937 rng(9031);
    auto compare = [](std::string_view wire) {
        compare_shape_modes<aw::Event>(wire, [](std::string_view input, ir::JsonScanMode mode) {
            return aw::parse(input, mode);
        });
        compare_shape_modes<gw::Event>(wire, [](std::string_view input, ir::JsonScanMode mode) {
            return gw::parse(input, mode);
        });
        compare_shape_modes<cw::Event>(wire, [](std::string_view input, ir::JsonScanMode mode) {
            return cw::parse(input, mode);
        });
    };
    constexpr std::array samples{
        std::string_view(
            R"({"type":"content_block_delta","index":0,"delta":{"text":"hello \uD83C\uDF31","type":"text_delta"},"other":[1,{"x":null}]})"),
        std::string_view(
            R"({"type":"message_delta","delta":{"stop_reason":"end_turn"},"sequence_number":7,"content":null,"id":"outer",
                         "response":{"id":"nested","usage":{"input_tokens":"1_0","cache_read_input_tokens":2}},
                         "usage":{"output_tokens":3},"prompt_cache_diagnostics":{"reason":"fixture"}})"),
        std::string_view(
            R"({"type":"message_start","message":{"id":"nested","role":"assistant","content":[],"usage":{"input_tokens":10}},
                         "usage":{"cache_read_input_tokens":12}})"),
        std::string_view(
            R"({"event_type":"step.delta","index":1,"delta":{"type":"thought_summary","content":{"type":"text","text":"thinking"}}})"),
        std::string_view(
            R"({"id":"g","choices":[{"delta":{"content":"hello","reasoning_content":null,"extra":[]},"finish_reason":"stop"}],"usage":{"prompt_tokens":3}})"),
        std::string_view(
            R"({"choices":[{"delta":{"tool_calls":[{"index":0,"function":{"arguments":"{\"x\":1}"}}]}}]})"),
    };
    for (auto sample : samples) {
        compare(sample);
        for (unsigned i = 0; i < 150; ++i) {
            auto malformed = std::string(sample);
            auto offset = rng() % malformed.size();
            malformed[offset] = static_cast<char>(rng() & 255);
            compare(malformed);
            compare(sample.substr(0, rng() % sample.size()));
        }
    }
    // Semantic shape failures do not bypass lexical bounds even in ignored
    // provider extensions or additional choice values.
    std::string deep = R"({"choices":[{},)";
    deep.append(128, '[');
    deep += "null";
    deep.append(128, ']');
    deep += "]}";
    auto result = cw::parse(deep);
    check(std::holds_alternative<ir::Error>(result) &&
          std::get<ir::Error>(result).kind == ir::ErrorKind::limit);
    compare(deep);
    std::string raw = R"({"type":"ping"})";
    raw.push_back('\0');
    compare(raw);
    check(std::holds_alternative<ir::Error>(aw::parse(raw)));
}

bool equal_events(ir::Result<rw::Event> const* a, ir::Result<rw::Event> const* b) {
    auto* x = std::get_if<rw::Event>(a);
    auto* y = std::get_if<rw::Event>(b);
    if (!x || !y)
        return !x && !y; // doubly-invalid inputs may fail at different earliest checks
    return x->kind == y->kind && x->name == y->name && x->sequence == y->sequence &&
           x->item_id == y->item_id && x->output == y->output && x->content == y->content &&
           x->summary == y->summary && x->delta == y->delta && x->text == y->text &&
           x->arguments == y->arguments && x->payload == y->payload;
}
void compare_dom_scanners(std::string_view wire) {
    auto expected = ir::parse_json(wire, ScanMode::reference);
    for (auto mode : scanner_modes) {
        if (!ir::json_scan_available(mode) || mode == ScanMode::reference)
            continue;
        auto actual = ir::parse_json(wire, mode);
        auto* a = std::get_if<ir::Json>(&expected);
        auto* b = std::get_if<ir::Json>(&actual);
        if ((a == nullptr) != (b == nullptr) || (a && (*a != *b || a->dump() != b->dump()))) {
            std::cerr << "canonical DOM scanner parity mismatch mode=" << (int(mode))
                      << " bytes=" << (wire.size()) << "\n";
            std::abort();
        }
    }
}
void compare_scanners(std::string_view wire) {
    compare_dom_scanners(wire);
    auto expected = rw::parse(wire, ScanMode::reference);
    for (auto mode : scanner_modes) {
        if (!ir::json_scan_available(mode) || mode == ScanMode::reference)
            continue;
        auto actual = rw::parse(wire, mode);
        if (!equal_events(&expected, &actual)) {
            std::cerr << "scanner parity mismatch mode=" << (int(mode))
                      << " bytes=" << (wire.size()) << "\n";
            std::abort();
        }
    }
}
struct TokenTrace final {
    struct Token {
        unsigned kind;
        std::uint64_t bits = 0;
        std::string text;
        bool matches(Token const* other) const {
            return kind == other->kind && bits == other->bits && text == other->text;
        }
    };
    std::vector<Token> tokens;
    bool matches(decltype(tokens) const* expected) const {
        if (tokens.size() != expected->size())
            return false;
        for (std::size_t i = 0; i < tokens.size(); ++i)
            if (!tokens[i].matches(&expected->at(i)))
                return false;
        return true;
    }
    bool add(unsigned kind) {
        return add(kind, 0, {});
    }
    bool add(unsigned kind, std::uint64_t bits) {
        return add(kind, bits, {});
    }
    bool add(unsigned kind, std::uint64_t bits, std::string text) {
        tokens.push_back({kind, bits, transfer::move(text)});
        return true;
    }
    bool null() {
        return add(0);
    }
    bool boolean(bool v) {
        return add(1, v);
    }
    bool number_integer(std::int64_t v) {
        return add(2, static_cast<std::uint64_t>(v));
    }
    bool number_unsigned(std::uint64_t v) {
        return add(3, v);
    }
    bool number_float(double v, std::string_view lexical) {
        return add(4, std::bit_cast<std::uint64_t>(v), std::string(lexical));
    }
    bool string(std::string v) {
        return add(5, 0, transfer::move(v));
    }
    bool start_object(std::size_t) {
        return add(6);
    }
    bool key(std::string v) {
        return add(7, 0, transfer::move(v));
    }
    bool end_object() {
        return add(8);
    }
    bool start_array(std::size_t) {
        return add(9);
    }
    bool end_array() {
        return add(10);
    }
    ir::Status error() const noexcept {
        return {};
    }
};
void compare_tokens(std::string_view wire) {
    compare_dom_scanners(wire);
    TokenTrace expected;
    auto reference = ir::scan_json(wire, lease::access::make_rw(expected), ScanMode::reference);
    for (auto mode : scanner_modes) {
        if (!ir::json_scan_available(mode) || mode == ScanMode::reference)
            continue;
        TokenTrace actual;
        auto result = ir::scan_json(wire, lease::access::make_rw(actual), mode);
        if (bool(reference) != bool(result) || (!reference && !actual.matches(&expected.tokens))) {
            std::cerr << "JSON token parity mismatch mode=" << (int(mode))
                      << " bytes=" << (wire.size()) << "\n";
            std::abort();
        }
    }
}
// A rejected block must expose precisely the same token prefix and
// diagnostic as the scalar grammar, even if another string shares it.
void compare_utf8_block(std::string_view wire) {
    TokenTrace expected;
    auto reference = ir::scan_json(wire, lease::access::make_rw(expected), ScanMode::scalar);
    for (auto mode : {ScanMode::avx512, ScanMode::neon, ScanMode::automatic}) {
        if (!ir::json_scan_available(mode))
            continue;
        TokenTrace actual;
        auto result = ir::scan_json(wire, lease::access::make_rw(actual), mode);
        check(bool(result) == bool(reference));
        if (result)
            check(result->kind == reference->kind && result->diagnostic == reference->diagnostic);
        check(actual.matches(&expected.tokens));
    }
}
void utf8_block_contract() {
    // Exercise all lead/second-byte pairs, including C0/C1, overlong
    // sequences, UTF-16 surrogates and code points above U+10FFFF.
    for (unsigned offset : {8u, 61u, 62u, 63u, 64u}) {
        auto prefix = std::string("[1,\"") + std::string(offset - 4, 'x');
        for (unsigned lead = 128; lead <= 255; ++lead) {
            for (unsigned next = 0; next <= 255; ++next) {
                auto wire = prefix;
                wire += static_cast<char>(lead);
                wire += static_cast<char>(next);
                if (lead >= 0xe0)
                    wire += '\x80';
                if (lead >= 0xf0)
                    wire += '\x80';
                wire += "你好🌱\",true]";
                compare_utf8_block(wire);
            }
        }
    }
    for (unsigned n = 0; n < 64; ++n) {
        std::string wire = "[\"" + std::string(n, 'x');
        auto first = wire.size();
        for (unsigned i = 0; i < 18; ++i)
            wire += "é中🌱";
        auto end = wire.size();
        wire += R"(\n\"\\尾","下一条"])";
        compare_utf8_block(wire);
        for (auto pos = first; pos < end; ++pos) {
            for (unsigned byte : {0x22u, 0x5cu, 0x7fu, 0x80u, 0xbfu, 0xe0u, 0xffu}) {
                auto broken = wire;
                broken[pos] = static_cast<char>(byte);
                compare_utf8_block(broken);
            }
        }
        compare_utf8_block("\"" + std::string(128, '\x80') + "\"");
    }
}
void response_scanner_contract() {
#if defined(__aarch64__) && defined(__ARM_NEON) && !defined(__AARCH64EB__)
    check(ir::json_scan_available(ScanMode::neon));
#else
    check(!ir::json_scan_available(ScanMode::neon));
    TokenTrace unavailable;
    auto refusal = ir::scan_json("{}", lease::access::make_rw(unavailable), ScanMode::neon);
    check(refusal && refusal->kind == ir::ErrorKind::schema && unavailable.tokens.empty());
#endif
    utf8_block_contract();
    for (
        auto wire :
        {std::string_view(
             R"({"a":[null,true,false,0,-0,1,-1,18446744073709551615,-9223372036854775808,1.0,1e+06,-0.0,5e-324,1e-400,18446744073709551616]})"),
         std::string_view(R"(["\u0000","\uD83C\uDF31","a\\b\r\n\t\f\b\/\"","你好","🌱"])"),
         std::string_view(R"({"a":1e400})"), std::string_view(R"({ "a": 01 })"),
         std::string_view(R"([1,])"), std::string_view(R"([1e,2])"),
         std::string_view(R"({ "a": "\uD800" })"), std::string_view(R"({"a":1} {})"),
         std::string_view(R"({"a":"\uDC00"})"), std::string_view("\xef\xbb\xbf [1,2]"),
         std::string_view(" \xef\xbb\xbf {}")})
        compare_tokens(wire);
    std::mt19937 rng(0x70616c);
    std::array<std::string_view, 10> fragments{"a",  " ",  "\n",   "\r", "\t",
                                               "\\", "\"", "你好", "🌱", std::string_view("\0", 1)};
    for (unsigned i = 0; i < 1400; ++i) {
        std::string delta;
        auto count = rng() % 220;
        for (unsigned j = 0; j < count; ++j)
            delta += fragments[rng() % fragments.size()];
        ir::Json event = {{"delta", delta},
                          {"output_index", rng() % 16},
                          {"content_index", rng() % 3},
                          {"item_id", "item"},
                          {"sequence_number", i},
                          {"extra", {{"arr", ir::Json::array({1, nullptr, true, 1.25})}}},
                          {"type", "response.output_text.delta"}};
        auto wire = event.dump(-1, ' ', i % 2);
        wire.insert(0, i % 64, ' ');
        compare_scanners(wire);
        // Keep invalid-UTF8, truncated-token and structural mutations in the
        // domain of the reference grammar as well as the shape contract.
        if (!wire.empty()) {
            auto mutated = wire;
            auto index = rng() % mutated.size();
            mutated[index] = static_cast<char>(rng() % 256);
            compare_scanners(mutated);
            compare_scanners(std::string_view(wire).substr(0, rng() % wire.size()));
        }
    }
    // Every boundary offset, including escaped surrogate pairs, quotes and
    // multibyte UTF-8 straddling the classifier's 64-byte batch.
    for (unsigned n = 0; n < 130; ++n) {
        std::string wire =
            "{\"type\":\"response.output_text.delta\",\"output_index\":0,\"content_index\":0,\"delta\":\"" +
            std::string(n, 'x') + "\\uD83C\\uDF31\\\\\\\"你好\"}";
        compare_scanners(wire);
        auto malformed = wire;
        malformed.insert(malformed.size() - 2, 1, static_cast<char>(0x01));
        compare_scanners(malformed);
    }
    // Every possible byte at every position within a classifier batch, both
    // inside strings and at a grammar whitespace boundary. No reliance on
    // ASCII-only fixtures for vector byte-class equivalence.
    for (unsigned offset = 0; offset < 64; ++offset) {
        for (unsigned byte = 0; byte < 256; ++byte) {
            auto text = std::string(offset, ' ');
            text.push_back(static_cast<char>(34));
            text.push_back(static_cast<char>(byte));
            text.push_back('x');
            text.push_back(static_cast<char>(34));
            compare_tokens(text);
            auto structural = std::string(offset, ' ');
            structural.push_back(static_cast<char>(byte));
            structural += "[0]";
            compare_tokens(structural);
        }
    }
#if defined(__unix__) || defined(__APPLE__)
    auto page = static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
    auto* region = static_cast<char*>(
        mmap(nullptr, page * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    check(region != pal::native_v1::posix::failed_mapping<char>());
    check(mprotect(region + page, page, PROT_NONE) == 0);
    for (unsigned n = 0; n < 96; ++n) {
        auto wire =
            std::string(n, ' ') +
            R"({"type":"response.output_text.delta","output_index":0,"content_index":0,"delta":"hello"})";
        auto* start = region + page - wire.size();
        std::copy(wire.begin(), wire.end(), start);
        compare_scanners({start, wire.size()});
        auto dense = std::string(1, char(34)) + std::string(n, 'x');
        for (unsigned i = 0; i < 32; ++i)
            dense += "中🌱";
        dense += '"';
        auto* edge = region + page - dense.size();
        std::copy(dense.begin(), dense.end(), edge);
        compare_utf8_block({edge, dense.size()});
        edge[dense.size() - 1] = static_cast<char>(0xf4);
        compare_utf8_block({edge, dense.size()});
    }
    check(munmap(region, page * 2) == 0);
#endif
}
int scanner_benchmark() {
    std::array<std::string, 3> short_samples{
        R"({"type":"response.output_text.delta","item_id":"msg_1234567890","output_index":0,"content_index":0,"sequence_number":13,"delta":"hello","logprobs":[]})",
        R"({"type":"response.reasoning_summary_text.delta","output_index":0,"summary_index":1,"item_id":"rs_1234","sequence_number":14,"delta":"think more"})",
        R"({"type":"response.function_call_arguments.delta","output_index":1,"item_id":"fc_1234","sequence_number":15,"delta":"{\"query\":\"hello\"}"})"};
    std::array<std::string, 3> long_samples;
    for (unsigned i = 0; i < long_samples.size(); ++i) {
        auto parsed = ir::parse_json(short_samples[i]);
        check(std::holds_alternative<ir::Json>(parsed));
        auto value = std::get<ir::Json>(transfer::move(parsed));
        std::string text(4096, 'a');
        if (i == 1) {
            for (unsigned j = 200; j < text.size(); j += 200)
                text[j] = '\n';
        }
        if (i == 2)
            text += "你好 🌱";
        wire_json::replace(&value["delta"], transfer::move(text));
        long_samples[i].assign(value.dump());
    }
    auto measure = [](std::span<std::string const> samples, std::size_t count, ScanMode mode) {
        std::size_t checksum = 0;
        auto start = std::clock();
        for (std::size_t i = 0; i < count; ++i) {
            auto value = rw::parse(samples[i % samples.size()], mode);
            auto* event = std::get_if<rw::Event>(&value);
            check(event);
            checksum +=
                event->delta.size() + event->name.size() + static_cast<size_t>(event->output);
        }
        return std::pair{1000. * static_cast<double>(std::clock() - start) / CLOCKS_PER_SEC,
                         checksum};
    };
    for (unsigned round = 0; round < 5; ++round) {
        for (unsigned offset = 0; offset < scanner_modes.size(); ++offset) {
            auto index = (round + offset) % scanner_modes.size();
            auto mode = scanner_modes[index];
            if (!ir::json_scan_available(mode))
                continue;
            auto small = measure(short_samples, 150'000, mode);
            auto large = measure(long_samples, 12'000, mode);
            std::cout << "round=" << (round) << " mode=" << (scanner_names[index])
                      << " short_ms=" << std::fixed << std::setprecision(3) << (small.first)
                      << " long_ms=" << std::fixed << std::setprecision(3) << (large.first)
                      << " short_sum=" << (small.second) << " long_sum=" << (large.second) << "\n";
        }
    }
    return 0;
}
int dom_scanner_benchmark() {
    const auto short_wire = std::string(
        R"({"type":"message_delta","delta":{"type":"text_delta","text":"hello"},"sequence_number":3,"usage":{"output_tokens":1}})");
    auto parsed = ir::parse_json(short_wire, ScanMode::reference);
    check(std::holds_alternative<ir::Json>(parsed));
    auto value = std::get<ir::Json>(transfer::move(parsed));
    wire_json::replace(&value["delta"]["text"], std::string(4096, 'a'));
    const auto long_wire = value.dump();
    auto measure = [](std::string_view wire, std::size_t count, ScanMode mode) {
        std::size_t checksum = 0;
        auto start = std::clock();
        for (std::size_t i = 0; i < count; ++i) {
            auto parsed = ir::parse_json(wire, mode);
            auto* root = std::get_if<ir::Json>(&parsed);
            check(root);
            checksum += root->at("delta").at("text").get_ptr<std::string const*>()->size();
        }
        return std::pair{1000. * static_cast<double>(std::clock() - start) / CLOCKS_PER_SEC,
                         checksum};
    };
    for (unsigned round = 0; round < 5; ++round) {
        for (unsigned i = 0; i < 2; ++i) {
            auto selected = (round + i) % 2;
            auto mode = selected ? ScanMode::automatic : ScanMode::reference;
            auto a = measure(short_wire, 150'000, mode);
            auto b = measure(long_wire, 12'000, mode);
            std::cout << "round=" << (round) << " mode=" << (selected ? "automatic" : "reference")
                      << " short_ms=" << std::fixed << std::setprecision(3) << (a.first)
                      << " long_ms=" << std::fixed << std::setprecision(3) << (b.first)
                      << " short_sum=" << (a.second) << " long_sum=" << (b.second) << "\n";
        }
    }
    return 0;
}
int responses_parser_benchmark() {
    constexpr std::array<std::string_view, 3> samples{
        R"({"type":"response.output_text.delta","item_id":"msg_1234567890","output_index":0,"content_index":0,"sequence_number":13,"delta":"hello","logprobs":[]})",
        R"({"type":"response.reasoning_summary_text.delta","output_index":0,"summary_index":1,"item_id":"rs_1234","sequence_number":14,"delta":"think more"})",
        R"({"type":"response.function_call_arguments.delta","output_index":1,"item_id":"fc_1234","sequence_number":15,"delta":"{\"query\":\"hello\"}"})"};
    constexpr std::size_t iterations = 150'000;
    auto measure = [samples](bool typed) {
        std::size_t bytes = 0;
        auto start = std::chrono::steady_clock::now();
        for (std::size_t i = 0; i < iterations; ++i) {
            auto wire = samples[i % samples.size()];
            if (typed) {
                auto result = rw::parse(wire, ScanMode::reference);
                auto* event = std::get_if<rw::Event>(&result);
                check(event);
                bytes += event->delta.size() + static_cast<std::size_t>(event->output) +
                         event->name.size();
            } else {
                auto result = ir::parse_json(wire, ScanMode::reference);
                auto* event = std::get_if<ir::Json>(&result);
                check(event);
                auto type = event->at("type").get<std::string>();
                auto delta = event->at("delta").get<std::string>();
                bytes += delta.size() +
                         static_cast<size_t>(std::get<0>(s::required_counter(
                             lease::access::make_ro(std::as_const(*event)), "output_index"))) +
                         type.size();
            }
        }
        auto elapsed =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
                .count();
        return std::pair{elapsed, bytes};
    };
    // Alternate order to reduce warm-up/order bias. Keep an observable checksum.
    for (int i = 0; i < 5; ++i) {
        auto a = measure(i % 2 != 0), b = measure(i % 2 == 0);
        check(a.second == b.second);
        std::cout << "dom_ms=" << std::fixed << std::setprecision(3) << (i % 2 ? b.first : a.first)
                  << " typed_ms=" << std::fixed << std::setprecision(3)
                  << (i % 2 ? a.first : b.first) << " checksum=" << (a.second) << "\n";
    }
    return 0;
}
template <class Event, class Parse, class Project, class Dom>
void measure_shape_parser(char const* name, std::array<std::string_view, 3> samples, Parse parse,
                          Project project, Dom dom) {
    constexpr std::size_t iterations = 150'000;
    auto measure = [samples, parse, project, dom](bool typed) {
        std::size_t checksum = 0;
        auto start = std::chrono::steady_clock::now();
        for (std::size_t i = 0; i < iterations; ++i) {
            auto index = i % samples.size();
            if (typed) {
                auto value = parse(samples[index], ScanMode::automatic);
                auto* event = std::get_if<Event>(&value);
                check(event);
                checksum += project(event, index);
            } else {
                auto value = ir::parse_json(samples[index], ScanMode::automatic);
                auto* event = std::get_if<ir::Json>(&value);
                check(event);
                checksum += dom(event, index);
            }
        }
        return std::pair{
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
                .count(),
            checksum};
    };
    for (unsigned round = 0; round < 5; ++round) {
        auto first = measure(round % 2 != 0), second = measure(round % 2 == 0);
        check(first.second == second.second);
        std::cout << "shape=" << (name) << " round=" << (round) << " dom_ms=" << std::fixed
                  << std::setprecision(3) << (round % 2 ? second.first : first.first)
                  << " typed_ms=" << std::fixed << std::setprecision(3)
                  << (round % 2 ? first.first : second.first) << " checksum=" << (first.second)
                  << "\n";
    }
}
int three_shape_parser_benchmark() {
    measure_shape_parser<aw::Event>(
        "anthropic",
        {R"({"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"hello"}})",
         R"({"type":"content_block_delta","index":1,"delta":{"type":"thinking_delta","thinking":"think more"}})",
         R"({"type":"content_block_delta","index":2,"delta":{"type":"input_json_delta","partial_json":"{\"query\":\"hello\"}"}})"},
        [](std::string_view input, ir::JsonScanMode mode) { return aw::parse(input, mode); },
        [](aw::Event const* event, std::size_t) {
            return event->name.size() + static_cast<size_t>(event->index) + event->text.size();
        },
        [](ir::Json const* root, std::size_t index) {
            constexpr std::array keys{"text", "thinking", "partial_json"};
            auto tag = root->at("type").get<std::string>();
            auto text = root->at("delta").at(keys[index]).get<std::string>();
            return tag.size() +
                   static_cast<size_t>(
                       std::get<0>(s::required_counter(lease::access::make_ro(*root), "index"))) +
                   text.size();
        });
    measure_shape_parser<gw::Event>(
        "gemini",
        {R"({"event_type":"step.delta","index":0,"delta":{"type":"text","text":"hello"}})",
         R"({"event_type":"step.delta","index":1,"delta":{"type":"thought_signature","signature":"sig-more"}})",
         R"({"event_type":"step.delta","index":2,"delta":{"type":"arguments_delta","arguments":"{\"query\":\"hello\"}"}})"},
        [](std::string_view input, ir::JsonScanMode mode) { return gw::parse(input, mode); },
        [](gw::Event const* event, std::size_t) {
            return event->name.size() + static_cast<size_t>(event->index) + event->text.size();
        },
        [](ir::Json const* root, std::size_t index) {
            constexpr std::array keys{"text", "signature", "arguments"};
            auto tag = root->at("event_type").get<std::string>();
            auto text = root->at("delta").at(keys[index]).get<std::string>();
            return tag.size() +
                   static_cast<size_t>(
                       std::get<0>(s::required_counter(lease::access::make_ro(*root), "index"))) +
                   text.size();
        });
    measure_shape_parser<cw::Event>(
        "completion",
        {R"({"id":"chatcmpl_0123456","model":"test","choices":[{"index":0,"delta":{"content":"hello"},"finish_reason":null}]})",
         R"({"id":"chatcmpl_0123456","model":"test","choices":[{"index":0,"delta":{"reasoning_content":"think more","content":null},"finish_reason":null}]})",
         R"({"id":"chatcmpl_0123456","model":"test","choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"function":{"arguments":"{\"x\":1}"}}]},"finish_reason":null}]})"},
        [](std::string_view input, ir::JsonScanMode mode) { return cw::parse(input, mode); },
        [](cw::Event const* event, std::size_t index) {
            check(event->delta.has_value());
            auto const* delta = &*event->delta;
            return event->identity.generation.size() + event->identity.model.size() +
                   (index == 0   ? delta->content.value.size()
                    : index == 1 ? delta->reasoning.value.size()
                                 : delta->tool_calls.at(0)
                                       .at("function")
                                       .at("arguments")
                                       .get_ptr<std::string const*>()
                                       ->size());
        },
        [](ir::Json const* root, std::size_t index) {
            auto generation = root->at("id").get<std::string>();
            auto model = root->at("model").get<std::string>();
            auto const* delta = &root->at("choices").at(0).at("delta");
            auto text = index == 0   ? delta->at("content").get<std::string>()
                        : index == 1 ? delta->at("reasoning_content").get<std::string>()
                                     : delta->at("tool_calls")
                                           .at(0)
                                           .at("function")
                                           .at("arguments")
                                           .get<std::string>();
            return generation.size() + model.size() + text.size();
        });
    return 0;
}
int terminal_facts_benchmark() {
    // Identical immutable semantic response, with provider-owned opaque
    // replay of representative sizes. Only the output contract differs.
    for (auto bytes : {4096u, 65536u}) {
        ir::Response response;
        response.message.role = ir::Role::assistant;
        response.message.message_id.assign("terminal");
        response.message.state = ir::State::complete;
        response.message.parts.emplace_back(ir::Reasoning{"reason", false});
        response.message.parts.emplace_back(ir::Text{"answer"});
        response.message.replay.emplace(ir::Replay{
            {"openai_response"},
            "endpoint",
            "model",
            {{"output", ir::Json::array({{{"type", "reasoning"},
                                          {"encrypted_content", std::string(bytes, 'x')}}})}},
            {}});
        response.finish_reason = ir::Finish::stop;
        auto sealed = ir::NativeValues::seal_response(transfer::move(response));
        auto* pin = std::get_if<ir::ResponseRef>(&sealed);
        check(pin);
        constexpr std::size_t count = 12'000;
        auto measure = [pin](bool facts) {
            std::size_t wire = 0, semantics = 0;
            auto start = std::chrono::steady_clock::now();
            for (std::size_t i = 0; i < count; ++i) {
                if (facts) {
                    auto encoded = ir::encode_response_facts(*pin);
                    auto* value = std::get_if<ir::ResponseFacts>(&encoded);
                    check(value);
                    semantics += value->semantic.at("message").at("parts").size();
                    wire += value->semantic.dump().size();
                } else {
                    auto encoded = ir::encode_response(&*(*pin).get());
                    auto* value = std::get_if<ir::Json>(&encoded);
                    check(value);
                    semantics += value->at("message").at("parts").size();
                    wire += value->dump().size();
                }
            }
            return std::tuple{
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
                    .count(),
                wire, semantics};
        };
        for (unsigned round = 0; round < 5; ++round) {
            auto first = measure(round % 2 != 0), second = measure(round % 2 == 0);
            auto full = round % 2 ? second : first, facts = round % 2 ? first : second;
            check(std::get<2>(full) == std::get<2>(facts));
            std::cout << "opaque_bytes=" << (bytes) << " round=" << (round)
                      << " full_ms=" << std::fixed << std::setprecision(3) << (std::get<0>(full))
                      << " facts_ms=" << std::fixed << std::setprecision(3) << (std::get<0>(facts))
                      << " full_bytes=" << (std::get<1>(full))
                      << " facts_bytes=" << (std::get<1>(facts))
                      << " checksum=" << (std::get<2>(facts)) << "\n";
        }
    }
    return 0;
}
int terminal_parts_benchmark() {
    for (auto bytes : {4096u, 65536u}) {
        ir::Response response;
        response.message.role = ir::Role::assistant;
        response.message.message_id.assign("tool-terminal");
        response.message.state = ir::State::complete;
        response.message.parts.emplace_back(ir::Text{"working"});
        ir::Json arguments = {{"payload", std::string(bytes, 'x')}};
        response.message.parts.emplace_back(ir::ToolCall{"call", "inspect", arguments});
        response.message.replay.emplace(ir::Replay{
            {"openai_completion"},
            "endpoint",
            "model",
            {{"message",
              {{"role", "assistant"},
               {"content", "working"},
               {"tool_calls",
                ir::Json::array(
                    {{{"id", "call"},
                      {"type", "function"},
                      {"function", {{"name", "inspect"}, {"arguments", arguments.dump()}}}}})}}}},
            {}});

        response.finish_reason = ir::Finish::tool_calls;
        auto sealed = ir::NativeValues::seal_response(transfer::move(response));
        auto* pin = std::get_if<ir::ResponseRef>(&sealed);
        check(pin);
        constexpr std::size_t count = 12'000;
        auto measure = [pin](bool summary) {
            std::size_t wire = 0, calls = 0;
            auto start = std::chrono::steady_clock::now();
            for (std::size_t i = 0; i < count; ++i) {
                if (summary) {
                    auto encoded = ir::encode_terminal_index(*pin);
                    auto* value = std::get_if<ir::TerminalIndex>(&encoded);
                    check(value);
                    calls += value->parts.calls.size();
                    wire += value->semantic.dump().size() + sizeof(value->parts.answer_bytes) +
                            sizeof(value->parts.reasoning_bytes);
                    for (auto call = value->parts.calls.begin(); call != value->parts.calls.end();
                         ++call)
                        wire += call->call_id.size();
                } else {
                    auto encoded = ir::encode_response_facts(*pin);
                    auto* value = std::get_if<ir::ResponseFacts>(&encoded);
                    check(value);
                    calls +=
                        value->semantic.at("message").at("parts").at(1).at("kind") == "tool_call";
                    wire += value->semantic.dump().size();
                }
            }
            return std::tuple{
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
                    .count(),
                wire, calls};
        };
        for (unsigned round = 0; round < 5; ++round) {
            auto first = measure(round % 2 != 0), second = measure(round % 2 == 0);
            auto previous = round % 2 ? second : first, next = round % 2 ? first : second;
            check(std::get<2>(previous) == std::get<2>(next));
            std::cout << "argument_bytes=" << (bytes) << " round=" << (round)
                      << " previous_ms=" << std::fixed << std::setprecision(3)
                      << (std::get<0>(previous)) << " summary_ms=" << std::fixed
                      << std::setprecision(3) << (std::get<0>(next))
                      << " previous_bytes=" << (std::get<1>(previous))
                      << " summary_text_bytes=" << (std::get<1>(next))
                      << " checksum=" << (std::get<2>(next)) << "\n";
        }
    }
    return 0;
}
void anthropic_compact_contract() {
    namespace ac = s::anthropic_cache;
    using ac::compact_detail::Json;
    ac::CompactBoundaries old{};
    http::ChunkBody empty_wire{};
    old.points[0].emplace(ac::CompactBoundary{{ac::Root::system, 0, {}}, ac::Ttl::hour, "system"});
    old.points[1].emplace(
        ac::CompactBoundary{{ac::Root::messages, 0, 1}, ac::Ttl::five_minutes, "prefix"});
    {
        auto next = old;
        next.points[2].emplace(
            ac::CompactBoundary{{ac::Root::messages, 1, 0}, ac::Ttl::hour, "later"});
        // Empty manifests deliberately cannot be parsed: this proves that
        // the unchanged canonical fast path never reads them.
        check(std::get<bool>(ac::prove_compact(&old, &next, &empty_wire, &empty_wire)));
        next.points[1]->ttl = ac::Ttl::hour;
        check(!std::get<bool>(ac::prove_compact(&old, &next, &empty_wire, &empty_wire)));
    }
    {
        auto next = old;
        next.session.emplace("different");
        check(!std::get<bool>(ac::prove_compact(&old, &next, &empty_wire, &empty_wire)));
    }
    {
        auto next = old;
        next.raw_controls = true;
        check(std::holds_alternative<m::Failure>(
            ac::prove_compact(&old, &next, &empty_wire, &empty_wire)));
    }
    {
        auto next = old;
        next.points[1]->fingerprint.assign("different");
        check(ac::compare_compact_boundaries(&old, &next) == ac::CompactProof::inspect_wire);
    }
    auto previous = Json::parse(
        R"({"model":"m","max_tokens":128,"tools":[{"name":"t","input_schema":{"cache_control":"user data"}}],"messages":[{"role":"assistant","content":[{"type":"text","text":"old","cache_control":{"ttl":"5m"}},{"type":"thinking","thinking":"sig","cache_control":{"ttl":"1h"}}]},{"role":"user","content":"tail"}]})");
    auto later = previous;
    wire_json::replace(&later["messages"][0]["content"][0]["cache_control"]["ttl"], "1h");
    wire_json::replace(&later["messages"][1]["content"], "compact");
    wire_json::replace(&later["max_tokens"], 256);
    wire_json::replace(&later["stream"], true);
    check(ac::compact_detail::compare(previous, later));
    wire_json::replace(&later["messages"][0]["content"][1]["cache_control"]["ttl"], "5m");
    check(!ac::compact_detail::compare(previous, later));
    wire_json::replace(&later, previous);
    wire_json::replace(&later["tools"][0]["input_schema"]["cache_control"], "modified user data");
    check(!ac::compact_detail::compare(previous, later));
    wire_json::replace(&later, previous);
    wire_json::replace(&later["model"], "other");
    check(!ac::compact_detail::compare(previous, later));
    auto sample_equal = [](Json a, Json b) { return ac::compact_detail::value_equal(&a, &b); };
    check(!sample_equal(Json::parse("18446744073709551615"), Json::parse("-1")));
    check(!sample_equal(Json::parse("9007199254740993"), Json::parse("9007199254740992.0")));
    check(sample_equal(Json::parse("1"), Json::parse("1.0")));
    check(sample_equal(Json::parse("true"), Json::parse("1")));
    auto system = Json::parse(
        R"({"model":"m","system":[{"type":"text","text":"old","cache_control":{"ttl":"1h"}}],"messages":[{"role":"user","content":"a"}]})");
    wire_json::replace(&later, system);
    wire_json::replace(&later["messages"][0]["content"], "completely different");
    check(ac::compact_detail::compare(system, later));
    wire_json::replace(&later["system"][0]["text"], "changed");
    check(!ac::compact_detail::compare(system, later));
}
// Provider SDK fixture harness. It accepts only offline SSE event data;
// never sends a request or executes a decoded tool. Feed the very same
// event bytes through both the native decoder and the independent SDK.
template <class Decoder> ir::Json sdk_fixture(m::EndpointConfig config, ir::Json events) {
    Decoder decoder("sdk-fixture");
    std::string text, reasoning;
    std::size_t tool_observations = 0, tool_commits = 0;
    std::optional<m::Observation> terminal;
    auto consume = [text = &text, reasoning = &reasoning, tool_observations = &tool_observations,
                    tool_commits = &tool_commits, terminal = &terminal](m::Observation value) {
        if (auto* delta = std::get_if<m::TextDelta>(&value))
            *text += delta->text;
        if (auto* delta = std::get_if<m::ReasoningDelta>(&value))
            *reasoning += delta->text;
        if (std::holds_alternative<m::ToolDelta>(value))
            ++*tool_observations;
        if (auto* commit = std::get_if<m::ItemCommitted>(&value);
            commit && commit->kind == m::ItemKind::tool_call)
            ++*tool_commits;
        if (s::semantic_terminal(&value)) {
            check(!*terminal);
            terminal->emplace(transfer::move(value));
        }
    };
    for (auto event = events.cbegin(); event != events.cend(); ++event) {
        check(event->is_object() && event->contains("data") && event->at("data").is_string());
        http::SseEvent frame{
            event->value("event", std::string{}), {}, event->at("data").get<std::string>(), {}};
        if (terminal)
            break;
        auto batch = decoder.feed(&config, &frame);
        consume(std::exchange(batch.first, m::Activity{}));
        for (auto item : transfer::Drain{transfer::move(batch).tail})
            consume(transfer::move(item));
    }
    if (!terminal)
        consume(decoder.finish(&config));
    check(bool(terminal));
    if (auto* done = std::get_if<m::Completed>(&*terminal)) {
        auto encoded = ir::encode_response(&*done->response.get());
        check(std::holds_alternative<ir::Json>(encoded));
        return {{"status", "completed"},
                {"response", std::get<ir::Json>(transfer::move(encoded))},
                {"text", transfer::move(text)},
                {"reasoning", transfer::move(reasoning)},
                {"tool_observations", tool_observations},
                {"tool_commits", tool_commits}};
    }
    if (auto* failure = std::get_if<m::Failure>(&*terminal))
        return {{"status", "failed"},
                {"kind", static_cast<int>(failure->kind)},
                {"extent", static_cast<int>(failure->extent)},
                {"diagnostic", failure->diagnostic},
                {"reported_output_tokens", failure->evidence.usage
                                               ? ir::Json(failure->evidence.usage->output_tokens)
                                               : ir::Json(nullptr)},
                {"text", transfer::move(text)},
                {"reasoning", transfer::move(reasoning)},
                {"tool_observations", tool_observations},
                {"tool_commits", tool_commits}};
    return {{"status", "other_terminal"},
            {"text", transfer::move(text)},
            {"reasoning", transfer::move(reasoning)},
            {"tool_observations", tool_observations},
            {"tool_commits", tool_commits}};
}
int sdk_fixture_main(std::string shape, bool stateless) {
    std::string input(std::istreambuf_iterator<char>(std::cin), {});
    auto parsed = ir::parse_json(input);
    check(std::holds_alternative<ir::Json>(parsed));
    auto events = std::get<ir::Json>(transfer::move(parsed));
    check(events.is_array());
    m::EndpointConfig config{"fixture", "fixture", "http://example.invalid",
                             {shape},   {},        ir::Json::object()};
    if (stateless) {
        check(shape == "gemini_interactions");
        wire_json::put(&config.model_options, "store", false);
    }
    ir::Json output;
    if (shape == "openai_response")
        wire_json::replace(&output, sdk_fixture<s::ResponsesDecoder>(transfer::move(config),
                                                                     transfer::move(events)));
    else if (shape == "openai_completion")
        wire_json::replace(&output, sdk_fixture<s::CompletionDecoder>(transfer::move(config),
                                                                      transfer::move(events)));
    else if (shape == "anthropic_messages")
        wire_json::replace(&output, sdk_fixture<s::AnthropicDecoder>(transfer::move(config),
                                                                     transfer::move(events)));
    else if (shape == "gemini_interactions")
        wire_json::replace(
            &output, sdk_fixture<s::GeminiDecoder>(transfer::move(config), transfer::move(events)));
    else
        return 2;
    std::cout << output.dump() << '\n';
    return 0;
}
template <class Event> ir::Json wire_result(ir::Result<Event> value) {
    if (auto* failure = std::get_if<ir::Error>(&value))
        return {{"status", "refused"},
                {"kind", static_cast<int>(failure->kind)},
                {"diagnostic", failure->diagnostic}};
    return {{"status", "admitted"}};
}
int sdk_wire_main(std::string_view shape, ir::JsonScanMode mode) {
    std::string input(std::istreambuf_iterator<char>(std::cin), {});
    auto parsed = ir::parse_json(input);
    check(std::holds_alternative<ir::Json>(parsed));
    auto events = std::get<ir::Json>(transfer::move(parsed));
    check(events.is_array());
    auto output = ir::Json::array();
    for (auto event = events.cbegin(); event != events.cend(); ++event) {
        check(event->is_object() && event->contains("data") && event->at("data").is_string());
        auto data = event->at("data").get<std::string>();
        if (data == "[DONE]") {
            output.push_back({{"status", "sentinel"}});
            continue;
        }
        if (shape == "openai_response")
            output.push_back(wire_result(rw::parse(data, mode)));
        else if (shape == "openai_completion")
            output.push_back(wire_result(cw::parse(data, mode)));
        else if (shape == "anthropic_messages")
            output.push_back(wire_result(aw::parse(data, mode)));
        else if (shape == "gemini_interactions")
            output.push_back(wire_result(gw::parse(data, mode)));
        else
            return 2;
    }
    std::cout << output.dump() << '\n';
    return 0;
}
int main(int argc, char** argv) {
    if (argc == 3 && std::string_view(argv[1]) == "--sdk-fixture")
        return sdk_fixture_main(argv[2], false);
    if (argc == 4 && std::string_view(argv[1]) == "--sdk-fixture" &&
        std::string_view(argv[3]) == "stateless")
        return sdk_fixture_main(argv[2], true);
    if (argc == 4 && std::string_view(argv[1]) == "--sdk-wire") {
        auto mode = std::string_view(argv[3]);
        if (mode == "scalar")
            return sdk_wire_main(argv[2], ir::JsonScanMode::scalar);
        if (mode == "scalar_batch")
            return sdk_wire_main(argv[2], ir::JsonScanMode::scalar_batch);
        if (mode == "automatic")
            return sdk_wire_main(argv[2], ir::JsonScanMode::automatic);
        return 2;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--benchmark-terminal-parts")
        return terminal_parts_benchmark();
    if (argc == 2 && std::string_view(argv[1]) == "--benchmark-terminal-facts")
        return terminal_facts_benchmark();
    if (argc == 2 && std::string_view(argv[1]) == "--benchmark-three-shape-parsers")
        return three_shape_parser_benchmark();
    if (argc == 2 && std::string_view(argv[1]) == "--benchmark-responses-parser")
        return responses_parser_benchmark();
    if (argc == 2 && std::string_view(argv[1]) == "--benchmark-json-scanners")
        return scanner_benchmark();
    if (argc == 2 && std::string_view(argv[1]) == "--benchmark-dom-scanners")
        return dom_scanner_benchmark();
    anthropic_compact_contract();
    response_scanner_contract();
    responses_parser_contract();
    three_parser_contract();
    legacy_extension_contract();
    three_scanner_contract();
    {
        // Counter validation and accounting consume the same read lineage;
        // neither needs to own or copy the provider JSON object.
        ir::Json const counters = {{"input_tokens", 17}, {"output_tokens", 5}};
        auto access = lease::access::make_ro(counters);
        check(std::get<std::int64_t>(s::required_counter(access, "input_tokens")) == 17);
        s::ResponsesUsage usage;
        check(usage.observe(access, true));
        check(usage.snapshot().input_tokens == 17 && usage.snapshot().output_tokens == 5);
        check(std::holds_alternative<ir::Error>(s::required_counter(access, "absent")));
        s::ProviderReporting reporting;
        ir::Json const absent = ir::Json::object();
        reporting.object(lease::access::make_ro(absent), false, false);
        check(!reporting.changed());
        ir::Json const event = {{"usage", counters}};
        reporting.object(lease::access::make_ro(event), true, false);
        check(reporting.changed() && reporting.usage().input_tokens == 17);
    }
    m::EndpointConfig config{
        "endpoint", "model",           "http://example.invalid", {"openai_completion"},
        {},         ir::Json::object()};
    static_assert(!std::is_copy_constructible_v<s::SemanticDraftCore> &&
                  !std::is_move_constructible_v<s::SemanticDraftCore>);
    {
        s::SemanticDraftCore draft("assistant");
        check(!draft_identity(&draft, {{"id", "generation"}}));
        check(draft_identity(&draft, {{"model", "m"}, {"service_tier", 17}}).has_value());
        check(draft.generation_id() == "generation");
        check(!draft_identity(&draft, {{"model", "different"},
                                       {"service_tier", "auto"},
                                       {"provider", "fixture"}})); // no partial publication
        check(!draft_identity(&draft, {{"service_tier", "default"}}));
        check(
            draft_identity(&draft, {{"model", "other"}, {"service_tier", "priority"}}).has_value());
        check(
            draft_identity(&draft, {{"provider", "other"}, {"service_tier", "flex"}}).has_value());
        check(draft_identity(&draft, {{"id", "different"}}).has_value());
        check(std::holds_alternative<m::Observation>(draft.append_result("hello")));
        ir::ToolCall tool{"call", "test", ir::Json::object()};
        check(std::holds_alternative<m::ToolDelta>(draft.call_result(tool)));
        check(std::holds_alternative<ir::Error>(draft.call_result(tool)));
        check(std::holds_alternative<ir::Error>(
            draft.commit_result("unknown", m::ItemKind::tool_call, "missing")));
        check(std::holds_alternative<m::ItemCommitted>(
            draft.commit_result("item", m::ItemKind::tool_call, "call")));
        check(std::holds_alternative<ir::Error>(
            draft.commit_result("item", m::ItemKind::tool_call, "call")));
        check(!draft.mark_result(ir::Finish::tool_calls));
        check(!draft.mark_result(ir::Finish::tool_calls));
        check(draft.mark_result(ir::Finish::stop).has_value());
        check(std::holds_alternative<ir::Error>(draft.append_result("after")));
        check(std::holds_alternative<ir::Error>(
            draft.call_result({"another", "test", ir::Json::object()})));
        auto result = draft.seal_result(&config, ir::Json::object(), {}, {}, {});
        auto* value = std::get_if<ir::ResponseRef>(&result);
        check(value && (*value)->finish_reason == ir::Finish::tool_calls &&
              (*value)->message.parts.size() == 2);
        check((*value)->provider_generation_id == "generation" &&
              (*value)->returned_model == "different" && (*value)->service_tier == "default" &&
              (*value)->actual_provider == "fixture");
        check(draft_identity(&draft, {{"id", "generation"}}).has_value());
        check(draft.mark_result(ir::Finish::tool_calls).has_value());
        check(std::holds_alternative<ir::Error>(
            draft.commit_result("late", m::ItemKind::message, {})));
        check(std::holds_alternative<ir::Error>(
            draft.seal_result(&config, ir::Json::object(), {}, {}, {})));
    }
    {
        s::SemanticDraftCore draft("empty");
        check(!draft.mark_result(ir::Finish::length));
        auto result = draft.seal_empty_length_result(&config, nullptr, {}, {}, {});
        auto* value = std::get_if<ir::ResponseRef>(&result);
        check(value && (*value)->finish_reason == ir::Finish::length &&
              (*value)->message.parts.empty() && !(*value)->message.replay);
    }
    {
        s::SemanticDraftCore draft("early");
        check(std::holds_alternative<m::Observation>(draft.append_result("partial")));
        check(std::holds_alternative<ir::Error>(
            draft.seal_result(&config, ir::Json::object(), {}, {}, {})));
        check(draft.mark_result(ir::Finish::stop).has_value()); // Refused cannot reopen
    }
    {
        s::SemanticDraftCore draft("contradiction");
        check(std::holds_alternative<m::ToolDelta>(
            draft.call_result({"call", "test", ir::Json::object()})));
        check(!draft.mark_result(ir::Finish::stop));
        check(std::holds_alternative<ir::Error>(
            draft.seal_result(&config, ir::Json::object(), {}, {}, {})));
    }
    {
        s::SemanticDraftCore draft("length-tool");
        check(std::holds_alternative<m::ToolDelta>(
            draft.call_result({"call", "test", ir::Json::object()})));
        check(std::holds_alternative<m::ItemCommitted>(
            draft.commit_result("item", m::ItemKind::tool_call, "call")));
        check(!draft.mark_result(ir::Finish::length));
        auto result = draft.seal_result(&config, ir::Json::object(), {}, {}, {});
        auto* value = std::get_if<ir::ResponseRef>(&result);
        check(value && (*value)->finish_reason == ir::Finish::length &&
              (*value)->message.parts.size() == 1);
    }
    // Actual Completion decoder, compiled with exceptions disabled. Its JSON
    // values are admitted only through the guarded parser/field contracts.
    auto parse = [](std::string_view wire) {
        auto result = ir::parse_json(wire);
        check(std::holds_alternative<ir::Json>(result));
        return std::get<0>(transfer::move(result));
    };
    auto protocol = [](m::Observation result) {
        auto* f = std::get_if<m::Failure>(&result);
        return f && f->kind == m::FailureKind::protocol && f->ir_error.has_value();
    };
    auto frame = [](std::string wire) {
        return http::SseEvent{"message", {}, transfer::move(wire), {}};
    };
    {
        s::CompletionDecoder decoder("assistant");
        auto first = feed_frame(
            &decoder, &config,
            frame(
                R"({"id":"g","choices":[{"index":0,"delta":{"role":"assistant","content":"hel"}}]})"));
        check(std::get<m::Activity>(first.first).evidence.generation_id == "g" &&
              first.tail.size() == 1);
        check(std::get<m::TextDelta>(first.tail[0]).text == "hel");
        auto last = feed_frame(
            &decoder, &config,
            frame(
                R"({"choices":[{"delta":{"content":"lo"},"finish_reason":"stop"}],"usage":{"prompt_tokens":12,"completion_tokens":3}})"));
        check(std::get<m::Activity>(last.first).evidence.usage->input_tokens == 12 &&
              last.tail.size() == 1);
        check(std::get<m::TextDelta>(last.tail[0]).text == "lo");
        auto end = feed_frame(&decoder, &config, frame("[DONE]"));
        auto* done = std::get_if<m::Completed>(&end.first);
        check(done && std::get<ir::Text>(done->response->message.parts[0]).text == "hello" &&
              done->response->usage.input_tokens == 12);
        check(done->replay == m::ReplayProof::exact);
        auto facts = ir::encode_response_facts(done->response);
        auto* view = std::get_if<ir::ResponseFacts>(&facts);
        check(view && view->semantic.at("message").at("replay").is_null() &&
              view->replay.shape.value == "openai_completion" &&
              view->replay.endpoint_id == "endpoint" && view->replay.model_id == "model" &&
              !view->replay.has_source);
        auto full = ir::encode_response(&*done->response.get());
        auto* complete = std::get_if<ir::Json>(&full);
        check(complete && complete->at("message").at("replay").is_object());
        wire_json::replace(&(*complete)["message"]["replay"], nullptr);
        check(complete->dump() == view->semantic.dump());
        auto terminal = ir::encode_terminal_index(done->response);
        auto* summary = std::get_if<ir::TerminalIndex>(&terminal);
        check(summary && summary->parts.count == 1 && summary->parts.answer_bytes == 5 &&
              summary->parts.calls.empty());
        auto capture = [](std::string_view bytes) { return std::string(bytes); };
        check(
            std::get<std::string>(ir::read_terminal_text<ir::Reasoning>(done->response, 0, capture))
                .empty());
        auto mixed = *done->response.get();
        mixed.message.parts.assign({ir::Text{std::string("a\0", 2)}, ir::Reasoning{"一"},
                                    ir::Text{"界"}, ir::Reasoning{"二", true}, ir::Text{""}});
        std::string replay_key("界\0x", 5);
        wire_json::replace(&mixed.message.replay->payload[replay_key], nullptr);
        mixed.message.replay->source_payload.emplace(ir::Json{{"source_only", false}});
        auto mixed_pin =
            std::get<ir::ResponseRef>(ir::NativeValues::seal_response(transfer::move(mixed)));
        check(std::get<bool>(
            ir::response_replay_contains(mixed_pin, ir::ReplayMember::canonical, replay_key)));
        check(!std::get<bool>(
            ir::response_replay_contains(mixed_pin, ir::ReplayMember::source, replay_key)));
        check(std::get<bool>(
            ir::response_replay_contains(mixed_pin, ir::ReplayMember::source, "source_only")));
        check(std::holds_alternative<ir::Error>(
            ir::response_replay_contains(done->response, ir::ReplayMember::source, "missing")));
        auto render = [](std::string_view text, std::string_view reason) {
            return std::pair{std::string(text), std::string(reason)};
        };
        using Presentation = std::pair<std::string, std::string>;
        check(std::get<Presentation>(ir::present_terminal_text(mixed_pin, 5, true, render)) ==
              Presentation{std::string("a\0界", 5), "stop"});
        check(
            std::get<Presentation>(ir::present_terminal_text(mixed_pin, 5, false, render)).second ==
            "tool_calls");
        auto silent = *done->response.get();
        silent.message.parts.assign({ir::Reasoning{"private"}});
        auto silent_pin =
            std::get<ir::ResponseRef>(ir::NativeValues::seal_response(transfer::move(silent)));
        check(std::get<Presentation>(ir::present_terminal_text(silent_pin, 0, true, render)) ==
              Presentation{"The LLM completed this turn without producing a final answer.",
                           "fallback"});
        check(std::get<Presentation>(ir::present_terminal_text(silent_pin, 0, false, render)) ==
              Presentation{"", "tool_calls"});
        check(std::holds_alternative<ir::Error>(
            ir::present_terminal_text(mixed_pin, 0, true, render)));
        auto classified = [](ir::ResponseRef pin) {
            return std::get<ir::ClassifiedTerminalIndex>(
                ir::encode_classified_terminal_index(transfer::move(pin)));
        };
        check(classified(mixed_pin).has_nonblank_answer &&
              !classified(silent_pin).has_nonblank_answer);
        auto spaced = *done->response.get();
        spaced.message.parts.assign(
            {ir::Text{"　"}, ir::Reasoning{"private"}, ir::Text{"\t\n\x1c"}, ir::Text{" "}});
        check(!classified(std::get<ir::ResponseRef>(ir::NativeValues::seal_response(spaced)))
                   .has_nonblank_answer);
        spaced.message.parts.push_back(ir::Text{std::string(1, '\0')});
        check(classified(std::get<ir::ResponseRef>(
                             ir::NativeValues::seal_response(transfer::move(spaced))))
                  .has_nonblank_answer);
        check(std::holds_alternative<ir::Error>(ir::encode_classified_terminal_index({})));
        auto indexed = std::get<ir::TerminalIndex>(ir::encode_terminal_index(mixed_pin));
        auto legacy = std::get<ir::TerminalFacts>(ir::encode_terminal_facts(mixed_pin));
        check(legacy.parts.text == std::string("a\0界", 5) && legacy.parts.reasoning == "一二" &&
              legacy.semantic == indexed.semantic);
        check(indexed.parts.answer_bytes == 5 && indexed.parts.reasoning_bytes == 6);
        check(std::get<std::string>(ir::read_terminal_text<ir::Text>(mixed_pin, 5, capture)) ==
              std::string("a\0界", 5));
        check(std::get<std::string>(ir::read_terminal_text<ir::Reasoning>(mixed_pin, 6, capture)) ==
              "一二");
        check(std::holds_alternative<ir::Error>(
            ir::read_terminal_text<ir::Text>(mixed_pin, 4, capture)));
        check(std::holds_alternative<ir::Error>(
            ir::read_terminal_text<ir::Text>(mixed_pin, 6, capture)));
        check(summary->semantic.at("message").at("parts").empty());
        check(std::get<ir::Json>(ir::read_response_parts(done->response)).at(0).at("text") ==
              "hello");
        check(std::holds_alternative<ir::Error>(ir::encode_response_facts({})));
        check(m::Completed{done->response}.replay == m::ReplayProof::unproven);
    }
    {
        s::CompletionDecoder decoder("assistant");
        auto first = feed_frame(
            &decoder, &config,
            frame(
                R"({"id":"g","choices":[{"delta":{"extra_array":[],"role":"assistant","content":null,"extra_null":null,"reasoning_content":null,"extra_object":{}}}]})"));
        check(std::holds_alternative<m::Activity>(first.first));
        auto next = feed_frame(
            &decoder, &config,
            frame(
                R"({"choices":[{"delta":{"content":"hello","extra_array":[],"extra_null":null},"finish_reason":"stop"}]})"));
        check(std::get<m::TextDelta>(next.first).text == "hello");
        auto terminal = feed_frame(&decoder, &config, frame("[DONE]"));
        auto* done = std::get_if<m::Completed>(&terminal.first);
        check(done && done->response->message.replay);
        auto const* message = &done->response->message.replay->payload.at("message");
        check(message->at("extra_array").is_array() && message->at("extra_array").empty() &&
              message->at("extra_null").is_null() && message->at("extra_object").is_object() &&
              message->at("reasoning_content").is_null() && message->at("content") == "hello");
        // Preserve admitted wire order among the otherwise-opaque extra keys.
        auto spelling = message->dump();
        check(spelling.find("extra_array") < spelling.find("extra_null") &&
              spelling.find("extra_null") < spelling.find("extra_object"));
    }
    {
        s::CompletionDecoder decoder("assistant");
        auto wire = R"({"choices":[null,{}],"id":false,"error":{"message":"provider error"}})";
        auto outcome = feed_frame(&decoder, &config, frame(wire));
        auto* failure = std::get_if<m::Failure>(&outcome.first);
        check(failure && failure->kind == m::FailureKind::provider &&
              failure->provider_detail.dump() == wire);
    }
    {
        auto result = s::CompletionDecoder::decode(
            &config,
            parse(
                R"({"id":"g","choices":[{"message":{"role":"assistant","tool_calls":[{"id":"c","function":{"name":"run","arguments":"{\"x\": 1}"}}]},"finish_reason":"tool_calls"}]})"),
            "assistant");
        auto* done = std::get_if<m::Completed>(&result);
        check(done && done->response->finish_reason == ir::Finish::tool_calls);
        check(std::get<ir::ToolCall>(done->response->message.parts[0]).arguments["x"] == 1);
        auto terminal = ir::encode_terminal_index(done->response);
        auto* summary = std::get_if<ir::TerminalIndex>(&terminal);
        check(summary && summary->parts.count == 1 && summary->parts.calls.size() == 1 &&
              summary->parts.calls[0].call_id == "c" && summary->parts.calls[0].part_index == 0);
        auto call = ir::read_response_tool_call(done->response, 0, "c");
        check(std::get<ir::Json>(call).at("arguments").at("x") == 1);
        check(std::holds_alternative<ir::Error>(
            ir::read_response_tool_call(done->response, 0, "wrong")));
        check(
            std::holds_alternative<ir::Error>(ir::read_response_tool_call(done->response, 1, "c")));
    }
    for (
        auto bad :
        {R"(null)", R"([])", R"({})", R"({"choices":null})", R"({"choices":[null]})",
         R"({"choices":[{"message":null,"finish_reason":"stop"}]})",
         R"({"choices":[{"message":{"role":"assistant","content":7},"finish_reason":"stop"}]})",
         R"({"choices":[{"message":{"role":"assistant","content":[{"type":"text","text":null}]},"finish_reason":"stop"}]})",
         R"({"choices":[{"message":{"role":"assistant","tool_calls":[{"id":"c","function":null}]},"finish_reason":"tool_calls"}]})",
         R"({"choices":[{"message":{"role":"assistant","tool_calls":[{"id":"c","function":{"name":"run","arguments":"["}}]},"finish_reason":"tool_calls"}]})",
         R"({"choices":[{"message":{"role":"assistant","content":"ok"},"finish_reason":7}]})"})
        check(protocol(s::CompletionDecoder::decode(&config, parse(bad), "assistant")));
    for (
        auto bad :
        {R"(null)", R"({"choices":false})", R"({"choices":[null]})",
         R"({"choices":[{"delta":{"role":"assistant","content":5}}]})",
         R"({"choices":[{"delta":{"tool_calls":[{"index":"0"}]}}]})",
         R"({"choices":[{"delta":{"tool_calls":[{"index":0,"function":{"name":false}}]}}]})",
         R"({"choices":[{"delta":{"tool_calls":[{"id":"c","index":0,"function":{"arguments":7}}]}}]})",
         R"({"choices":[{"delta":{},"finish_reason":false}]})"}) {
        s::CompletionDecoder decoder("assistant");
        check(protocol(feed_frame(&decoder, &config, frame(bad)).first));
    }
    {
        auto result = s::CompletionDecoder::decode(
            &config,
            parse(
                R"({"choices":[{"message":{"role":"assistant","content":"ok"},"finish_reason":"stop"}],"usage":{"prompt_tokens":-1}})"),
            "assistant");
        auto* done = std::get_if<m::Completed>(&result);
        check(done && done->response->usage.input_tokens == 0 &&
              done->response->usage.usage_anomaly == "negative:prompt_tokens");
        s::CompletionDecoder decoder("assistant");
        auto batch = feed_frame(
            &decoder, &config,
            frame(
                R"({"choices":[],"usage":{"prompt_tokens":"bad"},"prompt_cache_diagnostics":{"reason":"partial","other":"drop"}})"));
        auto* activity = std::get_if<m::Activity>(&batch.first);
        check(activity && activity->evidence.usage &&
              activity->evidence.usage->usage_anomaly == "invalid:prompt_tokens");
        auto error = feed_frame(
            &decoder, &config,
            frame(
                R"({"error":{"message":"failed"},"prompt_cache_diagnostics":{"reason":"refused"}})"));
        auto* failed = std::get_if<m::Failure>(&error.first);
        check(failed && failed->evidence.usage &&
              failed->evidence.usage->usage_anomaly == "invalid:prompt_tokens" &&
              failed->evidence.cache_diagnostics->at("reason") == "refused");
    }
    {
        s::CompletionDecoder decoder("assistant");
        feed_frame(&decoder, &config,
                   frame(R"({"choices":[{"delta":{"content":"hello"},"finish_reason":"stop"}]})"));
        check(protocol(
            feed_frame(&decoder, &config, frame(R"({"choices":[{"delta":{"content":"late"}}]})"))
                .first));
    }
    {
        auto config2 = config;
        config2.shape.value.assign("anthropic_messages");
        {
            s::AnthropicDecoder malformed("assistant");
            auto batch = feed_frame(
                &malformed, &config2,
                frame(
                    R"({"type":"message_start","message":{"role":"assistant","content":[],"id":"g",
                                           "usage":{"input_tokens":5,"service_tier":17}}})"));
            auto* refused = std::get_if<m::Failure>(&batch.first);
            check(refused && refused->diagnostic == "invalid messages usage service tier" &&
                  refused->evidence.usage && refused->evidence.usage->input_tokens == 5 &&
                  refused->extent == m::Extent::submitted);
        }
        {
            auto truncated = s::AnthropicDecoder::decode(
                &config2, parse(R"({"role":"assistant","id":"g","stop_reason":"max_tokens",
        "content":[{"type":"tool_use","id":"call-fixture","name":"fixture","input":{"partial":true}}],"usage":{"output_tokens":4}})"),
                "assistant");
            auto* receipt = std::get_if<m::Completed>(&truncated);
            check(receipt && receipt->response->finish_reason == ir::Finish::length &&
                  receipt->response->message.parts.empty() && receipt->response->message.replay &&
                  receipt->response->message.replay->payload.at("content").empty() &&
                  receipt->response->message.replay->source_payload &&
                  receipt->response->message.replay->source_payload->at("content").size() == 1);
        }
        auto start =
            R"({"type":"message_start","message":{"role":"assistant","content":[],"id":"g","usage":{"input_tokens":5}}})";
        s::AnthropicDecoder decoder("assistant");
        check(std::holds_alternative<m::Activity>(
            feed_frame(&decoder, &config2, frame(start)).first));
        check(std::holds_alternative<m::Activity>(
            feed_frame(
                &decoder, &config2,
                frame(
                    R"({"type":"content_block_start","index":0,"content_block":{"type":"text","text":""}})"))
                .first));
        auto delta = feed_frame(
            &decoder, &config2,
            frame(
                R"({"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"hello"}})"));
        check(std::get<m::TextDelta>(delta.first).text == "hello");
        auto closed =
            feed_frame(&decoder, &config2, frame(R"({"type":"content_block_stop","index":0})"));
        check(std::holds_alternative<m::ItemCommitted>(closed.first));
        check(std::holds_alternative<m::Activity>(
            feed_frame(
                &decoder, &config2,
                frame(
                    R"({"type":"message_delta","delta":{"stop_reason":"end_turn"},"usage":{"output_tokens":2}})"))
                .first));
        auto result = feed_frame(&decoder, &config2, frame(R"({"type":"message_stop"})"));
        auto* done = std::get_if<m::Completed>(&result.first);
        check(done && std::get<ir::Text>(done->response->message.parts[0]).text == "hello" &&
              done->response->usage.input_tokens == 5);
        for (
            auto bad :
            {R"({"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"early"}})",
             R"({"type":"message_start","message":null})", R"({"type":7})",
             R"({"type":"message_stop"})"}) {
            s::AnthropicDecoder invalid("assistant");
            check(protocol(feed_frame(&invalid, &config2, frame(bad)).first));
        }
        for (
            auto bad :
            {R"({"type":"content_block_start","index":1,"content_block":{"type":"text","text":""}})",
             R"({"type":"content_block_start","index":0,"content_block":{"type":"thinking","thinking":"","signature":5}})",
             R"({"type":"content_block_start","index":0,"content_block":{"type":"redacted_thinking","data":[]}})",
             R"({"type":"content_block_start","index":0,"content_block":{"type":"tool_use","id":"a","name":"f","input":7}})",
             R"({"type":"message_start","message":{"role":"assistant","content":[]}})"}) {
            s::AnthropicDecoder invalid("assistant");
            feed_frame(&invalid, &config2, frame(start));
            check(protocol(feed_frame(&invalid, &config2, frame(bad)).first));
        }
        for (
            auto bad :
            {R"({"type":"content_block_delta","index":1,"delta":{"type":"thinking_delta","thinking":"bad"}})",
             R"({"type":"content_block_delta","index":0,"delta":{"type":"signature_delta","signature":null}})",
             R"({"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"bad"}})",
             R"({"type":"content_block_stop","index":0})", R"({"type":"message_stop"})"}) {
            s::AnthropicDecoder invalid("assistant");
            feed_frame(&invalid, &config2, frame(start));
            feed_frame(
                &invalid, &config2,
                frame(
                    R"({"type":"content_block_start","index":0,"content_block":{"type":"thinking","thinking":""}})"));
            check(protocol(feed_frame(&invalid, &config2, frame(bad)).first));
        }
        auto overflow = s::AnthropicDecoder::decode(
            &config2,
            parse(
                R"({"role":"assistant","content":[{"type":"text","text":"x"}],"stop_reason":"end_turn",
                    "usage":{"input_tokens":9223372036854775807,"cache_read_input_tokens":1}})"),
            "assistant");
        check(protocol(transfer::move(overflow)));
        auto rejected = s::AnthropicDecoder::decode(
            &config2,
            parse(
                R"({"type":"error","error":{"type":"overloaded_error"},"usage":{"input_tokens":9223372036854775807,"cache_read_input_tokens":1}})"),
            "assistant");
        auto* provider = std::get_if<m::Failure>(&rejected);
        check(provider && provider->kind == m::FailureKind::provider &&
              provider->extent == m::Extent::submitted && provider->ir_error &&
              provider->provider_detail.at("error").at("type") == "overloaded_error");
        for (
            auto bad :
            {R"(null)", R"({"role":"assistant","content":null})",
             R"({"role":"assistant","content":[{"type":"thinking","thinking":"ok"}],"stop_reason":"end_turn"})",
             R"({"role":"assistant","content":[{"type":"tool_use","id":"c","name":"f","input":[]}],"stop_reason":"tool_use"})"})
            check(protocol(s::AnthropicDecoder::decode(&config2, parse(bad), "assistant")));
    }
    {
        auto config2 = config;
        config2.shape.value.assign("openai_response");
        auto created =
            R"({"type":"response.created","sequence_number":1,"response":{"id":"g","status":"in_progress","output":[]}})";
        auto item =
            R"({"type":"response.output_item.added","output_index":0,"item":{"type":"message","id":"m","role":"assistant","status":"in_progress","content":[]}})";
        auto block =
            R"({"type":"response.content_part.added","output_index":0,"content_index":0,"part":{"type":"output_text","text":""}})";
        auto delta =
            R"({"type":"response.output_text.delta","output_index":0,"content_index":0,"delta":"hi"})";
        auto text_done =
            R"({"type":"response.output_text.done","output_index":0,"content_index":0,"text":"hi"})";
        auto block_done =
            R"({"type":"response.content_part.done","output_index":0,"content_index":0,"part":{"type":"output_text","text":"hi"}})";
        auto item_done =
            R"({"type":"response.output_item.done","output_index":0,"item":{"type":"message","id":"m","status":"completed","role":"assistant","content":[{"type":"output_text","text":"hi"}]}})";
        auto completed =
            R"({"type":"response.completed","response":{"id":"g","status":"completed","output":[{"type":"message","id":"m","status":"completed","role":"assistant","content":[{"type":"output_text","text":"hi"}]}]}})";
        s::ResponsesDecoder decoder("assistant");
        for (auto wire : {created, item, block})
            check(std::holds_alternative<m::Activity>(
                feed_frame(&decoder, &config2, frame(wire)).first));
        auto text = feed_frame(&decoder, &config2, frame(delta));
        check(std::get<m::TextDelta>(text.first).text == "hi");
        check(std::holds_alternative<m::Activity>(
            feed_frame(&decoder, &config2, frame(text_done)).first));
        check(std::holds_alternative<m::Activity>(
            feed_frame(&decoder, &config2, frame(block_done)).first));
        check(std::holds_alternative<m::ItemCommitted>(
            feed_frame(&decoder, &config2, frame(item_done)).first));
        auto result = feed_frame(&decoder, &config2, frame(completed));
        auto* done = std::get_if<m::Completed>(&result.first);
        check(done && std::get<ir::Text>(done->response->message.parts[0]).text == "hi");
        for (auto bad : {item, block, delta, R"({"type":"response.created","response":null})",
                         R"({"type":7})", R"([])"}) {
            s::ResponsesDecoder invalid("assistant");
            check(protocol(feed_frame(&invalid, &config2, frame(bad)).first));
        }
        for (
            auto bad :
            {R"({"type":"response.output_item.added","output_index":1,"item":{"type":"message","content":[]}})",
             R"({"type":"response.output_item.added","output_index":0,"item":{"type":"function_call","call_id":2,"name":"test"}})",
             R"({"type":"response.output_item.added","output_index":0,"item":{"type":"message","content":null}})",
             R"({"type":"response.in_progress","sequence_number":1,"response":{"id":"g"}})"}) {
            s::ResponsesDecoder invalid("assistant");
            feed_frame(&invalid, &config2, frame(created));
            check(protocol(feed_frame(&invalid, &config2, frame(bad)).first));
        }
        for (
            auto bad :
            {R"({"type":"response.output_text.delta","output_index":0,"content_index":1,"delta":"bad"})",
             R"({"type":"response.output_text.delta","output_index":0,"content_index":0,"delta":5})",
             R"({"type":"response.content_part.done","output_index":0,"content_index":0,"part":{"type":"output_text","text":"changed"}})",
             item_done, completed}) {
            s::ResponsesDecoder invalid("assistant");
            for (auto wire : {created, item, block})
                feed_frame(&invalid, &config2, frame(wire));
            check(protocol(feed_frame(&invalid, &config2, frame(bad)).first));
        }
        for (
            auto bad :
            {R"({"status":"completed","output":[{"type":"reasoning","summary":7}]})",
             R"({"status":"completed","output":[{"type":"message","content":[{"type":"output_text","text":7}]}]})",
             R"({"status":"completed","output":[{"type":"function_call","call_id":"a","name":"b","arguments":false}]})",
             R"({"status":"completed","output":null})", R"({"status":false})"})
            check(protocol(s::ResponsesDecoder::decode(&config2, parse(bad), "assistant")));
    }
    {
        auto config2 = config;
        config2.shape.value.assign("gemini_interactions");
        auto created =
            R"({"event_type":"interaction.created","interaction":{"id":"g","steps":[]}})";
        auto start =
            R"({"event_type":"step.start","index":0,"step":{"type":"model_output","content":[]}})";
        auto delta = R"({"event_type":"step.delta","index":0,"delta":{"type":"text","text":"hi"}})";
        auto stop = R"({"event_type":"step.stop","index":0})";
        auto complete =
            R"({"event_type":"interaction.completed","interaction":{"id":"g","status":"completed","steps":[{"type":"model_output","content":[{"type":"text","text":"hi"}]}]}})";
        s::GeminiDecoder decoder("assistant", {});
        for (auto wire : {created, start})
            check(std::holds_alternative<m::Activity>(
                feed_frame(&decoder, &config2, frame(wire)).first));
        auto text = feed_frame(&decoder, &config2, frame(delta));
        check(std::get<m::TextDelta>(text.first).text == "hi");
        check(std::holds_alternative<m::ItemCommitted>(
            feed_frame(&decoder, &config2, frame(stop)).first));
        auto result = feed_frame(&decoder, &config2, frame(complete));
        auto* done = std::get_if<m::Completed>(&result.first);
        check(done && std::get<ir::Text>(done->response->message.parts[0]).text == "hi");
        for (
            auto raw :
            {R"({"status":"requires_action","steps":[{"type":"function_call","id":"c","name":"f"}]})",
             R"({"status":"requires_action","steps":[{"type":"function_call","id":"c","name":"f","arguments":null}]})"}) {
            auto outcome = s::GeminiDecoder::decode(&config2, parse(raw), "assistant", {});
            auto* done = std::get_if<m::Completed>(&outcome);
            check(done && done->replay == m::ReplayProof::exact && done->response->message.replay);
            auto const* replay = &*done->response->message.replay;
            check(replay->payload.at("steps").at(0).at("arguments") == ir::Json::object() &&
                  replay->source_payload &&
                  replay->source_payload->at("steps").dump() == parse(raw).at("steps").dump());
            auto facts = ir::encode_response_facts(done->response);
            check(std::get<ir::ResponseFacts>(facts).replay.has_source);
        }
        auto length = s::GeminiDecoder::decode(
            &config2, parse(R"({"status":"incomplete","steps":[]})"), "assistant", {});
        check(std::get<m::Completed>(length).response->finish_reason == ir::Finish::length);
        auto provider = s::GeminiDecoder::decode(
            &config2, parse(R"({"status":"failed","error":{"message":"refused"}})"), "assistant",
            {});
        check(std::get<m::Failure>(provider).kind == m::FailureKind::provider);
        for (auto bad :
             {start, delta, stop, R"({"event_type":"interaction.created","interaction":null})",
              R"({"event_type":5})"}) {
            s::GeminiDecoder invalid("assistant", {});
            check(protocol(feed_frame(&invalid, &config2, frame(bad)).first));
        }
        for (
            auto bad :
            {R"({"event_type":"step.start","index":1,"step":{"type":"model_output","content":[]}})",
             R"({"event_type":"step.start","index":0,"step":{"type":"function_call","id":7,"name":"f"}})",
             R"({"event_type":"step.start","index":0,"step":{"type":"thought","summary":7}})",
             R"({"event_type":"step.start","index":0,"step":{"type":"thought","signature":false}})"}) {
            s::GeminiDecoder invalid("assistant", {});
            feed_frame(&invalid, &config2, frame(created));
            check(protocol(feed_frame(&invalid, &config2, frame(bad)).first));
        }
        for (
            auto bad :
            {R"({"event_type":"step.delta","index":1,"delta":{"type":"text","text":"bad"}})",
             R"({"event_type":"step.delta","index":0,"delta":{"type":"text","text":5}})",
             R"({"event_type":"step.delta","index":0,"delta":{"type":"thought_signature","signature":"bad"}})",
             complete}) {
            s::GeminiDecoder invalid("assistant", {});
            for (auto wire : {created, start})
                feed_frame(&invalid, &config2, frame(wire));
            check(protocol(feed_frame(&invalid, &config2, frame(bad)).first));
        }
        {
            s::GeminiDecoder invalid("assistant", {});
            feed_frame(&invalid, &config2, frame(created));
            feed_frame(
                &invalid, &config2,
                frame(
                    R"({"event_type":"step.start","index":0,"step":{"type":"thought","signature":"existing"}})"));
            check(protocol(
                feed_frame(
                    &invalid, &config2,
                    frame(
                        R"({"event_type":"step.delta","index":0,"delta":{"type":"thought_signature","signature":"changed"}})"))
                    .first));
        }
        for (
            auto bad :
            {R"({"status":"requires_action","steps":[]})",
             R"({"status":"completed","steps":[{"type":"model_output","content":false}]})",
             R"({"status":"completed","steps":[{"type":"function_call","id":"c","name":"f","arguments":[]} ]})",
             R"({"status":"completed","steps":[{"type":"thought","summary":[{"type":"text","text":null}]}]})"})
            check(protocol(s::GeminiDecoder::decode(&config2, parse(bad), "assistant", {})));
    }
    {
        for (auto invalid : {std::string("\xc0\x80", 2), std::string("\xed\xa0\x80", 3),
                             std::string("\xf4\x90\x80\x80", 4), std::string("\xe2\x82", 2)}) {
            check(!s::valid_utf8(invalid));
            check(std::holds_alternative<m::Failure>(dump_sample(ir::Json(invalid))));
            auto object = ir::Json::object();
            wire_json::replace(&object[invalid], 1);
            check(std::holds_alternative<m::Failure>(s::dump_wire(&object)));
        }
        auto valid = dump_sample(ir::Json{{"中文", "🐔\n"}});
        check(std::holds_alternative<std::string>(valid) &&
              parse(std::get<0>(valid)) == ir::Json({{"中文", "🐔\n"}}));
        check(std::holds_alternative<m::Failure>(
            dump_sample(ir::Json(std::numeric_limits<double>::quiet_NaN()))));
        check(std::holds_alternative<m::Failure>(dump_sample(ir::Json::binary({1, 2}))));
        ir::Json deep = 0;
        for (unsigned i = 0; i < 130; ++i)
            wire_json::replace(&deep, ir::Json::array({std::exchange(deep, {})}));
        auto limit = s::dump_wire(&deep);
        check(std::get<m::Failure>(limit).ir_error == ir::ErrorKind::limit);
        struct RefusingStorage final {
            unsigned calls = 0;
            http::UploadChunk seal(std::string) {
                ++calls;
                return {};
            }
        };
        auto storage = flux_foundry::make_lite_ptr<RefusingStorage>();
        m::IoPort<m::WireStorage> port(storage);
        s::WireArray candidate;
        candidate.tail.push_back({{"role", "user"}, {"content", "ok"}});
        auto failure = candidate.freeze(port.get(), false, false);
        check(failure && failure->kind == m::FailureKind::unavailable && candidate.frozen.empty() &&
              candidate.frozen_items == 0);
        s::WireWriter writer(lease::access::make_rw(*port.get()));
        ir::Json sample = {{"field", "ok"}};
        writer.root(&sample, {}, nullptr);
        auto refusal = transfer::move(writer).finish();
        check(std::get<m::Failure>(refusal).kind == m::FailureKind::unavailable &&
              storage->calls == 2);
    }
    auto absent = s::validate_basic(&config, {}, {});
    check(absent && absent->kind == m::FailureKind::invalid_request &&
          absent->ir_error == ir::ErrorKind::schema);
    ir::Message msg;
    msg.role = ir::Role::user;
    msg.message_id.assign("user");
    msg.parts.emplace_back(ir::Text{"test"});
    auto messages = ir::NativeValues::seal_messages({transfer::move(msg)});
    check(std::holds_alternative<ir::MessageBatch>(messages));
    ir::Request request{std::get<ir::MessageBatch>(transfer::move(messages)), {}, {}, {}, {}, {}};
    request.policy.max_output_tokens = 1;
    auto valid = ir::NativeValues::seal_request(request);
    check(std::holds_alternative<ir::RequestRef>(valid) &&
          !s::validate_basic(&config, std::get<ir::RequestRef>(valid), {}));
    request.request_instructions.assign("unsupported root instructions");
    auto invalid = ir::NativeValues::seal_request(transfer::move(request));
    auto refused = s::validate_basic(&config, std::get<ir::RequestRef>(invalid), {});
    check(refused && refused->kind == m::FailureKind::unsupported &&
          refused->extent == m::Extent::not_submitted);
    for (auto value :
         {ir::Json::object(), ir::Json{{"input_tokens", -1}}, ir::Json{{"input_tokens", 1.5}}}) {
        auto result = decode(transfer::move(value));
        auto* f = std::get_if<m::Failure>(&result);
        check(f && f->kind == m::FailureKind::protocol && f->ir_error == ir::ErrorKind::schema);
    }
    {
        auto io = flux_foundry::make_lite_ptr<Io>();
        Settlement receipt;
        auto* state = &receipt;
        auto op = exchange(io, state);
        op->start({1});
        io->emit(http::Head{200, {}, http::ReceivedFraming::bytes});
        io->emit(http::Chunk{"{\"input_tokens\":13}"});
        check(!state->result);
        io->emit(http::End{});
        check(state->result && state->state == s::JoinState::joined &&
              std::get<m::Counted>(*state->result).input_tokens == 13);
    }
    {
        auto io = flux_foundry::make_lite_ptr<Io>();
        Settlement receipt;
        auto* state = &receipt;
        auto op = exchange(io, state);
        op->start({1});
        io->emit(http::Chunk{"body without head"});
        check(io->cancels == 1 && !state->result);
        io->emit(http::Cancelled{});
        check(state->result && state->state == s::JoinState::joined &&
              std::get<m::Failure>(*state->result).kind == m::FailureKind::protocol);
    }
    {
        auto io = flux_foundry::make_lite_ptr<Io>();
        io->refusals = 1;
        Settlement receipt;
        auto* state = &receipt;
        auto op = exchange(io, state);
        op->start({1});
        check(io->cancels == 1 && !state->result && io->pending.has_value());
        io->emit(http::Cancelled{});
        check(state->result && state->state == s::JoinState::joined &&
              std::get<m::Failure>(*state->result).kind == m::FailureKind::unavailable);
    }
    {
        auto io = flux_foundry::make_lite_ptr<Io>();
        io->refusals = 2;
        Settlement receipt;
        auto* state = &receipt;
        auto op = exchange(io, state);
        op->start({1});
        check(state->result && state->state == s::JoinState::unresolved &&
              std::get<m::Failure>(*state->result).extent == m::Extent::unknown);
    }
}
