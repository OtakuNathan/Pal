#include "async_observation.hpp"
#include <cstdlib>
#include <poll.h>
#include <semaphore>
namespace m = pal::native_v1::model;
void check(bool value) {
  if(!value) std::abort();
}
int main() {
  auto channel = std::make_shared<m::AsyncObservation>();
  auto opened = channel->opened();
  check(bool(opened.status) && opened.fd >= 0);
  auto refused = channel->preview();
  check(bool(refused.status) && channel->admit(refused.ticket) && channel->refuse(refused.ticket));
  check(channel->take(refused.ticket).status.code == m::PollCode::stale);
  for(unsigned i = 0; i < 32; ++i) {
    auto admitted = channel->preview();
    check(bool(admitted.status) && channel->admit(admitted.ticket));
    check(channel->preview().status.code == m::PollCode::busy);
    check(channel->close().code == m::PollCode::busy);
    check(channel->take({admitted.ticket.value + 1}).status.code == m::PollCode::stale);
    check(!channel->take(admitted.ticket).value);
    std::binary_semaphore ready{0};
    std::thread producer([channel, ticket = admitted.ticket, &ready] {
      check(channel->preview().status.code == m::PollCode::wrong_owner);
      check(channel->take(ticket).status.code == m::PollCode::wrong_owner);
      ready.acquire();
      channel->complete(ticket, m::HostObservation(m::Activity{200, {}}));
    });
    ready.release();
    pollfd descriptor{opened.fd, POLLIN, 0};
    check(::poll(&descriptor, 1, 1000) == 1 && (descriptor.revents & POLLIN));
    auto joined = channel->take(admitted.ticket);
    check(bool(joined.status) && joined.value.has_value());
    check(std::get<m::Activity>(joined.value->value).http_status == 200);
    check(channel->take(admitted.ticket).status.code == m::PollCode::stale);
    producer.join();
    descriptor.revents = 0;
    check(::poll(&descriptor, 1, 0) == 0); // no stale readiness credit
  }
  check(bool(channel->close()));
  check(channel->preview().status.code == m::PollCode::unavailable);
  auto lost = std::make_shared<m::AsyncObservation>();
  auto admission = lost->preview();
  check(lost->admit(admission.ticket));
  std::thread producer([lost, ticket = admission.ticket] { lost->complete(ticket, m::HostObservation(m::Cancelled{})); });
  producer.join();
  check(lost->after_producer_join() == m::PollRetire::abandoned);
  check(lost->preview().status.code == m::PollCode::unavailable);
}
