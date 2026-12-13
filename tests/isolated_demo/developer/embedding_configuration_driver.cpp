#include "../../../experiments/native_core/history/embedding_configuration.hpp"
#include <cstdio>

int main(int argc, char** argv) {
    using namespace pal::native_v1::memory::embedding_configuration;
    if (argc != 4 && argc != 5)
        return 2;
    auto result = run(argv[1], argv[2], argv[3],
                      argc == 5 ? std::optional<std::string>(argv[4]) : std::nullopt);
    std::printf("%d %d %d %d %s\n", static_cast<int>(result.stage), result.system, result.cleanup,
                static_cast<int>(result.extent), result.digest.c_str());
    return result.stage == Stage::complete ? 0 : 1;
}
