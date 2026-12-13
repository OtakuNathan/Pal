#include "../../../experiments/native_core/history/revision_archive.hpp"
#include <cstdio>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Revision archive must compile without exceptions
#endif
int main(int argc, char** argv) {
    using namespace pal::native_v1::memory::revision_archive;
    if (argc != 6)
        return 2;
    auto result = run(argv[1], std::strtoul(argv[2], nullptr, 10), argv[3], argv[4], argv[5]);
    std::printf("%d %d %d %d %d\n", int(result.stage), result.system, result.sqlite, result.cleanup,
                int(result.extent));
    for (auto const& row : result.rows)
        std::printf("%s\n", row.c_str());
    return result.stage == Stage::complete ? 0 : 1;
}
