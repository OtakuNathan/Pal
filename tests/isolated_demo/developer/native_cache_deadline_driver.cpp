#include "cache_deadline.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Cache deadline policy must compile without exceptions
#endif
namespace r = pal::native_v1::model::reminder;
namespace c = pal::native_v1::model::cache_configuration;
#define REQUIRE(expr)                                                                                                                                          \
  do {                                                                                                                                                         \
    if(!(expr)) {                                                                                                                                              \
      std::fprintf(stderr, "failed: %s\n", #expr);                                                                                                             \
      std::abort();                                                                                                                                            \
    }                                                                                                                                                          \
  } while(false)
static r::Receipt observation(double remaining, std::uint64_t tokens, bool eligible = true, bool present = true) {
  r::Receipt answer;
  answer.present = present;
  answer.eligible = eligible;
  answer.basis = {"scope", "binding", "epoch", "endpoint", "model", "provider", "source", 1800, 0, 0.};
  answer.context_tokens = tokens;
  answer.remaining = remaining;
  return answer;
}
static r::DeadlinePlan ready(c::View settings, r::Receipt observed, double sampled_at, double now) {
  auto value = r::plan_deadline(std::move(settings), std::move(observed), 1, sampled_at, now);
  REQUIRE(std::holds_alternative<r::DeadlinePlan>(value));
  return std::get<r::DeadlinePlan>(std::move(value));
}
int main(int argc, char** argv) {
  if(argc == 8) {
    c::View settings{c::Mode::reminder, std::strcmp(argv[1], "true") == 0, argv[2], argv[3]};
    auto observed =
        observation(std::strtod(argv[4], nullptr), std::strtoull(argv[5], nullptr, 10), std::strcmp(argv[6], "true") == 0, std::strcmp(argv[7], "true") == 0);
    auto value = r::plan_deadline(std::move(settings), std::move(observed), 1, 0., 0.);
    if(auto* scheduled = std::get_if<r::DeadlinePlan>(&value)) std::printf("%.17g %.17g\n", scheduled->notice_at, scheduled->expires_at);
    else std::puts("refused");
    return 0;
  }
  REQUIRE(argc == 1);
  c::View settings{c::Mode::reminder, true, "30", "1024"};
  auto observed = observation(120., 1024);
  auto first = ready(settings, observed, 100., 101.);
  REQUIRE(first.notice_at == 190. && first.expires_at == 220.);
  // Delayed join cannot start another full TTL.
  auto delayed = ready(settings, observed, 100., 200.);
  REQUIRE(delayed.notice_at == 200. && delayed.expires_at == first.expires_at);
  REQUIRE(std::get<r::DeadlineRefusal>(r::plan_deadline(settings, observed, 1, 100., 220.)) == r::DeadlineRefusal::expired);
  REQUIRE(std::get<r::DeadlineRefusal>(r::plan_deadline(settings, observed, 1, 100., 99.)) == r::DeadlineRefusal::invalid);
  auto invalid = observed;
  invalid.remaining = std::numeric_limits<double>::infinity();
  REQUIRE(std::get<r::DeadlineRefusal>(r::plan_deadline(settings, invalid, 1, 100., 101.)) == r::DeadlineRefusal::invalid);
  invalid = observed;
  invalid.remaining = 1900.;
  REQUIRE(std::get<r::DeadlineRefusal>(r::plan_deadline(settings, invalid, 1, 100., 101.)) == r::DeadlineRefusal::invalid);
  auto huge = settings;
  huge.lead_seconds = "999999999999999999999999999999999999999999";
  auto immediate = ready(huge, observed, 100., 101.);
  REQUIRE(immediate.notice_at == 101. && immediate.expires_at == 220.);
  huge.min_prefix_tokens = huge.lead_seconds;
  REQUIRE(std::get<r::DeadlineRefusal>(r::plan_deadline(huge, observed, 1, 100., 101.)) == r::DeadlineRefusal::insufficient_context);
  auto fresh = observation(25., 1024);
  REQUIRE(r::current_deadline(first, settings, fresh, 1, 195., 195.));
  REQUIRE(r::current_deadline(first, settings, observation(0.5, 1024), 1, 219.5, 219.5));
  REQUIRE(!r::current_deadline(first, settings, fresh, 1, 189., 189.));
  REQUIRE(!r::current_deadline(first, settings, fresh, 1, 220., 220.));
  REQUIRE(!r::current_deadline(first, settings, fresh, 2, 195., 195.));
  fresh.basis.epoch = "replacement";
  REQUIRE(!r::current_deadline(first, settings, fresh, 1, 195., 195.));
  fresh.basis.epoch = "epoch";
  fresh.basis.binding = "reconfigured";
  REQUIRE(!r::current_deadline(first, settings, fresh, 1, 195., 195.));
  fresh.basis.binding = "binding";
  settings.mode = c::Mode::keep_alive;
  REQUIRE(!r::current_deadline(first, settings, fresh, 1, 195., 195.));
  REQUIRE(ready(settings, fresh, 195., 195.).mode == c::Mode::keep_alive);
}
