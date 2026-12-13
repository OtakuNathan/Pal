#include "../../../experiments/native_core/history/memory_swap_store.hpp"
#include <cstdio>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native swap driver must compile without exceptions
#endif
int main(int argc, char** argv) {
    using namespace pal::native_v1::memory::swap;
    if (argc == 2 && std::string_view(argv[1]) == "--relation") {
        for (unsigned s = 0; s < states.size(); ++s)
            for (unsigned mask = 0; mask < 32; ++mask) {
                Facts f{bool(mask & 1), bool(mask & 2), bool(mask & 4), bool(mask & 8),
                        bool(mask & 16)};
                auto state = static_cast<State>(s);
                std::printf("P %u %u %d %d %d\n", s, mask, can_publish(state, f),
                            static_cast<int>(launch(state, f, false)),
                            static_cast<int>(launch(state, f, true)));
                for (unsigned e = 0; e < events.size(); ++e) {
                    auto n = transition(state, static_cast<Event>(e), f);
                    std::printf("E %u %u %u %d\n", s, mask, e, n ? static_cast<int>(*n) : -1);
                }
            }
        return 0;
    }
    if (argc != 7)
        return 2;
    unsigned op, event, flags;
    if (std::sscanf(argv[2], "%u", &op) != 1 || std::sscanf(argv[5], "%u", &event) != 1 ||
        std::sscanf(argv[6], "%u", &flags) != 1)
        return 2;
    auto r = run(argv[1], op, argv[3], argv[4], event, flags);
    std::printf("%d %d %d %d %d\n", static_cast<int>(r.stage), r.system, r.sqlite, r.cleanup,
                static_cast<int>(r.extent));
    for (auto const& row : r.jobs)
        std::puts(row.c_str());
    if (r.recovery) {
        auto& plan = *r.recovery;
        Json chosen = nullptr, deferred = Json::array();
        if (plan.selected) {
            chosen = Json{{"id", plan.selected->id},
                          {"head", plan.selected->head},
                          {"row", plan.selected->row}};
            if (plan.selected->needs_source)
                chosen["needs_source"] = true;
        }
        for (auto& entry : plan.deferred)
            deferred.push_back({{"id", entry.id}, {"reason", static_cast<int>(entry.reason)}});
        std::puts(Json{{"selected", std::move(chosen)},
                       {"superseded", std::move(plan.superseded)},
                       {"deferred", std::move(deferred)}}
                      .dump()
                      .c_str());
    }
    return r.stage == Stage::complete ? 0 : 1;
}
