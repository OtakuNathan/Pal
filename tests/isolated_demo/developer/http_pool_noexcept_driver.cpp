#include "pal_native/http.hpp"
#include "sse.hpp"
#include "upload_cursor.hpp"
#include <uv.h>
#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <source_location>
#include <thread>
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
#error "HTTP pool driver must compile without exceptions"
#endif
using namespace pal::native_v1::http;
void check(bool ok, std::source_location loc = std::source_location::current()) {
    if (!ok) {
        std::cerr << "native HTTP pool contract failed at " << loc.line() << "\n";
        std::abort();
    }
}
struct ProbeState {
    unsigned calls = 0;
    bool cancelled = false;
};
struct Probe final : Receiver {
    std::shared_ptr<ProbeState> state;
    explicit Probe(std::shared_ptr<ProbeState> value) : state(std::move(value)) {}
    void resume(Observation value) noexcept override {
        ++state->calls;
        state->cancelled = std::holds_alternative<Cancelled>(value);
    }
};
int main() {
    detail::SseParser parser(128);
    std::vector<SseEvent> events;
    for (char byte : std::string("\xef\xbb\xbf"
                                 "id: one\r\ndata: first\r\ndata: second\r\nretry: 42\r\n\r\n")) {
        auto result = parser.push(byte);
        check(result.code == detail::SseCode::ok);
        if (result.event)
            events.push_back(std::move(*result.event));
    }
    check(events.size() == 1 && events[0].id == "one" && events[0].data == "first\nsecond" &&
          events[0].retry_ms == 42);
    detail::SseParser line_limit(3);
    for (char c : std::string("abc"))
        check(line_limit.push(c).code == detail::SseCode::ok);
    check(line_limit.push('d').code == detail::SseCode::limit &&
          line_limit.push('\n').code == detail::SseCode::limit);
    detail::SseParser utf8(32);
    check(utf8.push(char(0xff)).code == detail::SseCode::ok);
    check(utf8.push('\n').code == detail::SseCode::protocol &&
          utf8.push('a').code == detail::SseCode::protocol);
    detail::SseParser event_limit(9);
    detail::SseCode event_status = detail::SseCode::ok;
    for (char c : std::string("data: abc\ndata: def\ndata: ghi\n"))
        event_status = event_limit.push(c).code;
    check(event_status == detail::SseCode::limit);
    detail::UploadCursor unsealed(ChunkBody{{UploadChunk{}}});
    check(unsealed.status() == detail::UploadCode::unsealed);
    auto text = Pool::seal_upload_text_chunk("a\xe4\xb8\x96z");
    check(text && text.utf8_proved());
    auto aligned = text.slice(1, 3), split = text.slice(2, 2);
    check(aligned && aligned->utf8_proved() && split && !split->utf8_proved());
    check(!Pool::seal_upload_text_chunk("\xe4") && !Pool::seal_upload_chunk("ascii").utf8_proved());
    auto backing = Pool::seal_upload_chunk("!abcd?");
    auto middle = backing.slice(1, 4);
    check(middle && middle->bytes() == "abcd" &&
          middle->bytes().data() == backing.bytes().data() + 1);
    auto first = middle->slice(0, 2), last = middle->slice(2, 2), empty = middle->slice(4, 0);
    check(first && last && empty && *empty && empty->bytes().empty());
    check(first->bytes().data() == middle->bytes().data() &&
          last->bytes().data() == middle->bytes().data() + 2);
    check(!middle->slice(3, 2) && !middle->slice(5, 0) &&
          !middle->slice(0, std::numeric_limits<std::size_t>::max()));
    check(!UploadChunk{}.slice(0, 0));
    check(*first != *last && middle->slice(0, 4) == middle);
    backing = {};
    middle.reset();
    detail::UploadCursor cursor(ChunkBody{{*first, *empty, *last}});
    first.reset();
    empty.reset();
    last.reset();
    std::array<char, 4> bytes{};
    check(cursor.status() == detail::UploadCode::ok && cursor.size() == 4);
    check(cursor.read(std::span(bytes).first(3)) == 3 && cursor.consumed() == 3);
    check(cursor.read(std::span(bytes).last(1)) == 1 && cursor.consumed() == 4);
    check(cursor.read(bytes) == 0 && std::string(bytes.data(), bytes.size()) == "abcd");
    auto value = Pool::seal_upload_chunk("abcdef"), unrelated = Pool::seal_upload_chunk("tail");
    auto mark = Pool::seal_upload_chunk("!");
    ChunkBody body{{value, unrelated}};
    std::array<UploadInsertion, 2> patches{{{0, 2, value, mark}, {0, 4, value, mark}}};
    auto inserted = insert_upload_chunks(body, patches);
    check(std::holds_alternative<ChunkBody>(inserted));
    auto& chunks = std::get<ChunkBody>(inserted).chunks;
    check(chunks.size() == 6 && chunks[0].bytes() == "ab" && chunks[1] == mark &&
          chunks[2].bytes() == "cd" && chunks[3] == mark && chunks[4].bytes() == "ef" &&
          chunks[5] == unrelated);
    check(chunks[0].bytes().data() == value.bytes().data() &&
          chunks[2].bytes().data() == value.bytes().data() + 2 &&
          chunks[4].bytes().data() == value.bytes().data() + 4);
    auto invalid_patch = patches;
    invalid_patch[0].source = Pool::seal_upload_chunk("abcdef");
    check(std::get<UploadPatchError>(insert_upload_chunks(body, invalid_patch)) ==
          UploadPatchError::stale_source);
    invalid_patch = patches;
    invalid_patch[1].offset = 2;
    check(std::get<UploadPatchError>(insert_upload_chunks(body, invalid_patch)) ==
          UploadPatchError::unordered);
    invalid_patch[1].offset = 7;
    check(std::get<UploadPatchError>(insert_upload_chunks(body, invalid_patch)) ==
          UploadPatchError::invalid_offset);
    invalid_patch[1].offset = 4;
    invalid_patch[1].inserted = {};
    check(std::get<UploadPatchError>(insert_upload_chunks(body, invalid_patch)) ==
          UploadPatchError::unsealed);

    uv_loop_t loop{};
    check(uv_loop_init(&loop) == 0);
    auto refused = Pool::create(&loop, 0);
    check(!refused && refused.status.code == PoolInitCode::invalid_capacity);
    auto created = Pool::create(&loop, 2, {}, ProxyPolicy::direct);
    check(bool(created));
    auto pool = std::move(created.pool);
    std::thread foreign([&] {
        auto admission = pool->submit(Request{});
        check(std::get<Failure>(admission).kind == FailureKind::closed);
        check(!pool->closed());
    });
    foreign.join();
    Request invalid{"POST", "http://127.0.0.1:1"};
    invalid.chunk_body = ChunkBody{{UploadChunk{}}};
    auto admission = pool->submit(std::move(invalid));
    check(std::get<Failure>(admission).kind == FailureKind::invalid_request);
    pool->retire();
    auto late = pool->submit(Request{"GET", "http://127.0.0.1:1"});
    check(std::get<Failure>(late).kind == FailureKind::closed);
    check(uv_run(&loop, UV_RUN_DEFAULT) == 0 && pool->closed());
    pool->shutdown();
    pool.reset();
    auto second = Pool::create(&loop, 2, {}, ProxyPolicy::direct);
    check(bool(second));
    pool = std::move(second.pool);
    auto issued = pool->submit(Request{"GET", "http://127.0.0.1:1"});
    check(std::holds_alternative<RequestId>(issued));
    auto id = std::get<RequestId>(issued);
    auto observation = std::make_shared<ProbeState>();
    auto owner = std::make_shared<Probe>(observation);
    std::weak_ptr<Probe> lifetime = owner;
    check(pool->next(id, ReceiverPin::callback([target = owner](auto reply) noexcept {
                         target->resume(std::move(reply));
                     })) == NextAdmission::queued);
    owner.reset();
    check(!lifetime.expired());
    auto refused_owner = std::make_shared<Probe>(observation);
    std::weak_ptr<Probe> refused_lifetime = refused_owner;
    check(pool->next(
              id, ReceiverPin::callback([target = std::move(refused_owner)](auto reply) noexcept {
                  target->resume(std::move(reply));
              })) == NextAdmission::busy);
    check(refused_lifetime.expired());
    check(pool->cancel(id));
    pool->retire();
    check(uv_run(&loop, UV_RUN_DEFAULT) == 0 && pool->closed());
    check(observation->calls == 1 && observation->cancelled && lifetime.expired());
    pool.reset();
    check(uv_loop_close(&loop) == 0);
    std::cout
        << "native HTTP typed setup, SSE framing, upload admission and generated drain verified\n";
}
