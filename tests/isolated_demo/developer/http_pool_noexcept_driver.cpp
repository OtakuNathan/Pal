#include "pal_native/http.hpp"
#include "sse.hpp"
#include "upload_cursor.hpp"
#include <uv.h>
#include <array>
#include <cstdlib>
#include <iostream>
#include <source_location>
#include <thread>
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
#error "HTTP pool driver must compile without exceptions"
#endif
using namespace pal::native_v1::http;
void check(bool ok, std::source_location loc = std::source_location::current()) {
  if(!ok) {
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
  void resume(Observation&& value) noexcept override {
    ++state->calls;
    state->cancelled = std::holds_alternative<Cancelled>(value);
  }
};
int main() {
  detail::SseParser parser(128);
  std::vector<SseEvent> events;
  for(char byte : std::string("\xef\xbb\xbf"
                              "id: one\r\ndata: first\r\ndata: second\r\nretry: 42\r\n\r\n")) {
    auto result = parser.push(byte);
    check(result.code == detail::SseCode::ok);
    if(result.event) events.push_back(std::move(*result.event));
  }
  check(events.size() == 1 && events[0].id == "one" && events[0].data == "first\nsecond" && events[0].retry_ms == 42);
  detail::SseParser line_limit(3);
  for(char c : std::string("abc")) check(line_limit.push(c).code == detail::SseCode::ok);
  check(line_limit.push('d').code == detail::SseCode::limit && line_limit.push('\n').code == detail::SseCode::limit);
  detail::SseParser utf8(32);
  check(utf8.push(char(0xff)).code == detail::SseCode::ok);
  check(utf8.push('\n').code == detail::SseCode::protocol && utf8.push('a').code == detail::SseCode::protocol);
  detail::SseParser event_limit(9);
  detail::SseCode event_status = detail::SseCode::ok;
  for(char c : std::string("data: abc\ndata: def\ndata: ghi\n")) event_status = event_limit.push(c).code;
  check(event_status == detail::SseCode::limit);
  detail::UploadCursor unsealed(ChunkBody{{UploadChunk{}}});
  check(unsealed.status() == detail::UploadCode::unsealed);
  detail::UploadCursor cursor(ChunkBody{{Pool::seal_upload_chunk("ab"), Pool::seal_upload_chunk({}), Pool::seal_upload_chunk("cd")}});
  std::array<char, 4> bytes{};
  check(cursor.status() == detail::UploadCode::ok && cursor.size() == 4 && cursor.read(bytes) == 4 && cursor.consumed() == 4);
  check(std::string(bytes.data(), bytes.size()) == "abcd");
  uv_loop_t loop{};
  check(uv_loop_init(&loop) == 0);
  auto refused = Pool::create(loop, 0);
  check(!refused && refused.status.code == PoolInitCode::invalid_capacity);
  auto created = Pool::create(loop, 2, {}, ProxyPolicy::direct);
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
  auto second = Pool::create(loop, 2, {}, ProxyPolicy::direct);
  check(bool(second));
  pool = std::move(second.pool);
  auto issued = pool->submit(Request{"GET", "http://127.0.0.1:1"});
  check(std::holds_alternative<RequestId>(issued));
  auto id = std::get<RequestId>(issued);
  auto observation = std::make_shared<ProbeState>();
  auto owner = std::make_shared<Probe>(observation);
  std::weak_ptr<Probe> lifetime = owner;
  check(pool->next(id, ReceiverPin(owner)) == NextAdmission::queued);
  owner.reset();
  check(!lifetime.expired());
  auto refused_owner = std::make_shared<Probe>(observation);
  std::weak_ptr<Probe> refused_lifetime = refused_owner;
  check(pool->next(id, ReceiverPin(std::move(refused_owner))) == NextAdmission::busy);
  check(refused_lifetime.expired());
  check(pool->cancel(id));
  pool->retire();
  check(uv_run(&loop, UV_RUN_DEFAULT) == 0 && pool->closed());
  check(observation->calls == 1 && observation->cancelled && lifetime.expired());
  pool.reset();
  check(uv_loop_close(&loop) == 0);
  std::cout << "native HTTP typed setup, SSE framing, upload admission and generated drain verified\n";
}
