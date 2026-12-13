#include "../../../experiments/native_core/history/catalogue_init.hpp"
#include <cstdio>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native memory catalogue driver must compile without exceptions
#endif

int main(int argc, char** argv) {
    if (argc != 2)
        return 2;
    auto receipt = pal::native_v1::memory::catalogue::initialize(argv[1]);
    if (std::printf("%d %d %d %d %d %d %s\n", static_cast<int>(receipt.stage), receipt.system,
                    receipt.sqlite, receipt.cleanup, static_cast<int>(receipt.extent),
                    static_cast<int>(receipt.wal), receipt.head ? receipt.head->c_str() : "-") < 0)
        return 2;
    return receipt.stage == pal::native_v1::memory::catalogue::Stage::complete ? 0 : 1;
}
