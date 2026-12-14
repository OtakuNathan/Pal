#include "memory_recall.hpp"
#include <cassert>

int main() {
    namespace r = pal::native_v1::memory::recall;
    r::Input input;
    input.active_provider = "active";
    input.provider = " other ";
    input.mem_ref = " fact:old ";
    input.task_id = " task-1 ";
    input.view = " ORIGIN ";
    input.queries = {"query"};
    input.topic_scope = {"topic"};
    int calls = 0;
    auto receipt = r::run(input, [&](r::Query query) {
        ++calls;
        assert(query.provider == "other" && query.task_id == "task-1" && query.scope == "task" &&
               query.view == "origin");
        assert(query.mem_ref == "fact:old" && query.limit == 5 && query.level == "warm");
        return r::FacetReply{
            true,
            "other",
            R"([{"mem_ref":" fact:new ","search_text":"  raw\n  ","summary":"summary"},{}])",
            R"({"lookup_status":"superseded","successors":["fact:new"],"backend_error":"private","exact":1234567890123456789012345678901234567890})",
            {}};
    });
    assert(calls == 1 && receipt.code == r::Code::ok);
    assert(receipt.text.find("[fact:new]:   raw\n  ") != std::string::npos);
    assert(receipt.text.find("private") == std::string::npos);
    assert(receipt.structured.find("1234567890123456789012345678901234567890") !=
           std::string::npos);
    receipt = r::run(input, [](r::Query) { return r::FacetReply{true, "wrong", "[]", "{}", {}}; });
    assert(receipt.code == r::Code::invalid_receipt && receipt.text.empty());
    receipt = r::run(input, [](r::Query) {
        return r::FacetReply{true, "other", "[{}]", R"({"a":1,"a":2})", {}};
    });
    assert(receipt.code == r::Code::invalid_receipt && receipt.text.empty());
    receipt = r::run(input,
                     [](r::Query) { return r::FacetReply{false, "other", {}, {}, "unavailable"}; });
    assert(receipt.code == r::Code::provider_refused && receipt.diagnostic == "unavailable");
    input.limit = -1;
    receipt = r::run(input, [](r::Query) {
        assert(false);
        return r::FacetReply{};
    });
    assert(receipt.code == r::Code::invalid_query);
}
