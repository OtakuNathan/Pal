// Detached historical record conversion, no resident, model client or execution.
#include "cold_record.hpp"
#include "../../../experiments/native_core/persistence/values.hpp"
#include <iostream>
#include <iterator>

#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
#error "Cold history record driver must compile without exceptions"
#endif

int main(int argc, char** argv) {
    namespace ir = pal::native_v1::ir;
    namespace cold = pal::native_v1::history::cold_record;
    if (argc != 2 && (argc != 3 || (std::string_view(argv[2]) != "packed" &&
                                    std::string_view(argv[2]) != "refs" &&
                                    std::string_view(argv[2]) != "typed-refs")))
        return 2;
    auto payload = std::string(std::istreambuf_iterator<char>(std::cin), {});
    if (argc == 3 &&
        (std::string_view(argv[2]) == "refs" || std::string_view(argv[2]) == "typed-refs")) {
        auto value =
            pal::native_v1::persistence::decode_value<ir::Json>({payload.begin(), payload.end()});
        if (!value.failure.ok()) {
            std::cout
                << ir::Json{{"code", 1}, {"diagnostic", "invalid packed recovery history"}}.dump();
            return 0;
        }
        if (std::string_view(argv[2]) == "typed-refs") {
            auto receipt = cold::recovery_reference_receipt(std::move(value.value));
            if (!receipt.outcome) {
                std::cout << ir::Json{{"code", static_cast<int>(receipt.outcome.code)},
                                      {"diagnostic", receipt.outcome.diagnostic}}
                                 .dump();
                return 0;
            }
            cold::ReferenceInventory inventory;
            for (auto& ref : receipt.references)
                inventory.rows.emplace_back(std::move(ref));
            std::cout << ir::Json{{"code", 0},
                                  {"count", receipt.count},
                                  {"replay_shapes", receipt.replay_shapes},
                                  {"references", cold::raw_reference_rows(std::move(inventory))},
                                  {"legacy",
                                   receipt.legacy ? ir::Json(*receipt.legacy) : ir::Json(nullptr)}}
                             .dump();
            return 0;
        }
        auto facts = cold::recovery_reference_facts(std::move(value.value));
        if (auto* error = std::get_if<pal::native_v1::history::TableOutcome>(&facts))
            std::cout << ir::Json{{"code", static_cast<int>(error->code)},
                                  {"diagnostic", error->diagnostic}}
                             .dump();
        else
            std::cout
                << ir::Json{{"code", 0}, {"facts", std::get<ir::Json>(std::move(facts))}}.dump();
        return 0;
    }
    auto outcome = [&]() -> cold::Result {
        if (argc == 2)
            return cold::decode(std::move(payload), argv[1]);
        auto value =
            pal::native_v1::persistence::decode_value<ir::Json>({payload.begin(), payload.end()});
        if (!value.failure.ok())
            return cold::invalid("invalid packed cold record");
        return cold::decode_value(std::move(value.value), argv[1]);
    }();
    if (auto* error = std::get_if<pal::native_v1::history::TableOutcome>(&outcome)) {
        std::cout << ir::Json{{"code", static_cast<int>(error->code)},
                              {"diagnostic", error->diagnostic}}
                         .dump();
        return 0;
    }
    auto restored = std::get<cold::Record>(std::move(outcome));
    auto messages = ir::encode_messages(restored.messages);
    if (auto* error = std::get_if<ir::Error>(&messages)) {
        std::cout << ir::Json{{"code", static_cast<int>(cold::invalid_ir(*error).code)},
                              {"diagnostic", error->diagnostic}}
                         .dump();
        return 0;
    }
    std::cout << ir::Json{{"code", 0},
                          {"record",
                           {{"turn_id", restored.id},
                            {"state", restored.state},
                            {"revision", restored.revision},
                            {"metadata", std::move(restored.metadata)},
                            {"messages", std::get<ir::Json>(std::move(messages))}}}}
                     .dump();
}
