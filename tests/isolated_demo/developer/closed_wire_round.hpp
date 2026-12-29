#pragma once
#include "../../../src/bootstrap/round_wire_capture.hpp"
#include <poll.h>

namespace round_probe {
using Delta = bootstrap::round_wire::Delta;

// Only the stand-alone process blocks. Resident joins the existing FF
// completion through its normal asynchronous checkpoint barrier.
static p::Admission barrier(p::Lane* lane, Json const* keys) {
    Json memory{{"representation", "wire"},
                {"l1_turns", Json::array()},
                {"last_cut", keys->back().front()},
                {"terminal", true}};
    p::SnapshotShellQuery shell{
        {"pal:resident", "pal:resident", "turn", keys->size() + 1, 1, "closed-wire-probe"},
        {{"memory", "test-wire-v1", pack(transfer::move(memory))}}};
    return lane->submit_history_metadata(transfer::move(shell),
                                         pack({{"table", 1u},
                                               {"prior_table", 1u},
                                               {"prior", *keys},
                                               {"keys", *keys},
                                               {"changed", Json::array()}}),
                                         {}, false, nullptr);
}
static p::Reply join(p::Lane* lane, Json const* keys, bool terminal) {
    auto admission = terminal ? barrier(lane, keys) : lane->submit_round_flush();
    CHECK(admission.failure.ok());
    pollfd fd{lane->wake_fd(), POLLIN, 0};
    CHECK(::poll(&fd, 1, 10000) == 1);
    auto receipt = lane->take(admission.ticket);
    CHECK(receipt.ready && receipt.transport.ok());
    CHECK(lane->finish_round_queue().ok());
    return transfer::move(receipt).reply;
}
static Json run(std::string_view executable, std::string root, p::Hash key, wire::Binding binding,
                Json input) {
    auto blocks = input.find("blocks");
    if (blocks == input.end() || !blocks->is_array() || blocks->empty())
        return {{"refusal", "empty"}};
    auto contract = receipt_probe::contract();
    receipt_probe::Encoder encoder;
    if (!encoder.open(executable, receipt_probe::Boundary::tool_round))
        return {{"refusal", "image"}};
    p::Lane lane(transfer::move(root), p::Key(key), false, true);
    CHECK(lane.status().ok());
    auto keys = Json::array();
    std::string refusal;
    shapes::WireArray prefix;
    auto store = flux_foundry::make_lite_ptr<Storage>();
    model::IoPort<model::WireStorage> port(store);
    auto requests = Json::array();
    auto target = input.find("shell");
    if (target != input.end() &&
        (!target->is_object() || !target->contains(contract.field) ||
         !target->at(contract.field).is_array() || !target->at(contract.field).empty()))
        return {{"refusal", "open_seam"}};
    for (auto block = blocks->cbegin(); block != blocks->cend(); ++block) {
        if (!block->contains("turn_id") || !blocks->front().contains("turn_id") ||
            block->at("turn_id") != blocks->front().at("turn_id")) {
            refusal.assign("turn_mismatch");
            break;
        }
        auto source = block->find("segment");
        if (source == block->end()) {
            refusal.assign("invalid_source");
            break;
        }
        auto decoded = ir::decode_messages(*source);
        if (!std::holds_alternative<ir::MessageBatch>(decoded)) {
            refusal.assign("invalid_source");
            break;
        }
        auto result = encoder.encode(std::get<ir::MessageBatch>(transfer::move(decoded)),
                                     prefix.frozen_items);
        auto* run = std::get_if<receipt_probe::Encoded>(&result);
        if (!run) {
            refusal.assign("unsupported");
            break;
        }
        auto facts = satellite::derive(&*block, run);
        if (facts.is_null()) {
            refusal.assign("unmatched");
            break;
        }
        auto cut = "cut-" + std::to_string(keys.size());
        Json memory{{"representation", "wire"}, {"l1_turns", Json::array()}, {"last_cut", cut}};
        p::SnapshotShellQuery shell{
            {"pal:resident", "pal:resident", "round", keys.size() + 1, 1, "closed-wire-probe"},
            {{"memory", "test-wire-v1", pack(transfer::move(memory))}}};
        Delta capture{binding, cut, keys, run->pin, run->ends, transfer::move(facts)};
        if (input.value("fail_at", -1) == static_cast<int>(keys.size()))
            capture.ends.clear();
        auto admission =
            lane.submit_round_capture(transfer::move(shell), transfer::move(capture), {});
        if (!admission.ok()) {
            refusal.assign("queue");
            break;
        }
        keys.push_back(Json::array({cut, 1u}));
        prefix.frozen_items += run->ends.size();
        auto encoded = std::get<receipt_probe::Encoded>(transfer::move(result));
        prefix.frozen.push_back(transfer::move(encoded).pin);
        // Consume the very same pin before joining the FIFO. The no-shell
        // case simulates an interrupt with no subsequent generation.
        if (target != input.end()) {
            auto draft = prefix;
            std::array splices{std::exchange(draft, {}).take_splice(contract.field)};
            auto body = shapes::assemble_wire(&*target, splices, port.get());
            CHECK(std::holds_alternative<http::ChunkBody>(body));
            auto chunks = std::get<http::ChunkBody>(transfer::move(body)).chunks;
            std::string bytes;
            std::size_t reused = 0;
            for (auto item = chunks.cbegin(); item != chunks.cend(); ++item) {
                bytes.append(item->bytes());
                if (reused < prefix.frozen.size() && item->shares_backing(prefix.frozen[reused]))
                    ++reused;
            }
            CHECK(reused == keys.size());
            requests.push_back(transfer::move(bytes));
        }
    }
    CHECK(encoder.close());
    bool terminal = refusal.empty() && input.value("terminal", false);
    auto joined = keys.empty() ? p::Reply{} : join(&lane, &keys, terminal);
    CHECK(lane.close_async().ok());
    if (!joined.failure.ok())
        refusal.assign("storage");
    if (!refusal.empty())
        return {{"refusal", refusal}, {"queued", keys.size()}};
    CHECK(joined.sequence == keys.size() + terminal);
    return {{"joined", joined.sequence}, {"requests", transfer::move(requests)}};
}
}
