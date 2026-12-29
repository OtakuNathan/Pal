#include <pal_native/transfer.hpp>
#include <utility>
#include <pal_native/json_write.hpp>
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

void check(bool ok, std::source_location site) {
    if (!ok) {
        std::cerr << "checkpoint probe failed at " << site.line() << '\n';
        std::abort();
    }
}
#define CHECK(expr) check((expr), std::source_location::current())

struct Storage final {
    bool refuse = false;
    http::UploadChunk seal(std::string bytes) {
        if (refuse)
            return {};
        return http::Pool::seal_upload_chunk(transfer::move(bytes));
    }
};
p::PackedValue pack(Json value) {
    auto bytes = p::encode_value(value);
    CHECK(bytes.failure.ok());
    return {transfer::move(bytes).value};
}
#include "closed_wire_satellite.hpp"
#include "closed_wire_round.hpp"
// Never let a reader see only the prefix. For generation and semantic
// summary, issue a receipt for exactly the deferred batch. The durable
// journal remains unchanged even if this shape cannot project the tail.
bool join_tail(wire::RestoredPrefix* prefix, Json const* payload, std::string_view executable) {
    auto deferred = payload->find("deferred");
    receipt_probe::Encoder encoder;
    if (deferred == payload->end())
        return true;
    auto source = satellite::decode(deferred->at("segment"));
    if (!encoder.open(executable)) {
        std::cout << R"({"refusal":"image"})";
        return false;
    }
    auto result = encoder.encode(source, prefix->input.frozen_items);
    if (!encoder.close()) {
        std::cout << R"({"refusal":"close"})";
        return false;
    }
    auto* run = std::get_if<receipt_probe::Encoded>(&result);
    if (!run) {
        std::cout << R"({"refusal":"deferred_projection"})";
        return false;
    }
    auto facts = satellite::derive(&*deferred, run);
    if (facts.is_null()) {
        std::cout << R"({"refusal":"unmatched"})";
        return false;
    }
    auto ordinal = prefix->index.size();
    prefix->index.push_back(Json{{"message_id", "cut-" + std::to_string(ordinal)},
                                 {"parent", payload->at("last_cut")},
                                 {"ordinal", ordinal},
                                 {"binding", prefix->index.back().at("binding")},
                                 {"ends", run->ends},
                                 {"satellite", transfer::move(facts)}});
    prefix->input.frozen_items += run->ends.size();
    auto encoded = std::get<receipt_probe::Encoded>(transfer::move(result));
    prefix->input.frozen.push_back(transfer::move(encoded).pin);
    return true;
}
int main(int argc, char** argv) {
    CHECK(argc == 3);
    std::string_view action(argv[1]);
    const bool round = action == "round-write" || action == "round-read" || action == "round-stage";
    const bool baseline = action.starts_with("ir-");
    const bool encode = action == "receipt-write" || action == "checked-write";
    const bool write = encode || action == "write" || action == "sat-write" || action == "ir-write";
    const bool reject = std::string_view(argv[1]) == "reject";
    const bool switching = std::string_view(argv[1]) == "switch";
    CHECK(round || action == "advance" || action == "publish" || action == "summary" ||
          action == "ir-stage" || action == "sat-stage" || action == "ir-load" ||
          action == "sat-load" || write || switching || reject ||
          std::string_view(argv[1]) == "read");
    const auto contract = receipt_probe::contract();
    const wire::Binding binding{contract.shape, round ? "round-input-v1" : "closed-input-v1",
                                "ordinary/no-markers/medium", "fixture"};
    CHECK(contract.layout == receipt_probe::Layout::responses ||
          (action != "sat-write" && action != "checked-write" && action != "write"));
    receipt_probe::Encoder encoder;
    if (encode && !encoder.open(argv[0])) {
        std::cout << R"({"refusal":"image"})";
        return 0;
    }
    p::Hash key{};
    key.fill(0x38); // isolated synthetic journal only
    if (action == "round-write") {
        std::cout << round_probe::run(argv[0], argv[2], key, binding,
                                      Json::parse(std::cin, nullptr, false))
                         .dump();
        return 0;
    }
    auto start = satellite::Clock::now();
    p::Journal journal(argv[2], p::Key(key), !write && action != "advance");
    auto loaded = journal.read();
    auto read_ns = satellite::elapsed(start);
    if (reject) {
        CHECK(loaded.failure.code == p::Code::authentication && loaded.snapshot.empty());
        std::cout << Json{{"rejected", true}}.dump();
        return 0;
    }
    CHECK(loaded.failure.ok());
    auto input = Json::parse(std::cin, nullptr, false);
    CHECK(input.is_object());
    auto storage = flux_foundry::make_lite_ptr<Storage>();
    model::IoPort<model::WireStorage> port(storage);
    auto first = Json::array({std::size_t{3}});
    for (auto bad : {"", "{}", "{", ",", ",{]", ",{},", ",{}{}", ",1", ",[]", ",{}, {}"})
        CHECK((!wire::valid_run(bad, &first, false)));
    for (auto ends : {Json::array(), Json::array({-1}), Json::array({3u, 3u}),
                      Json::array({2u, 6u}), Json::array({3u, 7u}), Json::array({3.0, 6u})})
        CHECK((!wire::valid_run(",{},{}", &ends, false)));
    if (write) {
        CHECK(!loaded.sequence && input.contains("blocks"));
        if (!input.at("blocks").is_array() || input.at("blocks").empty()) {
            std::cout << R"({"refusal":"empty"})";
            return 0;
        }
        std::size_t previous = 0;
        long encode_ns = 0, derive_ns = 0;
        auto writing = satellite::Clock::now();
        Json keys = Json::array(), sizes = Json::array();
        std::string parent;
        // The last assistant reply may not have been a model input yet.
        // Store its original IR in the same authenticated transaction as the
        // selected prefix. No synthetic model request is made at save time.
        auto deferred = input.find("deferred");
        if (deferred != input.end() &&
            (action != "receipt-write" || !deferred->is_object() ||
             !deferred->contains("turn_id") || !deferred->at("turn_id").is_string() ||
             !deferred->contains("fields") || !deferred->at("fields").is_object() ||
             !deferred->contains("segment") || !deferred->at("segment").is_array() ||
             deferred->at("segment").empty() ||
             !std::holds_alternative<ir::MessageBatch>(
                 ir::decode_messages(deferred->at("segment"))))) {
            std::cout << R"({"refusal":"invalid_source"})";
            return 0;
        }
        auto* blocks = &input.at("blocks");
        for (auto item = blocks->cbegin(); item != blocks->cend(); ++item) {
            auto cut = "cut-" + std::to_string(keys.size());
            Json turn;
            if (baseline) {
                wire_json::replace(&turn, Json{{"turn_id", cut},
                                               {"source", item->at("turn_id")},
                                               {"fields", item->at("fields")},
                                               {"messages", item->at("segment")}});
            } else {
                std::optional<receipt_probe::Encoded> run;
                if (encode) {
                    if (!item->contains("segment") || !item->at("segment").is_array()) {
                        std::cout << R"({"refusal":"invalid_source"})";
                        return 0;
                    }
                    auto decoded_source = ir::decode_messages(item->at("segment"));
                    if (!std::holds_alternative<ir::MessageBatch>(decoded_source)) {
                        std::cout << R"({"refusal":"invalid_source"})";
                        return 0;
                    }
                    auto source = std::get<ir::MessageBatch>(transfer::move(decoded_source));
                    auto begin = satellite::Clock::now();
                    auto result = encoder.encode(source, previous);
                    if (item + 1 == blocks->end() && !encoder.close()) {
                        std::cout << R"({"refusal":"close"})";
                        return 0;
                    }
                    if (auto* reason = std::get_if<receipt_probe::Refusal>(&result)) {
                        using Why = receipt_probe::Refusal;
                        std::cout << Json{{"refusal", *reason == Why::projection ? "projection"
                                                      : *reason == Why::freeze   ? "freeze"
                                                                                 : "unsupported"}}
                                         .dump();
                        return 0;
                    }
                    run.emplace(std::get<receipt_probe::Encoded>(transfer::move(result)));
                    previous += run->ends.size();
                    encode_ns += satellite::elapsed(begin);
                }
                auto pin = run ? run->pin : storage->seal(item->at("wire").get<std::string>());
                auto ends = run ? Json(run->ends) : item->at("ends");
                auto begin = satellite::Clock::now();
                Json facts;
                if (action == "write")
                    wire_json::replace(&facts, item->at("satellite"));
                else if (action == "receipt-write")
                    wire_json::replace(&facts, satellite::derive(&*item, &*run));
                else
                    satellite::checked(&facts, &*item, {pin.bytes(), &ends}, keys.empty(),
                                       run ? run->source : satellite::decode(item->at("segment")));
                derive_ns += satellite::elapsed(begin);
                if (facts.is_null()) {
                    std::cout << R"({"refusal":"unmatched"})";
                    return 0;
                }
                auto saved = wire::capture(&binding, cut, parent, keys.size(), transfer::move(pin),
                                           transfer::move(ends), transfer::move(facts));
                CHECK(std::holds_alternative<Json>(saved));
                wire_json::replace(
                    &turn,
                    Json{{"turn_id", cut},
                         {"messages", Json::array({std::get<Json>(transfer::move(saved))})}});
            }
            auto count = turn.at("messages").size();
            auto prior = keys;
            keys.push_back(Json::array({cut, count}));
            Json memory{{"representation", baseline ? "ir" : "wire"},
                        {"l1_turns", Json::array()},
                        {"last_cut", cut}};
            if (deferred != input.end() && item + 1 == blocks->cend())
                wire_json::put(&memory, "deferred", std::exchange(*deferred, {}));
            p::SnapshotShellQuery shell{
                {"pal:resident", "pal:resident", "round", keys.size(), 1, "closed-wire-probe"},
                {{"memory", "test-wire-v1", pack(transfer::move(memory))}}};
            auto receipt =
                journal.save_history(transfer::move(shell),
                                     pack({{"table", 1},
                                           {"prior_table", prior.empty() ? 0 : 1},
                                           {"prior", prior},
                                           {"keys", keys},
                                           {"changed", Json::array({transfer::move(turn)})}}),
                                     false);
            CHECK(receipt.failure.ok() && receipt.changed && receipt.sequence == keys.size());
            sizes.push_back(receipt.last_bytes);
            parent.assign(cut);
        }
        if (input.value("measure", false))
            std::cout << Json{
                {"write_ns", satellite::elapsed(writing)},
                {"sizes", sizes},
                {"encode_ns", encode_ns},
                {"derive_ns",
                 derive_ns}}.dump();
        else
            std::cout << sizes.dump();
        return 0;
    }
    auto decoding = satellite::Clock::now();
    auto decoded = p::decode_value(std::exchange(loaded.snapshot, {}));
    CHECK(decoded.failure.ok());
    auto* payload = p::memory_payload(&decoded.value);
    CHECK(payload);
    if (action == "publish") {
        satellite::out::Owner owner(argv[2], std::vector<unsigned char>(32, 0x38));
        auto receipt =
            owner.reconcile_current({{payload->at("incarnation").get<std::string>(),
                                      {},
                                      payload->at("compact_ids").get<std::vector<std::string>>()},
                                     true});
        std::cout << Json{{"complete", receipt.complete()}, {"stage", int(receipt.stage)}}.dump();
        return 0;
    }
    if (action == "advance") {
        CHECK(loaded.sequence && payload->contains("last_cut"));
        bool reset = input.at("reset").get<bool>();
        wire_json::replace(payload,
                           Json{{"l1_turns", Json::array()},
                                {"incarnation", reset ? "next" : "inc"},
                                {"compact_ids", reset ? Json::array() : Json::array({"compact"})}});
        wire_json::put(&decoded.value, "sequence", loaded.sequence + 1);
        auto receipt = journal.save(pack(transfer::move(decoded).value), false);
        CHECK(receipt.failure.ok() && receipt.changed && receipt.sequence == loaded.sequence + 1);
        std::cout << "true";
        return 0;
    }
    CHECK(payload->at("representation") == (baseline ? "ir" : "wire"));
    CHECK(payload && payload->contains("last_cut") && payload->contains("l1_turns"));
    auto cut = payload->at("last_cut").get<std::string>();
    auto turns = std::exchange(payload->at("l1_turns"), {});
    CHECK(!turns.empty() && turns.size() + payload->value("terminal", false) == loaded.sequence);
    if (!baseline && turns.front().at("messages").front().at("binding") != binding.key()) {
        std::cout << R"({"refusal":"incompatible"})";
        return 0;
    }
    if (baseline) {
        history::ArchiveProjection projection;
        std::vector<ir::MessageBatch> batches;
        for (auto t = turns.begin(); t != turns.end(); ++t) {
            batches.push_back(satellite::decode(std::exchange(t->at("messages"), {})));
            if (action == "ir-stage")
                CHECK(satellite::project(&projection, t->at("source").get<std::string>(),
                                         t->at("fields"), batches.back()));
        }
        if (action == "ir-stage")
            satellite::stage(argv[2], &projection, input.at("reset").get<bool>());
        else
            satellite::measure(read_ns, decoding);
        return 0;
    }
    auto deferred = payload->find("deferred");
    if (action == "sat-load" || action == "sat-stage" || action == "round-stage" ||
        action == "summary") {
        auto restored = wire::restore(&binding, cut, transfer::move(turns), port.get());
        CHECK(std::holds_alternative<wire::RestoredPrefix>(restored));
        auto prefix = std::get<wire::RestoredPrefix>(transfer::move(restored));
        if (action == "sat-load" && deferred != payload->end()) {
            auto pending = satellite::decode(deferred->at("segment"));
            std::cout << Json{{"deferred_messages", pending->size()},
                              {"frozen_blocks", prefix.index.size()}}
                             .dump();
            return 0;
        }
        if (action == "summary") {
            if (!join_tail(&prefix, payload, argv[0]))
                return 0;
            satellite::summary(transfer::move(input), &prefix.index);
        } else if (action == "sat-stage" || action == "round-stage") {
            history::ArchiveProjection projection;
            for (std::size_t n = 0; n < prefix.index.size(); ++n)
                CHECK(satellite::expand(&projection, &prefix.index.at(n),
                                        prefix.input.frozen[n].bytes()));
            if (deferred != payload->end())
                CHECK(satellite::project(&projection, deferred->at("turn_id").get<std::string>(),
                                         deferred->at("fields"),
                                         satellite::decode(deferred->at("segment"))));
            satellite::stage(argv[2], &projection, input.at("reset").get<bool>());
        } else
            satellite::measure(read_ns, decoding);
        return 0;
    }
    auto target = binding;
    if (switching) {
        target.shape.assign(input.at("shape").get<std::string>());
        target.policy.assign(input.at("policy").get<std::string>());
        target.wire_generation.assign(input.at("generation").get<std::string>());
        auto request = std::exchange(input.at("request"), {});
        wire_json::replace(&input, transfer::move(request));
    }
    auto other = binding;
    other.policy.assign("ordinary/no-markers/high");
    CHECK((std::get<wire::Refusal>(wire::restore(&other, cut, turns, port.get())) ==
           wire::Refusal::incompatible));
    auto different_wire = binding;
    different_wire.wire_generation.assign("v2");
    CHECK((std::get<wire::Refusal>(wire::restore(&different_wire, cut, turns, port.get())) ==
           wire::Refusal::incompatible));
    CHECK((std::get<wire::Refusal>(wire::restore(&binding, "stale", turns, port.get())) ==
           wire::Refusal::invalid));
    for (auto field : {"parent", "ordinal", "ends", "wire"}) {
        auto broken = turns;
        wire_json::put(&broken.back()["messages"][0], field, "invalid");
        CHECK((std::get<wire::Refusal>(wire::restore(&binding, cut, transfer::move(broken),
                                                     port.get())) == wire::Refusal::invalid));
    }
    if (turns.size() > 1) {
        auto truncated = turns;
        truncated.erase(truncated.end() - 1);
        CHECK((std::get<wire::Refusal>(wire::restore(&binding, cut, transfer::move(truncated),
                                                     port.get())) == wire::Refusal::invalid));
        auto repeated = turns;
        repeated.push_back(turns.back());
        CHECK((std::get<wire::Refusal>(wire::restore(&binding, cut, transfer::move(repeated),
                                                     port.get())) == wire::Refusal::invalid));
        auto reordered = Json::array();
        for (auto it = turns.crbegin(); it != turns.crend(); ++it)
            reordered.push_back(*it);
        CHECK((std::get<wire::Refusal>(wire::restore(&binding, cut, transfer::move(reordered),
                                                     port.get())) == wire::Refusal::invalid));
    }
    storage->refuse = true;
    CHECK((std::get<wire::Refusal>(wire::restore(&binding, cut, turns, port.get())) ==
           wire::Refusal::storage));
    storage->refuse = false;
    auto restored = wire::restore(&target, cut, transfer::move(turns), port.get());
    if (switching && std::get_if<wire::Refusal>(&restored) &&
        std::get<wire::Refusal>(restored) == wire::Refusal::incompatible) {
        std::cout << Json{{"refusal", "incompatible"}}.dump();
        return 0;
    }
    CHECK(std::holds_alternative<wire::RestoredPrefix>(restored));
    auto prefix = std::get<wire::RestoredPrefix>(transfer::move(restored));
    if (round) {
        auto items = input.find(contract.field);
        if (items == input.end() || !items->is_array() || !items->empty()) {
            std::cout << R"({"refusal":"open_seam"})";
            return 0;
        }
    } else if (contract.layout == receipt_probe::Layout::messages) {
        auto rows = input.find(contract.field);
        if (rows == input.end() || !rows->is_array() || rows->empty() ||
            !rows->front().contains("role") || rows->front().at("role") != "user") {
            std::cout << R"({"refusal":"open_seam"})";
            return 0;
        }
    }
    if (!join_tail(&prefix, payload, argv[0]))
        return 0;
    auto refs = prefix.input.frozen;
    std::array splices{std::exchange(prefix.input, {}).take_splice(contract.field)};
    auto body = shapes::assemble_wire(&input, splices, port.get());
    CHECK(std::holds_alternative<http::ChunkBody>(body));
    std::string text;
    std::size_t reused = 0;
    auto chunks = std::get<http::ChunkBody>(transfer::move(body)).chunks;
    for (auto chunk = chunks.cbegin(); chunk != chunks.cend(); ++chunk) {
        text.append(chunk->bytes());
        if (reused < refs.size() && chunk->shares_backing(refs[reused]))
            ++reused;
    }
    CHECK(reused == refs.size());
    std::cout
        << Json{{"request", transfer::move(text)}, {"index", transfer::move(prefix).index}}.dump();
}
