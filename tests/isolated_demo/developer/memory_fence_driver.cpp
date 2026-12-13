#include "../../../experiments/native_core/history/memory_fence.hpp"
#include <cstdio>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native memory fence driver must compile without exceptions
#endif

int main(int argc, char** argv) {
    if (argc != 2)
        return 2;
    auto receipt = pal::native_v1::memory::fence::recover(argv[1]);
    if (std::printf("%d %d %d %d %d %d %s\n", static_cast<int>(receipt.stage), receipt.system,
                    receipt.sqlite, receipt.cleanup, static_cast<int>(receipt.guard),
                    static_cast<int>(receipt.catalogue), receipt.generation.c_str()) < 0)
        return 2;
    return receipt.stage == pal::native_v1::memory::fence::Stage::complete ? 0 : 1;
}
