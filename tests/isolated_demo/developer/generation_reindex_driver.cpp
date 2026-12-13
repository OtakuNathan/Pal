#include "../../../experiments/native_core/history/generation_reindex.hpp"
#include <cstdio>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native reindex publication must compile without exceptions
#endif
int main(int argc, char** argv) {
    using namespace pal::native_v1::memory::reindex;
    if (argc != 6)
        return 2;
    auto r = publish(argv[1], argv[2], argv[3], argv[4], argv[5]);
    std::printf("%d %d %d %d %d %d %d %d\n", int(r.stage), r.system, r.sqlite, r.cleanup,
                int(r.candidate), int(r.catalogue), r.acquired ? int(r.acquired->stage) : -1,
                r.released ? int(r.released->stage) : -1);
    return r.stage == Stage::complete ? 0 : 1;
}
