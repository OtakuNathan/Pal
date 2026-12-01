#include "websocket_bridge.hpp"
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>
using namespace pal::native_v1;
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
  ws::Bridge bridge(2);
  Port port;
  TraceSink trace;
  auto created = Resident::create({2, 8, 1}, port, trace, nullptr, &bridge);
  check(std::holds_alternative<std::unique_ptr<Resident>>(created));
  auto& resident = *std::get<std::unique_ptr<Resident>>(created);
  check(bridge.await_ready());
  ws::Connect config;
  config.url = argv[1];
  config.proxy = http::ProxyPolicy::direct;
  auto id = bridge.stage(std::move(config));
  check(id.has_value());
  auto mode = std::string_view(argv[2]);
  if(mode == "pre_cancel") {
    check(bridge.cancel(*id));
    check(std::holds_alternative<ws::Cancelled>(bridge.perform(*id, ws::Open{})));
  } else {
    check(std::holds_alternative<ws::Opened>(bridge.perform(*id, ws::Open{})));
    check(std::holds_alternative<ws::Sent>(bridge.perform(*id, ws::Send{{ws::MessageKind::text, "hello"}, 2000})));
    if(mode == "cancel" || mode == "shutdown") {
      std::thread cancel([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if(mode == "shutdown") resident.request_stop();
        else check(bridge.cancel(*id));
      });
      check(std::holds_alternative<ws::Cancelled>(bridge.perform(*id, ws::Receive{3000})));
      cancel.join();
    } else {
      auto value = bridge.perform(*id, ws::Receive{2000});
      auto* message = std::get_if<ws::Message>(&value);
      check(message && message->kind == ws::MessageKind::text && message->bytes == "hello");
      auto available = bridge.perform(*id, ws::Probe{});
      check(std::get<ws::Available>(available).open);
    }
  }
  check(bridge.close(*id));
  check(resident.stop_and_join().clean);
  std::cout << "passed\n";
}
