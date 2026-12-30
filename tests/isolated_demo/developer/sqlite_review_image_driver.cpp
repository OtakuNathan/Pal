#include "review_image.hpp"
#include <dlfcn.h>
#include <iostream>
using namespace pal::native_v1;
int main(int argc, char** argv) {
    if (argc != 8 && argc != 10)
        return 1;
    auto* lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!lib)
        return 2;
    auto entry = reinterpret_cast<bootstrap::ReviewImageEntry>(dlsym(lib, "pal_review_image_v1"));
    if (!entry)
        return 3;
    auto* api = entry();
    if (!api || api->size != sizeof(bootstrap::ReviewImageV1))
        return 4;
    bootstrap::ReviewProviderSelection selection{argv[2], "sqlite_vec_l3", argv[3], {}};
    memory::recall::Query query{};
    query.provider = selection.provider;
    query.mem_ref = argv[4];
    query.task_id = argv[5];
    query.scope = argv[6];
    if (*argv[7])
        query.kind = argv[7];
    selection.embedding = {"bge-m3", "",  "search_text_v1", "5m", "http://127.0.0.1:11434", {}, 120,
                           60,       3600};
    auto proof = api->binding(selection);
    if (argc == 8 && query.mem_ref == "--mutate") {
        auto action = std::string_view(argv[5]) == "update" ? memory::mutation::Action::correct
                                                            : memory::mutation::Action::commit;
        auto reply =
            api->mutate(selection, {action, selection.provider, argv[6]}, [](std::string input) {
                std::cout << input << std::endl;
                std::string response;
                std::getline(std::cin, response);
                return response;
            });
        if (dlclose(lib))
            return 5;
        if (reply.evidence != memory::mutation::Evidence::returned)
            return 8;
        std::cout << reply.status << '\n'
                  << reply.document << '\n'
                  << reply.hit << '\n'
                  << reply.metadata << '\n';
        return 0;
    }
    memory::recall::FacetReply result;
    if (argc == 8)
        result = api->exact(std::move(selection), std::move(query));
    else {
        query.mem_ref.clear();
        if (*argv[4])
            query.queries.emplace_back(argv[4]);
        if (*argv[8])
            query.topic_scope.emplace_back(argv[8]);
        query.limit = 5;
        auto tokenize = [](std::string) {
            std::string line;
            std::getline(std::cin, line);
            return line;
        };
        auto vector = [embedding = std::string(argv[9])](std::string) {
            return bootstrap::VectorSnapshot{true, true, embedding, R"({"healthy":true})", {}};
        };
        result = api->search(std::move(selection), std::move(query), std::move(tokenize),
                             std::move(vector));
    }
    if (dlclose(lib))
        return 5;
    if (proof.ready != result.accepted)
        return 6;
    if (!result.accepted)
        return 7;
    std::cout << result.hits << '\n' << result.metadata << '\n';
}
