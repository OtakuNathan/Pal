#pragma once
#include <algorithm>
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "role_checkpoint_file.hpp"

namespace pal::native_v1::history::role_checkpoint_replay {
namespace file = role_checkpoint_file;
namespace auth = role_checkpoint_auth;
namespace p = persistence;
namespace fern = security::fernet;
inline constexpr unsigned contract_version = 1;
enum class Code {
    ok,
    invalid_version,
    invalid_binding,
    file,
    digest,
    authentication,
    identity,
    history
};
struct Query {
    std::string root, session, attempt, digest, workflow, stage;
    std::uint64_t fence{};
};
struct Receipt {
    Code code = Code::ok;
    file::Code file_code = file::Code::ok;
    file::Stage stage = file::Stage::input;
    int system{};
    auth::Code auth_code = auth::Code::ok;
    std::string turns;
};
inline bool digest_text(std::string_view text) noexcept {
    return text.size() == 64 && std::ranges::all_of(text, [](char ch) {
               return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
           });
}
// Select only the existing inline L1 value. Preserve raw JSON numbers
// and every part/replay field for the existing exact IR converter.
inline Receipt project_l1(std::string plaintext) {
    fern::Cleansed selected(transfer::move(plaintext));
    for (auto key : {"runtime_snapshot", "modules", "memory", "payload", "l1_turns"}) {
        auto parsed = ir::split_json_object_strict(selected.value);
        if (!std::holds_alternative<ir::JsonObjectMembers>(parsed))
            return {Code::history};
        auth::FragmentCleanup cleanup{std::get<ir::JsonObjectMembers>(transfer::move(parsed))};
        auto found = std::ranges::find(cleanup.fields, key, &ir::JsonObjectMember::key);
        if (found == cleanup.fields.end())
            return {Code::history};
        if (!selected.value.empty())
            OPENSSL_cleanse(selected.value.data(), selected.value.size());
        selected.value.assign(std::exchange(found->value, {}));
    }
    if (selected.value.empty() || selected.value.front() != '[')
        return {Code::history};
    return {Code::ok, file::Code::ok, file::Stage::read,
            0,        auth::Code::ok, std::exchange(selected.value, {})};
}
inline Receipt observe(std::string root, std::string session, std::string attempt,
                       std::string digest, std::string workflow, std::string stage,
                       std::uint64_t assignment_fence) {
    if (!file::component(session) || !file::component(attempt) || !digest_text(digest) ||
        workflow.empty() || stage.empty() || !assignment_fence)
        return {Code::invalid_binding};
    auto raw = file::read_selected_attempt(root, session, transfer::move(attempt));
    if (raw.code != file::Code::ok)
        return {Code::file, raw.code, raw.stage, raw.system};
    auto observed = p::sha256_bytes(std::as_bytes(std::span(raw.raw)));
    if (!observed.failure.ok() || p::hex(observed.value) != digest)
        return {Code::digest};
    auto decoded = auth::decode_envelope(raw.raw);
    if (auto* failure = std::get_if<auth::Receipt>(&decoded))
        return {Code::authentication, file::Code::ok, file::Stage::read, failure->system,
                failure->code};
    auto envelope = std::get<auth::PublicEnvelope>(transfer::move(decoded));
    // The old producer fence belongs to its prior assignment, not the new
    // one. The exact selected digest and the logical role identity are the
    // authority for restoration. Only presence of a positive current fence
    // is required; these independently scoped fence values are not compared.
    if (envelope.identity[0] != session || envelope.identity[1] != workflow ||
        envelope.identity[2] != stage)
        return {Code::identity};
    auto derived = auth::checkpoint_key(transfer::move(root));
    if (auto* failure = std::get_if<auth::KeyFailure>(&derived))
        return {Code::authentication, file::Code::ok, file::Stage::read, failure->system,
                auth::Code::authentication};
    auto opened =
        auth::authenticate_envelope(transfer::move(envelope), &std::get<fern::Key>(derived));
    if (opened.code != auth::Code::ok)
        return {Code::authentication, file::Code::ok, file::Stage::read, opened.system,
                opened.code};
    return project_l1(transfer::move(opened).plaintext);
}
}
