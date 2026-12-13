#include "../../../experiments/native_core/config/plugin_registration.hpp"
#include <cassert>
#include <cstdio>
#include <string_view>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native plugin registration fixture requires no exceptions
#endif
namespace r = pal::native_v1::config::plugin_registration;
using S = r::State;
using E = r::Event;
static constexpr std::string_view phases[]{"preparing",   "registered", "publishing", "active",
                                           "withdrawing", "cleaning",   "closed"};
static constexpr std::string_view events[]{"claim",   "publish",  "commit", "retire",
                                           "abandon", "withdraw", "retry",  "close"};
static void enter(r::Owner& owner, S state) {
    auto step = [&](E event, bool owns) {
        assert(owner.advance({event, owns}).code == r::Code::ok);
    };
    switch (state) {
    case S::Preparing:
        break;
    case S::Registered:
        step(E::Claim, true);
        break;
    case S::Publishing:
        step(E::Claim, true);
        step(E::Publish, true);
        break;
    case S::Active:
        step(E::Claim, true);
        step(E::Publish, true);
        step(E::Commit, true);
        break;
    case S::Withdrawing:
        step(E::Retire, true);
        break;
    case S::Cleaning:
        step(E::Abandon, false);
        break;
    case S::Closed:
        step(E::Abandon, false);
        step(E::Close, false);
        break;
    }
    assert(owner.observe().phase == state);
}
int main(int argc, char** argv) {
    bool relation = argc == 2 && std::string_view(argv[1]) == "--relation";
    for (unsigned p = 0; p < std::size(phases); ++p)
        for (bool owns : {false, true})
            for (unsigned e = 0; e < std::size(events); ++e) {
                r::Owner owner;
                auto phase = static_cast<S>(p);
                auto event = static_cast<E>(e);
                enter(owner, phase);
                auto expected = r::target(phase, event, owns);
                auto receipt = owner.advance({event, owns});
                assert(receipt.attempted == event &&
                       receipt.code == (expected ? r::Code::ok : r::Code::illegal));
                assert(receipt.phase == expected.value_or(phase) &&
                       owner.observe().phase == receipt.phase);
                assert(receipt.publishing ==
                       (receipt.phase == S::Publishing || receipt.phase == S::Active));
                if (relation && expected)
                    std::printf("%s\t%d\t%s\t%s\n", phases[p].data(), owns, events[e].data(),
                                phases[static_cast<unsigned>(*expected)].data());
            }
    r::Owner owner;
    assert(owner.retire(false).phase == S::Cleaning);
    assert(owner.retire(false).phase == S::Cleaning);
    assert(owner.retire(true).code == r::Code::illegal);
    assert(owner.advance({E::Close, false}).phase == S::Closed);
    assert(owner.retire(true).phase == S::Closed);
}
