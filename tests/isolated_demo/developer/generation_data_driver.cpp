#include "../../../experiments/native_core/history/generation_data.hpp"
#include <cstdio>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native generation data driver must compile without exceptions
#endif
int main(int argc, char** argv) {
    using namespace pal::native_v1::memory::data;
    if (argc == 2 && std::string_view(argv[1]) == "--float") {
        char input[256];
        while (std::fgets(input, sizeof(input), stdin)) {
            char* end = nullptr;
            auto value = std::strtod(input, &end);
            std::string result;
            if (end == input || !detail::json_float(result, value))
                return 1;
            std::puts(result.c_str());
        }
        return 0;
    }
    if (argc != 7)
        return 2;
    unsigned op;
    unsigned long long after;
    if (std::sscanf(argv[2], "%u", &op) != 1 || std::sscanf(argv[5], "%llu", &after) != 1)
        return 2;
    auto result = run(argv[1], op, argv[3], argv[4], after, argv[6]);
    std::printf("%d %d %d %d %d %d %d %d %llu %s %s\n", static_cast<int>(result.stage),
                result.system, result.sqlite, result.crypto, result.cleanup,
                static_cast<int>(result.candidate), static_cast<int>(result.catalogue),
                result.created, static_cast<unsigned long long>(result.cursor),
                result.digest.empty() ? "-" : result.digest.c_str(),
                result.table.empty() ? "-" : result.table.c_str());
    for (auto const& row : result.documents)
        std::puts(row.c_str());
    return result.stage == Stage::complete ? 0 : 1;
}
