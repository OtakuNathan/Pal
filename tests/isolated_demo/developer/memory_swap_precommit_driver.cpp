#include "../../../experiments/native_core/history/memory_swap_publication.hpp"
#include <cstdio>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native precommit driver must compile without exceptions
#endif
int main(int argc, char** argv) {
    namespace p = pal::native_v1::memory::precommit;
    namespace f = pal::native_v1::memory::active_fence;
    using Json = pal::native_v1::memory::swap::Json;
    if (argc != 7 && argc != 8 && argc != 13)
        return 2;
    unsigned opcode;
    if (std::sscanf(argv[2], "%u", &opcode) != 1)
        return 2;
    auto action = static_cast<p::Action>(opcode);
    p::Receipt value;
    f::Owner fence(1);
    bool joined = true;
    if (opcode == 4 || opcode == 98 || opcode == 5) {
        if (argc != (opcode == 5 ? 13 : 8))
            return 2;
        namespace pub = pal::native_v1::memory::publication;
        std::optional<lease::access::shared_access<f::Owner const>> access;
        if (opcode != 98) {
            auto held = fence.acquire(argv[1], argv[4]);
            if (!held.held)
                return 3;
            access.emplace(lease::access::make_ro(std::as_const(fence)));
        }
        pub::Receipt receipt;
        if (opcode == 5) {
            unsigned long long cursor;
            if (std::sscanf(argv[12], "%llu", &cursor) != 1)
                return 2;
            receipt = pub::publish_reviewed(argv[1], argv[3], argv[4], argv[5], argv[7], argv[6],
                                            std::move(*access),
                                            {argv[8], argv[9], argv[10], argv[11], cursor});
            access.reset();
        } else
            receipt =
                pub::run(argv[1], argv[3], argv[4], argv[5], argv[7], argv[6], std::move(access));
        if (opcode != 98)
            joined = fence.release().stage == f::Stage::complete;
        std::puts(Json{{"stage", static_cast<int>(receipt.stage)},
                       {"sqlite", receipt.sqlite},
                       {"system", receipt.system},
                       {"cleanup", receipt.cleanup},
                       {"admission", static_cast<int>(receipt.admission.extent)},
                       {"settlement", static_cast<int>(receipt.settlement.extent)},
                       {"settlement_stage", static_cast<int>(receipt.settlement.stage)},
                       {"seal", receipt.seal ? Json(static_cast<int>(receipt.seal->candidate))
                                             : Json(nullptr)},
                       {"seal_stage",
                        receipt.seal ? Json(static_cast<int>(receipt.seal->stage)) : Json(nullptr)},
                       {"job", receipt.job},
                       {"fence_joined", joined}}
                      .dump()
                      .c_str());
        return receipt.stage == pub::Stage::complete && joined ? 0 : 1;
    }
    if (opcode == 99)
        value = p::run(argv[1], p::Action::verify, argv[3], argv[4], argv[5], argv[6]);
    else if (action == p::Action::verify) {
        auto held = fence.acquire(argv[1], argv[4]);
        if (!held.held)
            return 3;
        value = p::run(argv[1], action, argv[3], argv[4], argv[5], argv[6],
                       lease::access::make_ro(std::as_const(fence)));
        joined = fence.release().stage == f::Stage::complete;
    } else
        value = p::run(argv[1], action, argv[3], argv[4], argv[5], argv[6]);
    auto journal = [](auto const& receipt) {
        return Json{{"stage", static_cast<int>(receipt.stage)},
                    {"system", receipt.system},
                    {"sqlite", receipt.sqlite},
                    {"cleanup", receipt.cleanup},
                    {"extent", static_cast<int>(receipt.extent)},
                    {"jobs", receipt.jobs}};
    };
    auto data = [](auto const& receipt) {
        if (!receipt)
            return Json(nullptr);
        return Json{{"stage", static_cast<int>(receipt->stage)},
                    {"system", receipt->system},
                    {"sqlite", receipt->sqlite},
                    {"cleanup", receipt->cleanup},
                    {"extent", static_cast<int>(receipt->candidate)},
                    {"cursor", receipt->cursor},
                    {"digest", receipt->digest},
                    {"documents", receipt->documents}};
    };
    std::puts(Json{{"stage", static_cast<int>(value.stage)},
                   {"system", value.system},
                   {"sqlite", value.sqlite},
                   {"cleanup", value.cleanup},
                   {"admission", journal(value.admission)},
                   {"settlement", journal(value.settlement)},
                   {"effect", data(value.effect)},
                   {"source", data(value.source)},
                   {"candidate", data(value.candidate)},
                   {"job", value.job},
                   {"fence_joined", joined}}
                  .dump()
                  .c_str());
    return value.stage == p::Stage::complete && joined ? 0 : 1;
}
