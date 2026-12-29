#include "../../../src/include/pal_native/transfer.hpp"
#include "../../../src/model/shapes/frozen_projection.hpp"
#include "../../../src/model/shapes/cache_marker.hpp"
#include "../../../src/transport/upload_cursor.hpp"
#include <cstdlib>
#include <iostream>
#include <new>
#include <source_location>

namespace n = pal::native_v1;
namespace m = n::model;
namespace s = m::shapes;
namespace http = n::http;
namespace ir = n::ir;

namespace pal::native_v1::http {
UploadChunk Pool::seal_upload_text_chunk(std::string bytes) {
    if (!utf8::valid_utf8(bytes))
        return {};
    return UploadChunk(pal::native_v1::transfer::move(bytes), true);
}
}

namespace {
#define check(...) check_at((__VA_ARGS__), std::source_location::current())
void check_at(bool ok, std::source_location where) {
    if (!ok) {
        std::cerr << "capped wire packer check failed at " << where.line() << '\n';
        std::abort();
    }
}
struct Storage final {
    std::size_t calls = 0, limit = 0;
    std::optional<std::size_t> refuse_at;
    http::UploadChunk seal(std::string bytes) {
        return http::Pool::seal_upload_text_chunk(n::transfer::move(bytes));
    }
    std::unique_ptr<http::UploadArena> reserve_upload(std::size_t n) {
        ++calls;
        if (refuse_at && calls == *refuse_at)
            return {};
        limit = std::max(limit, n);
        auto bytes = pal::native_v1::storage::try_array<char>(n);
        check(bool(bytes));
        return pal::native_v1::storage::try_owner<http::UploadArena>(
            pal::native_v1::transfer::move(bytes), n);
    }
};
using Chunks = std::vector<http::UploadChunk>;
std::string body(Chunks chunks) {
    http::detail::UploadCursor reader(http::ChunkBody{n::transfer::move(chunks)});
    check(reader.status() == http::detail::UploadCode::ok);
    std::string value(reader.size(), '\0');
    check(reader.read(value) == value.size());
    return value;
}
s::PackedWireSuffix prepared(m::WireStorage* storage, s::CappedWireLane const* lane,
                             std::span<http::UploadChunk const> chunks, std::size_t cap) {
    auto result = s::pack_frozen_run(storage, lane, chunks, cap);
    if (auto* error = std::get_if<m::Failure>(&result))
        std::cerr << error->diagnostic << '\n';
    auto* packed = std::get_if<std::optional<s::PackedWireSuffix>>(&result);
    check(packed && packed->has_value());
    return *std::get<0>(n::transfer::move(result));
}
void test_rollover() {
    constexpr std::size_t cap = 64;
    auto storage = flux_foundry::make_lite_ptr<Storage>();
    m::IoPort<m::WireStorage> port(storage);
    s::CappedWireLane lane;
    Chunks chunks{storage->seal(std::string(cap * 4, 'x'))};
    s::commit_wire_suffix(&lane, &chunks, chunks.size(), prepared(port.get(), &lane, chunks, cap));
    check(chunks.size() == 4 && lane.packed == 4 && storage->limit == cap);
    auto pinned = chunks;
    const auto before = storage->calls;
    chunks.push_back(storage->seal(std::string(cap - 1, 'y') + "中+"));
    auto rollover = prepared(port.get(), &lane, chunks, cap);
    check(rollover.first == pinned.size());
    s::commit_wire_suffix(&lane, &chunks, chunks.size(), n::transfer::move(rollover));
    check(storage->calls == before + 2 && chunks.size() == 6 &&
          chunks[4].bytes().size() == cap - 1);
    check(std::ranges::all_of(chunks,
                              [](auto c) { return c.utf8_proved() && c.bytes().size() <= cap; }));
    check(std::equal(pinned.begin(), pinned.end(), chunks.begin()));
    check(body(chunks) == body(pinned) + std::string(cap - 1, 'y') + "中+");

    // One byte of slack cannot fit the first UTF-8 character of a new
    // oversized sealed tool result. Seal that tail as-is and continue.
    s::CappedWireLane near_lane;
    Chunks near{storage->seal(std::string(2 * cap - 1, 'x'))};
    s::commit_wire_suffix(&near_lane, &near, near.size(),
                          prepared(port.get(), &near_lane, near, cap));
    auto near_pinned = near;
    auto huge = "中" + std::string(cap * 3, 'z') + "中文";
    near.push_back(storage->seal(huge));
    s::commit_wire_suffix(&near_lane, &near, near.size(),
                          prepared(port.get(), &near_lane, near, cap));
    near.push_back(storage->seal("small continuation"));
    s::commit_wire_suffix(&near_lane, &near, near.size(),
                          prepared(port.get(), &near_lane, near, cap));
    check(std::equal(near_pinned.begin(), near_pinned.end(), near.begin()));
    check(body(near) == body(near_pinned) + huge + "small continuation");

    // Simulate an older snapshot whose owned tail was advanced by another
    // candidate. A fork gets independent append authority, never rewrites it.
    auto fork_lane = lane;
    auto fork = chunks;
    chunks.push_back(storage->seal("new-main"));
    s::commit_wire_suffix(&lane, &chunks, chunks.size(), prepared(port.get(), &lane, chunks, cap));
    auto copied_main = body(chunks);
    fork.push_back(storage->seal("fork-only"));
    s::commit_wire_suffix(&fork_lane, &fork, fork.size(),
                          prepared(port.get(), &fork_lane, fork, cap));
    check(body(chunks) == copied_main && body(fork).ends_with("中+fork-only"));

    auto fail = chunks;
    fail.push_back(storage->seal(std::string(cap * 3, 'z')));
    const auto intact = body(fail);
    storage->refuse_at.emplace(storage->calls + 2);
    auto refused = s::pack_frozen_run(port.get(), &lane, fail, cap);
    auto* answer = std::get_if<std::optional<s::PackedWireSuffix>>(&refused);
    check(answer && !*answer && body(fail) == intact && body(chunks) == copied_main);
    storage->refuse_at.reset();
    s::commit_wire_suffix(&lane, &fail, fail.size(), prepared(port.get(), &lane, fail, cap));
    check(body(fail) == intact);
}
m::MarkerSelection fixture_paths(m::MarkerSelectionFacts facts) noexcept {
    return {facts.stable, std::exchange(facts.recent, {})};
}
void test_marker_at_split() {
    constexpr auto strategy = m::CommonStrategy::bind<fixture_paths>();
    s::MarkerProjection marks({s::MarkerMode::explicit_tail, false, 4},
                              lease::access::make_ro(strategy));
    check(!marks.begin(false, false));
    auto make = [](char const* id) {
        ir::Message m;
        m.role = ir::Role::user;
        m.message_id.assign(id);
        m.prompt_region = ir::Region::settled_history;
        return m;
    };
    auto first = make("first"), second = make("second");
    m::MarkerPath p0{0, s::MarkerLane::content, 0}, p1{1, s::MarkerLane::content, 0};
    marks.observe(ir::MessageView(lease::access::make_ro(std::as_const(first))), p0, {}, {});
    marks.observe(ir::MessageView(lease::access::make_ro(std::as_const(second))), p1, {}, {});
    auto item = [](std::string str) {
        return ir::Json{{"role", "user"},
                        {"content", ir::Json::array({{{"type", "input_text"},
                                                      {"text", n::transfer::move(str)}}})}};
    };
    auto items = ir::Json::array({item("marker exact block edge"), item("中文 suffix")});
    std::string probe;
    std::vector<s::MarkerOffset> offsets;
    check(!s::append_marker_item(&items.at(0), std::span(&p0, 1), &probe, &offsets));
    check(offsets.size() == 1 && offsets[0].offset > 4);
    auto cap = offsets[0].offset;
    auto storage = flux_foundry::make_lite_ptr<Storage>();
    m::IoPort<m::WireStorage> port(storage);
    Chunks chunks;
    std::size_t frozen = 0;
    check(!marks.freeze(&chunks, &frozen, &items, 0, 1, port.get(), false));
    check(!marks.freeze(&chunks, &frozen, &items, 1, 1, port.get(), false));
    auto expected = chunks;
    auto empty = ir::Json::array();
    check(!marks.apply(&empty, &expected, frozen));
    s::CappedWireLane lane;
    auto p = prepared(port.get(), &lane, chunks, cap);
    check(p.blocks.size() > 1 && p.blocks.front().bytes().size() == cap);
    check(!marks.pack_prefix(chunks, p.first, chunks.size(), p.blocks));
    s::commit_wire_suffix(&lane, &chunks, chunks.size(), n::transfer::move(p));
    check(!marks.apply(&empty, &chunks, frozen));
    check(body(chunks) == body(expected));
    check(body(chunks).find("prompt_cache_breakpoint") != std::string::npos);
}
}
int main() {
    test_rollover();
    test_marker_at_split();
}
