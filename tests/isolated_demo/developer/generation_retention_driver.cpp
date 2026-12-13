#include "../../../experiments/native_core/history/generation_retention.hpp"
#include <cstdio>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native retention must compile without exceptions
#endif
int main(int argc, char** argv) {
    using namespace pal::native_v1::memory::retention;
    if (argc < 2)
        return 2;
    auto action = std::string_view(argv[1]);
    if (action == "timestamp" && argc == 3) {
        auto value = detail::iso_micros(argv[2]);
        if (!value)
            return 1;
        std::printf("%lld\n", static_cast<long long>(*value));
        return 0;
    }
    auto report = [](PinReceipt r) {
        std::printf("%d %d %d %d %d %s\n", int(r.stage), r.system, r.sqlite, r.cleanup,
                    int(r.extent), r.generation.c_str());
        return r.stage == Stage::complete ? 0 : 1;
    };
    if (action == "role-binding" && argc == 4) {
        auto r = read_role_binding(argv[2], argv[3]);
        std::printf("%d %d %d %d %d %s %s\n", int(r.stage), r.system, r.sqlite, r.cleanup,
                    int(r.extent), r.generation.c_str(), r.provider.c_str());
        return r.stage == Stage::complete ? 0 : 1;
    }
    if (action == "pin" && argc == 7)
        return report(pin_operation(argv[2], std::strtoul(argv[3], nullptr, 10), argv[4],
                                    std::string_view(argv[5]) == "1", argv[6]));
    if (action == "lease" && argc == 4) {
        ReadLease lease(1);
        if (report(lease.acquire(argv[2], argv[3])))
            return 1;
        return report(lease.release());
    }
    if (action == "collect" && argc == 4) {
        auto r = collect(argv[2], {std::strtoll(argv[3], nullptr, 10)});
        std::printf("%d %d %d %d %d\n", int(r.stage), r.system, r.sqlite, r.cleanup, int(r.extent));
        for (auto const& id : r.collected)
            std::printf("collected %s\n", id.c_str());
        for (auto const& id : r.removed)
            std::printf("removed %s\n", id.c_str());
        if (!r.partial.empty())
            std::printf("partial %s\n", r.partial.c_str());
        return r.stage == Stage::complete ? 0 : 1;
    }
    return 2;
}
