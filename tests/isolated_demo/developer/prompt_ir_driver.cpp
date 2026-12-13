#include "pal_native/prompt_ir.hpp"
#include "pal_native/legacy_request_record.hpp"
#include <iostream>
#include <iterator>
#include <fstream>
#include <ctime>
#include <chrono>
#include <charconv>
#include <limits>
namespace ir = pal::native_v1::ir;

std::optional<std::uint64_t> pss() {
    std::ifstream stream("/proc/self/smaps_rollup");
    std::string line;
    while (std::getline(stream, line)) {
        if (!line.starts_with("Pss:"))
            continue;
        auto first = line.find_first_not_of(" \t", 4);
        if (first == line.npos)
            return {};
        std::uint64_t value = 0;
        if (std::from_chars(line.data() + first, line.data() + line.size(), value).ec ==
            std::errc{})
            return value;
    }
    return {};
}
int reject(ir::Error const& error) {
    constexpr std::string_view kinds[] = {"syntax", "limit", "schema"};
    std::cerr << kinds[static_cast<unsigned>(error.kind)] << ": " << error.diagnostic << '\n';
    return 1;
}
#define DRIVER_TRY(name, expression)                                                               \
    auto name##_result = (expression);                                                             \
    if (auto* error = std::get_if<ir::Error>(&name##_result))                                      \
        return reject(*error);                                                                     \
    auto name = std::get<0>(std::move(name##_result))
int main(int argc, char** argv) {
    using namespace ir;
    if (argc != 2)
        return 2;
    auto baseline = pss();
    std::string input(std::istreambuf_iterator<char>(std::cin), {});
    auto mode = std::string_view(argv[1]);
    auto start = std::chrono::steady_clock::now();
    auto cpu = std::clock();
    DRIVER_TRY(json, parse_json(input));
    if (mode == "parse") {
        std::cout << json.dump() << '\n';
        return 0;
    }
    if (mode == "measure") {
        auto hint = json.size();
        DRIVER_TRY(batch, decode_messages(std::move(json), hint));
        std::string{}.swap(input);
        std::uint64_t parts = 0, bytes = 0;
        for (auto const& m : *batch)
            for (auto const& part : m.parts) {
                ++parts;
                if (auto* text = std::get_if<Text>(&part))
                    bytes += text->text.size();
            }
        auto duration =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        auto measured = pss();
        std::cout << Json{{"mode", "native"},
                          {"messages", batch->size()},
                          {"parts", parts},
                          {"text_bytes", bytes},
                          {"baseline_pss_kib", baseline ? Json(*baseline) : Json(nullptr)},
                          {"held_pss_kib", measured ? Json(*measured) : Json(nullptr)},
                          {"cpu_seconds", double(std::clock() - cpu) / CLOCKS_PER_SEC},
                          {"wall_seconds", duration}}
                         .dump()
                  << '\n';
        return 0;
    }
    if (mode == "messages") {
        DRIVER_TRY(batch, decode_messages(std::move(json), 1024));
        DRIVER_TRY(out, encode_messages(batch));
        std::cout << out.dump();
    } else if (mode == "prompt_provenance_owner") {
        DRIVER_TRY(batch, decode_messages(std::move(json)));
        auto out = Json::array();
        for (auto const& message : *batch) {
            auto const& record = message.owner.conversation.prompt;
            auto fields = Json::object();
            for (auto const& entry : record.fields)
                export_conversation_annotation(fields, prompt_provenance_key(entry.field),
                                               entry.value);
            if (record.present()) {
                auto duplicate = message;
                duplicate.metadata[fields.begin().key()] = "duplicate";
                if (!std::holds_alternative<Error>(
                        NativeValues::seal_messages({std::move(duplicate)})))
                    return reject({ErrorKind::schema, "duplicate prompt provenance accepted"});
                auto misplaced = message;
                misplaced.semantic_kind = "ordinary";
                if (!std::holds_alternative<Error>(
                        NativeValues::seal_messages({std::move(misplaced)})))
                    return reject({ErrorKind::schema, "misplaced prompt provenance accepted"});
            }
            out.push_back({{"metadata", message.metadata}, {"record", std::move(fields)}});
        }
        std::cout << out.dump();
    } else if (mode == "text_summary_owner") {
        DRIVER_TRY(batch, decode_messages(std::move(json)));
        auto out = Json::array();
        for (auto const& message : *batch) {
            auto const& record = message.owner.conversation.text_summary;
            auto item = Json{{"metadata", message.metadata}, {"record", nullptr}};
            if (record) {
                item["record"] = {
                    {"kind", record->kind == TextSummaryKind::pal ? "pal" : "bunshin"},
                    {"document", record->document}};
                auto duplicate = message;
                duplicate.metadata["summary"] = "duplicate";
                if (!std::holds_alternative<Error>(
                        NativeValues::seal_messages({std::move(duplicate)})))
                    return reject({ErrorKind::schema, "duplicate summary authority accepted"});
                auto invalid = message;
                invalid.role = Role::user;
                if (!std::holds_alternative<Error>(
                        NativeValues::seal_messages({std::move(invalid)})))
                    return reject({ErrorKind::schema, "summary owner on wrong role accepted"});
                invalid = message;
                invalid.owner.conversation.text_summary->document["unknown"] = true;
                if (!std::holds_alternative<Error>(
                        NativeValues::seal_messages({std::move(invalid)})))
                    return reject({ErrorKind::schema, "unknown summary owner field accepted"});
            }
            out.push_back(std::move(item));
        }
        std::cout << out.dump();
    } else if (mode == "request") {
        DRIVER_TRY(record, decode_request_record(std::move(json), 1024));
        DRIVER_TRY(out, encode_request_record(*record.semantic, std::move(record.owner_metadata)));
        std::cout << out.dump();
    } else if (mode == "semantic_request") {
        DRIVER_TRY(request, decode_request(std::move(json), 1024));
        DRIVER_TRY(out, encode_request(*request));
        std::cout << out.dump();
    } else if (mode == "frozen_request") {
        if (!json.is_object() || !json.contains("request") || !json.contains("segments") ||
            !json.at("segments").is_array())
            return reject({ErrorKind::schema, "invalid fixture envelope"});
        DRIVER_TRY(ref, decode_request(std::move(json.at("request")), 1024));
        auto request = *ref;
        auto const original = request.messages;
        FrozenLeftRef left;
        std::size_t offset = 0, revision = 0;
        for (auto const& size : json.at("segments")) {
            if (!size.is_number_unsigned())
                return reject({ErrorKind::schema, "invalid fixture cut"});
            auto count = size.get<std::uint64_t>();
            if (count > original->size() - offset)
                return reject({ErrorKind::schema, "invalid fixture cut"});
            std::vector<Message> segment(original->begin() + offset,
                                         original->begin() + offset + count);
            auto previous = left;
            ++revision;
            DRIVER_TRY(batch, NativeValues::seal_messages(std::move(segment)));
            DRIVER_TRY(sealed,
                       NativeValues::seal_left(
                           LeftStamp{"scope", "cut-" + std::to_string(revision), revision, 0},
                           std::move(batch), left));
            left = std::move(sealed);
            offset += count;
            if (!left->read([&](FrozenLeftData const& data) {
                    return data.parent == previous && data.message_count == offset &&
                           data.depth == revision;
                }))
                return reject({ErrorKind::schema, "invalid frozen chain"});
        }
        request.left = left;
        DRIVER_TRY(tail, NativeValues::seal_messages(
                             std::vector<Message>(original->begin() + offset, original->end())));
        request.messages = std::move(tail);
        DRIVER_TRY(bound, NativeValues::seal_request(std::move(request)));
        DRIVER_TRY(out, encode_request(*bound));
        std::cout << out.dump();
    } else if (mode == "range_composition") {
        DRIVER_TRY(batch, decode_messages(std::move(json)));
        if (batch->size() != 3)
            return reject({ErrorKind::schema, "range fixture extent"});
        DRIVER_TRY(original, MessageSlice::select(batch, 0, 3));
        DRIVER_TRY(raw, NativeValues::seal_input({original}));
        DRIVER_TRY(wire, NativeValues::model_input(raw));
        DRIVER_TRY(selected, NativeValues::compose_input({{wire, 1, 2, Region::active_dynamic}}));
        DRIVER_TRY(reselected, NativeValues::compose_input({{selected, 0, 2, {}}}));
        auto initial = *wire->slices().begin();
        auto changed = *selected->slices().begin();
        auto retained = *reselected->slices().begin();
        auto view = retained.messages();
        if (view[0].parts.data() != (*batch)[1].parts.data() ||
            initial.identity().matches(changed) || !changed.identity().matches(retained) ||
            view[0].metadata.contains("conversation_timestamp"))
            return reject(
                {ErrorKind::schema, "range did not retain its original owner and projection"});
        DRIVER_TRY(first, MessageSlice::select(batch, 1, 2));
        // Overlapping logical and model ranges borrow one sealed lineage.
        auto raw_view = original.view().messages();
        auto projected_view = first.view(MetadataSelection::model).messages();
        if (batch.read([](MessageBatch::Values const& values) { return values.size(); }) != 3 ||
            raw_view[1].parts.data() != projected_view[0].parts.data())
            return reject({ErrorKind::schema, "overlapping range changed sealed storage"});
        // A returned range independently retains the seal, not the source
        // stack slice. Reclamation is possible after its final real pin.
        std::optional<MessageBatch::Identity> retired;
        {
            auto detached = [&] {
                auto result = NativeValues::seal_messages({(*batch)[0]});
                auto own = std::get<MessageBatch>(std::move(result));
                retired.emplace(own.identity());
                auto local = std::get<MessageSlice>(MessageSlice::select(own, 0, 1));
                return local.view();
            }();
            auto pinned = std::move(detached).messages();
            if (retired->expired() || pinned.size() != 1 ||
                pinned[0].message_id != (*batch)[0].message_id)
                return reject(
                    {ErrorKind::schema, "range did not retain seal after source slice retirement"});
        }
        if (!retired->expired())
            return reject({ErrorKind::schema, "range seal retained after retirement"});
        {
            auto message = [&] {
                auto result = NativeValues::seal_messages({(*batch)[0]});
                auto own = std::get<MessageBatch>(std::move(result));
                retired.emplace(own.identity());
                return MessageRange(own)[0];
            }();
            if (retired->expired() || message.message_id != (*batch)[0].message_id ||
                !message.metadata.is_object())
                return reject(
                    {ErrorKind::schema, "message projection lost seal after range retirement"});
        }
        if (!retired->expired())
            return reject({ErrorKind::schema, "message projection retained seal after retirement"});
        if (first.view(MetadataSelection::model).identity().matches(changed))
            return reject({ErrorKind::schema, "region overlay omitted from cache identity"});
        DRIVER_TRY(active, NativeValues::as_active_input(reselected));
        DRIVER_TRY(combined, NativeValues::append_active(raw, active));
        DRIVER_TRY(addition, NativeValues::seal_messages({(*batch)[0]}));
        DRIVER_TRY(spliced, NativeValues::splice_input(selected, 1, addition));
        auto encode = [](FrozenInput const& input) -> Result<Json> {
            Json values = Json::array();
            for (auto slice : input->slices()) {
                for (auto message : slice.messages()) {
                    auto item = encode_message(message);
                    if (auto* error = std::get_if<Error>(&item))
                        return *error;
                    values.push_back(std::get<Json>(std::move(item)));
                }
            }
            return values;
        };
        DRIVER_TRY(joined, encode(combined));
        DRIVER_TRY(reordered, encode(spliced));
        std::cout << Json{{"joined", std::move(joined)}, {"spliced", std::move(reordered)}}.dump();
    } else if (mode == "request_prefix") {
        DRIVER_TRY(prefix, decode_messages(std::move(json.at("prefix"))));
        DRIVER_TRY(request, decode_request_with_prefix(std::move(json.at("request")), prefix));
        DRIVER_TRY(out, encode_request(*request));
        std::cout
            << Json{{"request", std::move(out)}, {"reused", request->messages == prefix}}.dump();
    } else if (mode == "response") {
        DRIVER_TRY(response, decode_response(std::move(json)));
        DRIVER_TRY(out, encode_response(*response));
        std::cout << out.dump();
    } else if (mode == "invalid_native_enum") {
        Message message;
        message.message_id = "id";
        message.role = static_cast<Role>(100);
        DRIVER_TRY(out, encode_message(message));
        std::cout << out.dump(); // no success expected
    } else if (mode == "invalid_native_counter") {
        Response response;
        response.message.message_id = "id";
        response.message.role = Role::assistant;
        response.usage.raw_counters.push_back({"bad", std::numeric_limits<double>::infinity()});
        DRIVER_TRY(out, encode_response(response));
        std::cout << out.dump();
    } else
        return 2;
    std::cout << '\n';
    return 0;
}
#undef DRIVER_TRY
