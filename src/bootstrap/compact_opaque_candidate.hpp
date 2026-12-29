#pragma once
#include "../include/pal_native/transfer.hpp"
#include "compact_text_candidate.hpp"
#include "../model/replay_guard.hpp"

namespace pal::native_v1::bootstrap {
// The Memory owner receives a detached validated replay value, never a
// transport handle, endpoint mount, credentials, or permission to invoke.
struct CompactOpaqueCandidate {
    std::string identity;
    ir::Replay replay;
};
using CompactOpaqueResult = std::variant<CompactOpaqueCandidate, CompactCandidateFailure>;

// Only visible replay text can carry a previously issued handle. Never
// search ciphertext, signatures, provider metadata or tool arguments.
inline std::set<std::string> visible_snapshot_handles(ir::Replay const* replay,
                                                      std::set<std::string> const* available) {
    std::set<std::string> found;
    auto scan = [available, found = &found](ir::Json const* value) {
        if (!value->is_string())
            return;
        std::string_view text = value->get_ref<std::string const&>();
        constexpr std::string_view digits = "0123456789abcdef";
        for (auto start = text.find_first_of(digits); start != text.npos;) {
            auto end = text.find_first_not_of(digits, start);
            if ((end == text.npos ? text.size() : end) - start == 32) {
                std::string id(text.substr(start, 32));
                if (available->contains(id))
                    found->insert(transfer::move(id));
            }
            if (end == text.npos)
                break;
            start = text.find_first_of(digits, end);
        }
    };
    auto const* output = &replay->payload.at("output");
    for (auto item = output->cbegin(); item != output->cend(); ++item) {
        auto type = model::replay::text(&*item, "type");
        if (type != "message" && type != "function_call_output" && type != "compaction")
            continue;
        auto body = item->find(type == "function_call_output" ? "output" : "content");
        if (body == item->end())
            continue;
        if (body->is_string())
            scan(&*body);
        else if (body->is_array())
            for (auto part = body->cbegin(); part != body->cend(); ++part)
                if (part->is_object() && part->contains("text"))
                    scan(&part->at("text"));
    }
    return found;
}

[[nodiscard]] inline std::variant<std::string, CompactCandidateFailure>
opaque_identity(ir::Replay const* replay) {
    namespace checkpoint = history::checkpoint;
    auto invalid = [](std::string why) {
        return CompactCandidateFailure{checkpoint::Code::validation, transfer::move(why)};
    };
    auto valid_id = [](std::string_view value) {
        return !value.empty() && ir::valid_utf8(value) && value.find('\0') == value.npos;
    };
    if (replay->source_payload || !valid_id(replay->endpoint_id) || !valid_id(replay->model_id) ||
        !model::replay::window_schema(replay) || ir::validate_wire_json(&replay->payload))
        return invalid("invalid opaque compact replay value");
    auto const* marker = &replay->payload["_pal_compaction"];
    auto bound = marker->find("input_token_upper_bound"), prefix = marker->find("covered_prefix");
    auto adapter = model::replay::text(marker, "adapter");
    constexpr std::string_view lineage = "native-assembly.v1:";
    auto origin = model::replay::text(marker, "origin");
    auto digest = [](std::string_view text) {
        return text.size() == 64 && text.find_first_not_of("0123456789abcdef") == text.npos;
    };
    if (bound == marker->end() || !bound->is_number_unsigned() || !bound->get<std::uint64_t>() ||
        prefix == marker->end() || !prefix->is_array() || !adapter.starts_with(lineage) ||
        !digest(std::string_view(adapter).substr(lineage.size())) || !digest(origin))
        return invalid("opaque compact marker is not a bound native result");
    // Hash the exact canonical serialized replay once at this cold boundary.
    // This identity is only a candidate/READY cut fence, not model authority.
    auto canonical = ir::Json{{"shape", replay->shape.value},
                              {"endpoint", replay->endpoint_id},
                              {"model", replay->model_id}}
                         .dump();
    canonical += replay->payload.dump();
    auto identity = history::prompt_context::digest("pal.native.compact.opaque.v1:" +
                                                    transfer::move(canonical));
    if (std::holds_alternative<std::string>(identity))
        return std::get<std::string>(transfer::move(identity));
    return CompactCandidateFailure{checkpoint::Code::capture,
                                   "opaque candidate digest unavailable"};
}
[[nodiscard]] inline CompactOpaqueResult prepare_compact_opaque(ir::Replay value) {
    auto identity = opaque_identity(&value);
    if (auto* failure = std::get_if<CompactCandidateFailure>(&identity))
        return CompactCandidateFailure{failure->code, std::exchange(failure->diagnostic, {})};
    return CompactOpaqueCandidate{std::get<std::string>(transfer::move(identity)),
                                  transfer::move(value)};
}
}
