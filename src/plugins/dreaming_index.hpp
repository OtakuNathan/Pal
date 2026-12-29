#pragma once
#include "../include/pal_native/bind_once.hpp"
#include "../include/pal_native/static_flow.hpp"
#include "../include/pal_native/interop/posix/symbol.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "dreaming_image.hpp"
#include "../bootstrap/offline_embedding.hpp"
namespace pal::native_v1::dreaming::index {
using Json = nlohmann::json;
namespace b = bootstrap;
namespace o = memory::ollama;
namespace oe = b::offline_embedding;
inline Receipt failure(std::string message) noexcept {
    return {Status::unavailable, transfer::move(message)};
}
inline std::unique_ptr<oe::Image> load(Json const* request,
                                       b::ReviewEmbeddingConfiguration settings) noexcept {
    if (!request->contains("root") || !(*request)["root"].is_string() ||
        !request->contains("generation") || !(*request)["generation"].is_string())
        return {};
    auto root = (*request)["root"].get<std::string>();
    if (root.empty() || root.front() != '/' || root.find('\0') != std::string::npos)
        return {};
    Dl_info here{};
    if (!interop::image_location(&load, &here) || !here.dli_fname)
        return {};
    auto path = std::filesystem::path(here.dli_fname).parent_path() / "sqlite_vec_l3.so";
    return oe::Image::load(path.string(),
                           {transfer::move(root), "sqlite_vec_l3",
                            (*request)["generation"].get<std::string>(), transfer::move(settings)});
}
inline std::unique_ptr<oe::Image> load(Json const* request) noexcept {
    return load(request, {});
}

inline b::ArchiveTokenizer tokenizer(Json values) {
    using J = Json;
    return [terms = transfer::move(values)](std::string encoded) {
        auto texts = J::parse(encoded, nullptr, false);
        if (!texts.is_array())
            return std::string{};
        auto result = J::array();
        for (auto text = texts.begin(); text != texts.end(); ++text) {
            if (!text->is_string())
                return std::string{};
            auto found = terms.find(text->get<std::string>());
            if (found == terms.end())
                return std::string{};
            result.push_back(*found);
        }
        return result.dump();
    };
}
inline Receipt audit(Action action, Json request,
                     b::ReviewEmbeddingConfiguration settings) noexcept {
    auto image = load(&request, transfer::move(settings));
    if (!image)
        return failure("Dreaming SQLite image unavailable");
    std::vector<std::string> expected;
    if (action != Action::snapshot) {
        if (!request["expected"].is_array())
            return {Status::invalid, "Missing candidate coverage"};
        for (auto item_it = (request["expected"]).begin(); item_it != (request["expected"]).end();
             ++item_it) {
            auto* item = &*item_it;
            if (!item->is_string())
                return {Status::invalid, "Invalid candidate identity"};
            expected.push_back(item->get<std::string>());
        }
        if (action == Action::verify && !request["terms"].is_object())
            return {Status::invalid, "Missing candidate terms"};
    }
    const auto operation = action == Action::snapshot ? b::PrivateCheck::read
                           : action == Action::verify ? b::PrivateCheck::verify
                                                      : b::PrivateCheck::queue_missing;
    auto result = image->private_check({operation, transfer::move(expected),
                                        action == Action::verify
                                            ? tokenizer(std::exchange(request["terms"], {}))
                                            : b::ArchiveTokenizer{}});
    if (!result.accepted)
        return failure(std::exchange(result.diagnostic, {}));
    return {Status::ok, transfer::move(result).documents};
}
inline Receipt execute(Action action, Json request) noexcept {
    if (action == Action::snapshot)
        return audit(action, transfer::move(request), {});
    auto* cfg = &request["embedding"];
    if (!request["root"].is_string() || !request["generation"].is_string() || !cfg->is_array() ||
        cfg->size() != 9 || !(*cfg)[0].is_string() || !(*cfg)[1].is_string() ||
        !(*cfg)[2].is_string() || !(*cfg)[3].is_string() || !(*cfg)[4].is_string() ||
        !(*cfg)[5].is_array() || !(*cfg)[6].is_number() || !(*cfg)[7].is_number() ||
        !(*cfg)[8].is_number())
        return {Status::invalid, "Invalid Dreaming embedding configuration"};
    for (auto url = (*cfg)[5].begin(); url != (*cfg)[5].end(); ++url)
        if (!url->is_string())
            return {Status::invalid, "Invalid Dreaming embedding endpoint"};
    b::ReviewEmbeddingConfiguration settings{
        (*cfg)[0].get<std::string>(), (*cfg)[1].get<std::string>(),
        (*cfg)[2].get<std::string>(), (*cfg)[3].get<std::string>(),
        (*cfg)[4].get<std::string>(), (*cfg)[5].get<std::vector<std::string>>(),
        (*cfg)[6].get<double>(),      (*cfg)[7].get<double>(),
        (*cfg)[8].get<double>()};
    if (action != Action::index)
        return audit(action, transfer::move(request), transfer::move(settings));
    auto plan = b::ollama_query::plan_for(settings);
    if (!std::holds_alternative<o::Routes>(plan) || std::get<o::Routes>(plan).targets.empty())
        return failure("Dreaming embedding route unavailable");
    auto routes = ff_static::pending(std::get<o::Routes>(transfer::move(plan)));
    auto image = load(&request, transfer::move(settings));
    if (!image)
        return failure("Dreaming SQLite image unavailable");
    if (request.value("bind", Json(false)) == true) {
        auto bound = image->private_check({b::PrivateCheck::bind_space, {}, {}});
        if (!bound.accepted)
            return failure(std::exchange(bound.diagnostic, {}));
    }
    // Only unpublished generations pass the SQLite image's private checks.
    // End the read transaction before IO. Publication checks each row again.
    for (;;) {
        auto batch = image->private_pending(8);
        if (!batch)
            return failure("Dreaming private index queue unavailable");
        if (batch->rows.empty())
            return {Status::ok, {}};
        std::vector<std::string> inputs;
        for (auto row = batch->rows.begin(); row != batch->rows.end(); ++row)
            inputs.push_back(std::exchange(row->text, {}));
        auto response = oe::drive<o::RouteReply>(ff_static::bind_once(
            [dimension = batch->dimension](auto delivery, auto texts, o::PoolAccess pool,
                                           port::Owner<o::RouteReply> reply) {
                o::submit(transfer::move(pool), transfer::move(delivery), transfer::move(texts), {},
                          dimension, transfer::move(reply));
            },
            routes.steal(), transfer::move(inputs)));
        if (!response.routes || !response.result)
            return failure("Dreaming embedding transport receipt unavailable");
        routes.emplace(*std::exchange(response.routes, std::nullopt));
        auto* vectors = std::get_if<b::RefreshVectors>(&*response.result);
        auto error = b::ollama_query::reason(&*response.result);
        if (!vectors && error.empty())
            return failure("Unexpected Dreaming embedding receipt");
        auto written = image->private_publish(
            *transfer::move(batch), vectors ? std::exchange(*vectors, {}) : b::RefreshVectors{},
            transfer::move(error));
        if (written.code != memory::index_refresh::Code::completed)
            return failure(written.diagnostic);
        auto summary = Json::parse(written.state, nullptr, false);
        if (!summary.is_object() || !summary["refreshed"].is_number_unsigned())
            return failure("Invalid Dreaming index receipt");
        if (summary["refreshed"] == 0)
            return {Status::ok, transfer::move(written).state};
    }
}
}
