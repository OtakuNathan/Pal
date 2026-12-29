#include <pal_native/transfer.hpp>
#include <utility>
#include "cancellation_probe.hpp"
#include <pal_native/bind_once.hpp>
#include "pal_native/http.hpp"
#include "sse.hpp"
#include "upload_cursor.hpp"
#include <uv.h>
#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <source_location>
#include "fixture_worker.hpp"
namespace transfer = pal::native_v1::transfer;
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
#error "HTTP pool driver must compile without exceptions"
#endif
using namespace pal::native_v1::http;
void check(bool ok, std::source_location loc) {
    if (!ok) {
        std::cerr << "native HTTP pool contract failed at " << loc.line() << "\n";
        std::abort();
    }
}
#define CHECK(expr) check((expr), std::source_location::current())

int main() {
    detail::SseParser parser(128);
    std::vector<SseEvent> events;
    for (char byte : std::string("\xef\xbb\xbf"
                                 "id: one\r\ndata: first\r\ndata: second\r\nretry: 42\r\n\r\n")) {
        auto result = parser.push(byte);
        CHECK(result.code == detail::SseCode::ok);
        if (result.event)
            events.push_back(std::exchange(result.event, {}).value());
    }
    CHECK(events.size() == 1 && events[0].id == "one" && events[0].data == "first\nsecond" &&
          events[0].retry_ms == 42);
    detail::SseParser line_limit(3);
    for (char c : std::string("abc"))
        CHECK(line_limit.push(c).code == detail::SseCode::ok);
    CHECK(line_limit.push('d').code == detail::SseCode::limit &&
          line_limit.push('\n').code == detail::SseCode::limit);
    detail::SseParser utf8(32);
    CHECK(utf8.push(char(0xff)).code == detail::SseCode::ok);
    CHECK(utf8.push('\n').code == detail::SseCode::protocol &&
          utf8.push('a').code == detail::SseCode::protocol);
    detail::SseParser event_limit(9);
    detail::SseCode event_status = detail::SseCode::ok;
    for (char c : std::string("data: abc\ndata: def\ndata: ghi\n"))
        event_status = event_limit.push(c).code;
    CHECK(event_status == detail::SseCode::limit);
    detail::UploadCursor unsealed(ChunkBody{{UploadChunk{}}});
    CHECK(unsealed.status() == detail::UploadCode::unsealed);
    auto text = Pool::seal_upload_text_chunk("a\xe4\xb8\x96z");
    CHECK(text && text.utf8_proved());
    auto aligned = text.slice(1, 3), split = text.slice(2, 2);
    CHECK(aligned && aligned->utf8_proved() && split && !split->utf8_proved());
    CHECK(!Pool::seal_upload_text_chunk("\xe4") && !Pool::seal_upload_chunk("ascii").utf8_proved());
    auto backing = Pool::seal_upload_chunk("!abcd?");
    auto middle = backing.slice(1, 4);
    CHECK(middle && middle->bytes() == "abcd" &&
          middle->bytes().data() == backing.bytes().data() + 1);
    auto first = middle->slice(0, 2), last = middle->slice(2, 2), empty = middle->slice(4, 0);
    CHECK(first && last && empty && *empty && empty->bytes().empty());
    CHECK(first->bytes().data() == middle->bytes().data() &&
          last->bytes().data() == middle->bytes().data() + 2);
    CHECK((!middle->slice(3, 2) && !middle->slice(5, 0) &&
           !middle->slice(0, std::numeric_limits<std::size_t>::max())));
    CHECK((!UploadChunk{}.slice(0, 0)));
    CHECK((*first != *last && middle->slice(0, 4) == middle));
    backing.reset();
    middle.reset();
    detail::UploadCursor cursor(ChunkBody{{*first, *empty, *last}});
    first.reset();
    empty.reset();
    last.reset();
    std::array<char, 4> bytes{};
    CHECK(cursor.status() == detail::UploadCode::ok && cursor.size() == 4);
    CHECK(cursor.read(std::span(bytes).first(3)) == 3 && cursor.consumed() == 3);
    CHECK(cursor.read(std::span(bytes).last(1)) == 1 && cursor.consumed() == 4);
    CHECK((cursor.read(bytes) == 0 && std::string(bytes.data(), bytes.size()) == "abcd"));
    auto value = Pool::seal_upload_chunk("abcdef"), unrelated = Pool::seal_upload_chunk("tail");
    auto mark = Pool::seal_upload_chunk("!");
    ChunkBody body{{value, unrelated}};
    std::array<UploadInsertion, 2> patches{{{0, 2, value, mark}, {0, 4, value, mark}}};
    auto inserted = insert_upload_chunks(body, patches);
    CHECK(std::holds_alternative<ChunkBody>(inserted));
    auto chunks = std::get<ChunkBody>(transfer::move(inserted)).chunks;
    CHECK(chunks.size() == 6 && chunks[0].bytes() == "ab" && chunks[1] == mark &&
          chunks[2].bytes() == "cd" && chunks[3] == mark && chunks[4].bytes() == "ef" &&
          chunks[5] == unrelated);
    CHECK(chunks[0].bytes().data() == value.bytes().data() &&
          chunks[2].bytes().data() == value.bytes().data() + 2 &&
          chunks[4].bytes().data() == value.bytes().data() + 4);
    auto stale_patch = patches;
    lease::access::make_rw(stale_patch[0].source).assign(Pool::seal_upload_chunk("abcdef"));
    CHECK((std::get<UploadPatchError>(insert_upload_chunks(body, stale_patch)) ==
           UploadPatchError::stale_source));
    auto invalid_patch = patches;
    invalid_patch[1].offset = 2;
    CHECK((std::get<UploadPatchError>(insert_upload_chunks(body, invalid_patch)) ==
           UploadPatchError::unordered));
    invalid_patch[1].offset = 7;
    CHECK((std::get<UploadPatchError>(insert_upload_chunks(body, invalid_patch)) ==
           UploadPatchError::invalid_offset));
    invalid_patch[1].offset = 4;
    invalid_patch[1].inserted.reset();
    CHECK((std::get<UploadPatchError>(insert_upload_chunks(body, invalid_patch)) ==
           UploadPatchError::unsealed));

    uv_loop_t loop{};
    CHECK(uv_loop_init(&loop) == 0);
    auto refused = Pool::create(&loop, 0);
    CHECK(!refused && refused.status.code == PoolInitCode::invalid_capacity);
    auto created = Pool::create(&loop, 2, {}, ProxyPolicy::direct);
    CHECK(bool(created));
    auto pool = std::exchange(created.pool, {});
    {
        fixture::Worker foreign(pal::native_v1::ff_static::bind_once(
            [](auto owner) noexcept {
                auto admission = owner->submit(Request{});
                CHECK(std::get<Failure>(admission).kind == FailureKind::closed);
                CHECK(!owner->closed());
            },
            lease::access::make_rw<lease::access::shared>(*pool)));
        foreign.join();
    }
    Request invalid{"POST", "http://127.0.0.1:1", {}, {}};
    invalid.chunk_body.emplace(ChunkBody{{UploadChunk{}}});
    auto admission = pool->submit(transfer::move(invalid));
    CHECK(std::get<Failure>(admission).kind == FailureKind::invalid_request);
    pool->retire();
    auto late = pool->submit(Request{"GET", "http://127.0.0.1:1", {}, {}});
    CHECK(std::get<Failure>(late).kind == FailureKind::closed);
    CHECK((uv_run(&loop, UV_RUN_DEFAULT) == 0 && pool->closed()));
    pool->shutdown();
    pool.reset();
    auto second = Pool::create(&loop, 2, {}, ProxyPolicy::direct);
    CHECK(bool(second));
    auto active = transfer::move(second).pool;
    auto issued = active->submit(Request{"GET", "http://127.0.0.1:1", {}, {}});
    CHECK(std::holds_alternative<RequestId>(issued));
    auto id = std::get<RequestId>(issued);
    fixture::CancellationProbe queued, busy;
    CHECK((active->next(id, queued.receiver<ReceiverPin, Cancelled>()) == NextAdmission::queued));
    CHECK(queued.waiting());
    CHECK((active->next(id, busy.receiver<ReceiverPin, Cancelled>()) == NextAdmission::busy));
    CHECK(busy.refused());
    CHECK(active->cancel(id));
    active->retire();
    CHECK((uv_run(&loop, UV_RUN_DEFAULT) == 0 && active->closed()));
    CHECK(queued.cancelled() && busy.refused());
    active.reset();
    CHECK(uv_loop_close(&loop) == 0);
    std::cout
        << "native HTTP typed setup, SSE framing, upload admission and generated drain verified\n";
}
