#pragma once
#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/interop/octets/character.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "../persistence/io.hpp"
#include "pal_native/runtime_config.hpp"
#include "pal_native/json_tokens.hpp"
#include "pal_native/json_values.hpp"
#include <optional>

namespace pal::native_v1::memory::embedding_configuration {
namespace p = persistence;
enum class Stage {
    complete,
    input,
    open,
    read,
    render,
    digest,
    conflict,
    write,
    rename,
    sync,
    cleanup
};
struct Receipt {
    Stage stage = Stage::complete;
    int system = 0, cleanup = 0;
    p::Extent extent = p::Extent::not_applied;
    std::string digest{};
};
using Edits = std::vector<config::EmbeddingEdit>;
inline std::optional<Edits> decode(std::string patch) {
    using Field = config::EmbeddingField;
    auto parsed = ir::split_json_object_strict(patch);
    auto* entries = std::get_if<ir::JsonObjectMembers>(&parsed);
    if (!entries || entries->empty())
        return {};
    Edits edits;
    for (auto member = (*entries).begin(); member != (*entries).end(); ++member) {
        auto decoded = ir::parse_json(member->value);
        auto* value = std::get_if<ir::Json>(&decoded);
        if (!value)
            return {};
        if (member->key == "remote_base_urls") {
            if (!value->is_array())
                return {};
            std::vector<std::string> urls;
            for (auto row = (*value).begin(); row != (*value).end(); ++row) {
                if (!row->is_string())
                    return {};
                urls.push_back(row->get<std::string>());
            }
            edits.push_back({Field::remote_base_urls, transfer::move(urls)});
            continue;
        }
        if (!value->is_string())
            return {};
        auto text = value->get<std::string>();
        if (text.empty())
            return {};
        Field field;
        if (member->key == "model_name")
            field = Field::model_name;
        else if (member->key == "model_revision")
            field = Field::model_revision;
        else if (member->key == "text_processing_version")
            field = Field::text_processing_version;
        else if (member->key == "local_base_url")
            field = Field::local_base_url;
        else
            return {};
        edits.push_back({field, transfer::move(text)});
    }
    return edits;
}
inline std::optional<std::string> digest(std::string_view bytes) {
    p::Hash hash{};
    unsigned length = 0;
    if (EVP_Digest(bytes.data(), bytes.size(), hash.data(), &length, EVP_sha256(), nullptr) != 1 ||
        length != hash.size())
        return {};
    return p::hex(hash);
}
inline bool valid_digest(std::string_view value) {
    return value.size() == 64 && std::ranges::all_of(value, [](char c) {
               return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
           });
}
struct Source {
    std::string text;
    p::Descriptor file;
    p::Fingerprint stamp{};
};
inline constexpr char name[] = "config.toml";
inline bool unchanged(int directory, Source const* source) {
    if (!source->file.valid()) {
        auto exists = p::entry_exists(directory, name);
        return exists.failure.ok() && !exists.value;
    }
    struct stat a{}, b{};
    auto current = p::fingerprint(source->file.get(), 0);
    return current.failure.ok() && current.value == source->stamp &&
           ::fstat(source->file.get(), &a) == 0 &&
           ::fstatat(directory, name, &b, AT_SYMLINK_NOFOLLOW) == 0 && a.st_dev == b.st_dev &&
           a.st_ino == b.st_ino;
}
inline std::variant<Source, Receipt> read(int directory) {
    constexpr std::size_t limit = 16 * 1024 * 1024;
    p::Descriptor file(::pal::native_v1::posix::open_at(
        directory, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
    if (!file.valid()) {
        if (errno == ENOENT)
            return Source{};
        return Receipt{Stage::open, errno};
    }
    auto stamp = p::fingerprint(file.get(), 0);
    if (!stamp.failure.ok() || stamp.value.size > limit)
        return Receipt{Stage::read, stamp.failure.ok() ? EFBIG : stamp.failure.system};
    Source source{{}, transfer::move(file), stamp.value};
    p::Bytes bytes(stamp.value.size);
    if (!p::read_all(source.file.get(), bytes))
        return Receipt{Stage::read, errno};
    if (!unchanged(directory, &source))
        return Receipt{Stage::conflict, ESTALE};
    // The durable legacy SHA-256 was made from Python text mode, not raw CRLF.
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        char c = static_cast<char>(bytes[i]);
        if (c == '\r') {
            if (i + 1 < bytes.size() && bytes[i + 1] == '\n')
                ++i;
            c = '\n';
        }
        source.text += c;
    }
    return source;
}
struct Prepared {
    std::string text, before, target;
};
inline std::variant<Prepared, Receipt> prepare(std::string source, Edits edits) {
    auto before = digest(source);
    auto render = config::render_embedding_config(transfer::move(source), transfer::move(edits));
    auto* target = std::get_if<config::EmbeddingRender>(&render);
    if (!target)
        return Receipt{Stage::render};
    auto after = digest(target->bytes);
    if (!before || !after)
        return Receipt{Stage::digest};
    return Prepared{std::exchange(target->bytes, {}), *transfer::move(before),
                    *transfer::move(after)};
}
// One compare-and-replace transaction. The existing offline root/package
// lease excludes the resident and other migration writers. No catalogue
// publication or journal transition is performed here.
inline Receipt settle(int directory, Edits edits, std::string before, std::string target) {
    if (!valid_digest(before) || !valid_digest(target))
        return {Stage::input};
    auto loaded = read(directory);
    if (std::holds_alternative<Receipt>(loaded))
        return std::get<Receipt>(transfer::move(loaded));
    auto source = std::get<Source>(transfer::move(loaded));
    auto observed = digest(source.text);
    if (!observed)
        return {Stage::digest};
    if (*observed != before && *observed != target)
        return {Stage::conflict};
    auto planned = prepare(source.text, transfer::move(edits));
    if (std::holds_alternative<Receipt>(planned))
        return std::get<Receipt>(transfer::move(planned));
    auto candidate = std::get<Prepared>(transfer::move(planned));
    if (candidate.target != target)
        return {Stage::conflict};
    if (*observed == target) {
        if (!unchanged(directory, &source))
            return {Stage::conflict, ESTALE};
        // Recover a prior rename whose directory sync was uncertain.
        if (::fsync(directory) != 0)
            return {Stage::sync, errno, 0, p::Extent::unknown, transfer::move(target)};
        if (auto error = source.file.close())
            return {Stage::cleanup, error, 0, p::Extent::committed, transfer::move(target)};
        return {Stage::complete, 0, 0, p::Extent::committed, transfer::move(target)};
    }
    auto nonce = p::random_hash();
    if (!nonce.failure.ok())
        return {Stage::write, nonce.failure.system};
    auto temporary = ".embedding-config-" + p::hex(nonce.value);
    p::Descriptor output(::pal::native_v1::posix::open_at(
        directory, temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (!output.valid())
        return {Stage::write, errno};
    Receipt outcome;
    auto bytes =
        std::span(interop::octets(std::as_const(candidate.text).data()), candidate.text.size());
    if (!p::write_all(output.get(), bytes, 0) || ::fsync(output.get()) != 0) {
        outcome.stage = Stage::write;
        outcome.system = errno;
    }
    if (auto error = output.close(); error && outcome.stage == Stage::complete) {
        outcome.stage = Stage::write;
        outcome.system = error;
    }
    if (outcome.stage == Stage::complete && !unchanged(directory, &source)) {
        outcome.stage = Stage::conflict;
        outcome.system = ESTALE;
    }
    if (outcome.stage == Stage::complete &&
        ::renameat(directory, temporary.c_str(), directory, name) != 0) {
        outcome.stage = Stage::rename;
        outcome.system = errno;
    }
    if (outcome.stage != Stage::complete) {
        if (::unlinkat(directory, temporary.c_str(), 0) != 0)
            outcome.cleanup = errno;
        return outcome;
    }
    if (::fsync(directory) != 0)
        return {Stage::sync, errno, 0, p::Extent::unknown, transfer::move(target)};
    if (auto error = source.file.close())
        return {Stage::cleanup, error, 0, p::Extent::committed, transfer::move(target)};
    return {Stage::complete, 0, 0, p::Extent::committed, transfer::move(target)};
}
inline Receipt preview(int directory, Edits edits, std::string before) {
    auto loaded = read(directory);
    if (std::holds_alternative<Receipt>(loaded))
        return std::get<Receipt>(transfer::move(loaded));
    auto source = std::get<Source>(transfer::move(loaded));
    auto plan = prepare(std::exchange(source.text, {}), transfer::move(edits));
    if (std::holds_alternative<Receipt>(plan)) {
        auto failed = std::get<Receipt>(transfer::move(plan));
        if (auto error = source.file.close(); error && !failed.cleanup)
            failed.cleanup = error;
        return failed;
    }
    Receipt receipt;
    auto result = std::get<Prepared>(transfer::move(plan));
    if (result.before != before || !unchanged(directory, &source))
        receipt.stage = Stage::conflict;
    else
        receipt.digest.assign(transfer::move(result).target);
    if (auto error = source.file.close(); error && receipt.stage == Stage::complete)
        return {Stage::cleanup, error};
    return receipt;
}
inline Receipt run(std::string root, std::string patch, std::string before,
                   std::optional<std::string> target) {
    if (root.empty() || root.find('\0') != root.npos || !valid_digest(before))
        return {Stage::input};
    auto edits = decode(transfer::move(patch));
    if (!edits)
        return {Stage::input};
    p::Descriptor directory(::pal::native_v1::posix::open_file(
        root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!directory.valid())
        return {Stage::open, errno};
    auto receipt = target
                       ? settle(directory.get(), *transfer::move(edits), transfer::move(before),
                                *transfer::move(target))
                       : preview(directory.get(), *transfer::move(edits), transfer::move(before));
    if (auto error = directory.close(); error) {
        if (receipt.stage == Stage::complete) {
            receipt.stage = Stage::cleanup;
            receipt.system = error;
        } else if (!receipt.cleanup)
            receipt.cleanup = error;
    }
    return receipt;
}

}
