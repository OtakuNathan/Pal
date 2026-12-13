#include "../../../experiments/native_core/history/generation_import.hpp"
#include <cstdio>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native memory generation driver must compile without exceptions
#endif
int main(int argc, char** argv) {
    using namespace pal::native_v1::memory::generation;
    Receipt receipt;
    if (argc == 5 && std::string_view(argv[1]) == "import")
        receipt = import_legacy({argv[2], argv[3], argv[4]});
    else if (argc == 6 && std::string_view(argv[1]) == "publish")
        receipt = publish_initial({argv[2], argv[3], argv[4], argv[5]});
    else
        return 2;
    if (std::printf("%d %d %d %d %d %d %s %s\n", static_cast<int>(receipt.stage), receipt.system,
                    receipt.sqlite, receipt.cleanup, static_cast<int>(receipt.candidate),
                    static_cast<int>(receipt.catalogue), receipt.generation.c_str(),
                    receipt.table.empty() ? "-" : receipt.table.c_str()) < 0)
        return 2;
    return receipt.stage == Stage::complete ? 0 : 1;
}
