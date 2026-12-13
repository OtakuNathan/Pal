#include "../../../experiments/native_core/history/embedding_journal.hpp"
#include <cstdio>
#include <charconv>
#include <iostream>
#include <iterator>

int main(int argc, char** argv) {
    using namespace pal::native_v1::memory::embedding_journal;
    if (argc == 2 && std::string_view(argv[1]) == "--relation") {
        for (unsigned s = 0; s < states.size(); ++s) {
            for (unsigned e = 0; e < 8; ++e) {
                auto target = transition(static_cast<State>(s), static_cast<Event>(e));
                std::printf("%u %u %d\n", s, e, target ? static_cast<int>(*target) : -1);
            }
        }
        return 0;
    }
    if (argc != 4)
        return 2;
    auto op = std::string_view(argv[2]);
    unsigned index{};
    auto result = std::from_chars(op.data(), op.data() + op.size(), index);
    if (result.ec != std::errc{} || result.ptr != op.data() + op.size())
        return 2;
    std::string input((std::istreambuf_iterator<char>(std::cin)), std::istreambuf_iterator<char>());
    auto reply = run(argv[1], static_cast<Operation>(index), argv[3], std::move(input));
    Json output{{"stage", static_cast<int>(reply.stage)},
                {"system", reply.system},
                {"cleanup", reply.cleanup},
                {"extent", static_cast<int>(reply.extent)},
                {"token", std::move(reply.token)},
                {"record", std::move(reply.record)}};
    std::cout << output.dump() << '\n';
    return reply.stage == Stage::complete ? 0 : 1;
}
