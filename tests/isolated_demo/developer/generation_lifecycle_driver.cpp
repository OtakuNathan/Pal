#include "../../../experiments/native_core/history/generation_fence.hpp"
#include "../../../experiments/native_core/history/generation_seal.hpp"
#include <cstdio>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native generation lifecycle must compile without exceptions
#endif
int main(int argc, char** argv) {
    using namespace pal::native_v1::memory;
    if (argc != 4)
        return 2;
    if (std::string_view(argv[1]) == "seal") {
        auto r = generation::seal_generation(argv[2], argv[3]);
        std::printf("%d %d %d %d %d\n", int(r.stage), r.system, r.sqlite, r.cleanup,
                    int(r.candidate));
        return r.stage == generation::Stage::complete ? 0 : 1;
    }
    active_fence::Owner owner(1);
    auto report = [](active_fence::Receipt r) {
        std::printf("%d %d %d %d %d %d %d %d %d\n", int(r.stage), r.system, r.sqlite, r.cleanup,
                    r.compensation_error, int(r.guard), int(r.catalogue), int(r.restored), r.held);
    };
    auto r = owner.acquire(argv[2], argv[3]);
    report(r);
    if (r.stage != active_fence::Stage::complete)
        return 1;
    if (std::string_view(argv[1]) == "abandon")
        return 0;
    auto released = owner.release();
    report(released);
    return released.stage == active_fence::Stage::complete ? 0 : 1;
}
