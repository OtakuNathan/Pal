#include "round_resource.hpp"
#include <cstdlib>
#include <cstdio>
#include <source_location>
#include <initializer_list>

#ifdef __cpp_exceptions
#error this driver must compile without exceptions
#endif

using pal::native_v1::RoundResource;
namespace {
void check(bool value, std::source_location source = std::source_location::current()) {
    if (!value) {
        std::fprintf(stderr, "round resource check failed at %u\n", source.line());
        std::abort();
    }
}
}
int main() {
    {
        RoundResource synchronous(false);
        check(synchronous.begin() && synchronous.complete() && synchronous.accept() &&
              synchronous.close());
        check(!synchronous.applied_cancel());
    }
    {
        RoundResource round;
        check(!round.is_closed() && !round.applied_cancel());
        check(!round.accept() && !round.complete() && !round.join() && !round.observe_submission());
        check(round.close() && round.is_closed() && !round.applied_cancel());
        check(!round.close() && !round.begin() && !round.join());
    }
    for (bool submitted : {false, true}) {
        for (bool joined : {false, true}) {
            RoundResource round;
            check(round.begin() && !round.begin() && !round.accept() && !round.complete());
            if (submitted)
                check(round.observe_submission() && round.observe_submission());
            if (joined)
                check(round.join() && !round.join() && !round.observe_submission());
            check(!round.applied_cancel() && round.close() && round.is_closed());
            check(round.applied_cancel() == (submitted && joined));
            check(!round.close() && !round.observe_submission() && !round.complete() &&
                  !round.accept());
        }
        RoundResource round;
        check(round.begin());
        if (submitted)
            check(round.observe_submission());
        check(round.join() && round.complete() && !round.complete() && round.accept() &&
              !round.accept());
        check(round.close() && !round.close() && !round.applied_cancel());
    }
}
