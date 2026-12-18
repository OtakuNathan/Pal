#include "role_memory_source.hpp"
#include "role_recall_ledger.hpp"
#include <cassert>
#include <iostream>
int main(int argc, char** argv) {
    namespace guard = pal::native_v1::history::role_memory_source;
    using Json = pal::native_v1::ir::Json;
    if (argc == 1) {
        auto refused = guard::verify("", "{}");
        assert(refused.code == guard::Code::invalid_source);
        namespace ledger = pal::native_v1::history::role_recall;
        ledger::Owner owner(1);
        assert(owner.record({{{"entry", "fact:a", "fact", "system", "l3_recall"},
                              {"skip", "case:b", "case", "behavior", "l3_recall"}}}) ==
               ledger::Code::ok);
        assert(owner.count().count == 1);
        assert(owner.record({{{"candidate", "fact:b", "fact", "system", "l3_recall"},
                              {"", "fact:c", "fact", "system", "l3_recall"}}}) ==
               ledger::Code::invalid);
        assert(owner.count().count == 1 &&
               owner.sources({}).sources == std::vector<std::string>{"fact:a"});
        assert(owner.restore("{\"entry\":\"fact:b\",\"entry\":\"fact:c\"}") ==
               ledger::Code::invalid);
        assert(owner.sources({{"fact:a"}}).sources.empty());
        assert(owner.restore("{\"a\":\"case:a\",\"b\":\"case:a\",\"c\":\"fact:b\"}") ==
               ledger::Code::ok);
        assert(owner.remove({{"case:a"}}) == ledger::Code::ok && owner.count().count == 1);
        assert(owner.sources({}).sources == std::vector<std::string>{"fact:b"});
        assert(owner.clear() == ledger::Code::ok && owner.count().count == 0);
        return 0;
    }
    if (argc != 2)
        return 2;
    std::string input;
    if (!std::getline(std::cin, input))
        return 2;
    auto receipt = guard::verify(argv[1], std::move(input));
    std::cout << Json{{"code", static_cast<int>(receipt.code)},
                      {"stage", static_cast<int>(receipt.stage)},
                      {"sqlite", receipt.sqlite_code},
                      {"system", receipt.system_code}}
                     .dump()
              << '\n';
    return 0;
}
