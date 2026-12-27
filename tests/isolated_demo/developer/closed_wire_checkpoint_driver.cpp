#include "pal_native/http.hpp"
#include "../../../src/model/shapes/closed_wire_checkpoint.hpp"
#include "journal.hpp"
#include <iostream>
#include <source_location>
using namespace pal::native_v1;
namespace p = pal::native_v1::persistence;
namespace shapes = pal::native_v1::model::shapes;
namespace wire = shapes::closed_wire;
using Json = ir::Json;

void check(bool ok, std::source_location site = std::source_location::current()) {
    if (!ok) {
        std::cerr << "checkpoint probe failed at " << site.line() << '\n';
        std::abort();
    }
}
struct Storage final : model::WireStorage {
    bool refuse = false;
    http::UploadChunk seal(std::string bytes) override {
        if (refuse)
            return {};
        return http::Pool::seal_upload_chunk(std::move(bytes));
    }
};
p::PackedValue pack(Json value) {
    auto bytes = p::encode_value(value);
    check(bytes.failure.ok());
    return {std::move(bytes.value)};
}
int main(int argc, char** argv) {
    check(argc == 3);
    const bool write = std::string_view(argv[1]) == "write";
    const bool reject = std::string_view(argv[1]) == "reject";
    const bool switching = std::string_view(argv[1]) == "switch";
    check(write || switching || reject || std::string_view(argv[1]) == "read");
    const wire::Binding binding{"openai_response", "closed-input-v1", "ordinary/no-markers/medium",
                                "fixture"};
    p::Hash key{};
    key.fill(0x38); // isolated synthetic journal only
    p::Journal journal(argv[2], p::Key(key), !write);
    auto loaded = journal.read();
    if (reject) {
        check(loaded.failure.code == p::Code::authentication && loaded.snapshot.empty());
        std::cout << Json{{"rejected", true}}.dump();
        return 0;
    }
    check(loaded.failure.ok());
    auto input = Json::parse(std::cin, nullptr, false);
    check(input.is_object());
    Storage storage;
    auto first = Json::array({std::size_t{3}});
    for (auto bad : {"", "{}", "{", ",", ",{]", ",{},", ",{}{}", ",1", ",[]", ",{}, {}"})
        check(!wire::valid_run(bad, &first, false));
    for (auto ends : {Json::array(), Json::array({-1}), Json::array({3u, 3u}),
                      Json::array({2u, 6u}), Json::array({3u, 7u}), Json::array({3.0, 6u})})
        check(!wire::valid_run(",{},{}", &ends, false));
    if (write) {
        check(!loaded.sequence && input.contains("blocks"));
        Json keys = Json::array(), sizes = Json::array();
        std::string parent;
        for (auto& item : input.at("blocks")) {
            auto cut = "cut-" + std::to_string(keys.size());
            auto pin = storage.seal(item.at("wire").get<std::string>());
            auto saved = wire::capture(&binding, cut, parent, keys.size(), std::move(pin),
                                       item.at("ends"), item.at("satellite"));
            check(std::holds_alternative<Json>(saved));
            auto turn = Json{{"turn_id", cut},
                             {"messages", Json::array({std::get<Json>(std::move(saved))})}};
            auto prior = keys;
            keys.push_back(Json::array({cut, 1}));
            p::SnapshotShellQuery shell{
                {"pal:resident", "pal:resident", "round", keys.size(), 1, "closed-wire-probe"},
                {{"memory", "test-wire-v1",
                  pack({{"l1_turns", Json::array()}, {"last_cut", cut}})}}};
            auto receipt = journal.save_history(std::move(shell),
                                                pack({{"table", 1},
                                                      {"prior_table", prior.empty() ? 0 : 1},
                                                      {"prior", prior},
                                                      {"keys", keys},
                                                      {"changed", Json::array({std::move(turn)})}}),
                                                false);
            check(receipt.failure.ok() && receipt.changed && receipt.sequence == keys.size());
            sizes.push_back(receipt.last_bytes);
            parent = cut;
        }
        std::cout << sizes.dump();
        return 0;
    }
    auto decoded = p::decode_value(std::move(loaded.snapshot));
    check(decoded.failure.ok());
    auto* payload = p::memory_payload(&decoded.value);
    check(payload && payload->contains("last_cut") && payload->contains("l1_turns"));
    auto cut = payload->at("last_cut").get<std::string>();
    auto turns = std::move(payload->at("l1_turns"));
    check(turns.size() == 2 && loaded.sequence == 2);
    auto target = binding;
    if (switching) {
        target.shape = input.at("shape").get<std::string>();
        target.policy = input.at("policy").get<std::string>();
        target.wire_generation = input.at("generation").get<std::string>();
        auto request = std::move(input.at("request"));
        input = std::move(request);
    }
    auto other = binding;
    other.policy = "ordinary/no-markers/high";
    check(std::get<wire::Refusal>(wire::restore(&other, cut, turns, &storage)) ==
          wire::Refusal::incompatible);
    other = binding;
    other.wire_generation = "v2";
    check(std::get<wire::Refusal>(wire::restore(&other, cut, turns, &storage)) ==
          wire::Refusal::incompatible);
    check(std::get<wire::Refusal>(wire::restore(&binding, "stale", turns, &storage)) ==
          wire::Refusal::invalid);
    for (auto field : {"parent", "ordinal", "ends", "wire"}) {
        auto broken = turns;
        broken[1]["messages"][0][field] = "invalid";
        check(std::get<wire::Refusal>(wire::restore(&binding, cut, std::move(broken), &storage)) ==
              wire::Refusal::invalid);
    }
    storage.refuse = true;
    check(std::get<wire::Refusal>(wire::restore(&binding, cut, turns, &storage)) ==
          wire::Refusal::storage);
    storage.refuse = false;
    auto restored = wire::restore(&target, cut, std::move(turns), &storage);
    if (switching && std::get_if<wire::Refusal>(&restored) &&
        std::get<wire::Refusal>(restored) == wire::Refusal::incompatible) {
        std::cout << Json{{"refusal", "incompatible"}}.dump();
        return 0;
    }
    check(std::holds_alternative<wire::RestoredPrefix>(restored));
    auto& prefix = std::get<wire::RestoredPrefix>(restored);
    auto refs = prefix.input.frozen;
    std::array splices{std::move(prefix.input).take_splice("input")};
    auto body = shapes::assemble_wire(&input, splices, &storage);
    check(std::holds_alternative<http::ChunkBody>(body));
    std::string text;
    std::size_t reused = 0;
    for (auto const& chunk : std::get<http::ChunkBody>(body).chunks) {
        text.append(chunk.bytes());
        if (reused < refs.size() && chunk.shares_backing(refs[reused]))
            ++reused;
    }
    check(reused == refs.size());
    std::cout << Json{{"request", std::move(text)}, {"index", std::move(prefix.index)}}.dump();
}
