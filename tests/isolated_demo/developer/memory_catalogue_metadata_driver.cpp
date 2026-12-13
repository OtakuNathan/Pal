#include "../../../experiments/native_core/history/catalogue_metadata.hpp"
#include <cstdio>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native catalogue metadata driver must compile without exceptions
#endif
int main(int argc, char** argv) {
    using namespace pal::native_v1::memory::metadata;
    Receipt result;
    if (argc == 5 && std::string_view(argv[1]) == "query") {
        unsigned kind;
        if (std::sscanf(argv[3], "%u", &kind) != 1)
            return 2;
        result = query(argv[2], kind, argv[4]);
    } else if (argc == 6 && std::string_view(argv[1]) == "claim")
        result = claim(argv[2], argv[3], argv[4], argv[5]);
    else
        return 2;
    if (std::printf("%d %d %d %d %d %d %d %zu\n", static_cast<int>(result.stage), result.system,
                    result.sqlite, result.cleanup, static_cast<int>(result.extent),
                    static_cast<int>(result.present), static_cast<int>(result.flag),
                    result.profile.size()) < 0)
        return 2;
    return result.stage == Stage::complete ? 0 : 1;
}
