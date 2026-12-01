#include "http_bridge.hpp"
#include <cstdlib>
#include <iostream>
#include <thread>

using namespace pal::native_v1;
namespace h = pal::native_v1::http;
void check(bool b) {
  if(!b) std::abort();
}
struct Port final : EffectPort {
  Enqueue submit(Effect) noexcept override { return Enqueue::closed; }
  void cancel_generation(Ticket const&) noexcept override {}
};
struct TraceSink final : Observer {
  void observe(Trace const&) noexcept override {}
};
int main(int argc, char** argv) {
  check(argc == 3);
  h::Bridge bridge(2, 2);
  Port port;
  TraceSink trace;
  auto created = Resident::create({2, 8, 1}, port, trace, nullptr, &bridge);
  check(std::holds_alternative<std::unique_ptr<Resident>>(created));
  auto& resident = *std::get<std::unique_ptr<Resident>>(created);
  check(bridge.await_ready());
  auto pool = bridge.open_pool(h::ProxyPolicy::direct);
  check(pool.has_value());
  auto request = [&] { return h::Request{"POST", argv[1], {{"X-Arbitrary", "one"}, {"X-Arbitrary", "two"}}, std::string("\0\xff\x80", 3)}; };
  auto a = bridge.submit(*pool, request());
  check(std::holds_alternative<h::RequestId>(a));
  auto id = std::get<h::RequestId>(a);
  check(bridge.retire(*pool));
  check(std::holds_alternative<h::Failure>(bridge.submit(*pool, request())));
  if(std::string_view(argv[2]) == "pre_cancel") {
    check(bridge.close_request(id));
  } else if(std::string_view(argv[2]) == "cancel") {
    std::thread cancel([&] {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      check(bridge.cancel(id));
    });
    check(std::holds_alternative<h::Cancelled>(bridge.next(id)));
    cancel.join();
  } else {
    auto head = bridge.next(id);
    check(std::holds_alternative<h::Head>(head));
    std::string bytes;
    for(;;) {
      auto o = bridge.next(id);
      if(std::holds_alternative<h::End>(o)) break;
      check(std::holds_alternative<h::Chunk>(o));
      bytes += std::get<h::Chunk>(o).bytes;
    }
    check(bytes == std::string("\0\xff\x80", 3));
  }
  check(bridge.close_request(id));
  check(resident.stop_and_join().clean);
  std::cout << "passed\n";
}
