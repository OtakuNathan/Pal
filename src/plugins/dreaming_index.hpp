#pragma once
#include "dreaming_image.hpp"
#include "../bootstrap/offline_embedding.hpp"
namespace pal::native_v1::dreaming::index {
using Json = nlohmann::json;
namespace b = bootstrap;
namespace o = memory::ollama;
namespace oe = b::offline_embedding;
inline Receipt failure(std::string message) noexcept {
    return {Status::unavailable, std::move(message)};
}
inline std::unique_ptr<oe::Image> load(Json const& request,
                                       b::ReviewEmbeddingConfiguration settings = {}) noexcept {
    if (!request.contains("root") || !request["root"].is_string() ||
        !request.contains("generation") || !request["generation"].is_string())
        return {};
    auto root = request["root"].get<std::string>();
    if (root.empty() || root.front() != '/' || root.find('\0') != std::string::npos)
        return {};
    Dl_info here{};
    if (!dladdr(reinterpret_cast<void const*>(&load), &here) || !here.dli_fname)
        return {};
    auto path = std::filesystem::path(here.dli_fname).parent_path() / "sqlite_vec_l3.so";
    return oe::Image::load(path.string(),
                           {std::move(root), "sqlite_vec_l3",
                            request["generation"].get<std::string>(), std::move(settings)});
}
inline b::ArchiveTokenizer tokenizer(Json input) {
    using J = Json;
    return [terms = std::move(input["terms"])](std::string encoded) {
        auto texts = J::parse(encoded, nullptr, false);
        if (!texts.is_array())
            return std::string{};
        auto result = J::array();
        for (auto& text : texts) {
            if (!text.is_string())
                return std::string{};
            auto found = terms.find(text.get<std::string>());
            if (found == terms.end())
                return std::string{};
            result.push_back(*found);
        }
        return result.dump();
    };
}
inline Receipt audit(Action action, Json request,
                     b::ReviewEmbeddingConfiguration settings = {}) noexcept {
    auto image = load(request, std::move(settings));
    if (!image)
        return failure("Dreaming SQLite image unavailable");
    b::CandidateAudit check{b::PrivateCheck::read, {}, {}};
    if (action != Action::snapshot) {
        if (!request["expected"].is_array())
            return {Status::invalid, "Missing candidate coverage"};
        for (auto& item : request["expected"]) {
            if (!item.is_string())
                return {Status::invalid, "Invalid candidate identity"};
            check.expected.push_back(item.get<std::string>());
        }
        check.operation =
            action == Action::verify ? b::PrivateCheck::verify : b::PrivateCheck::queue_missing;
        if (action == Action::verify) {
            if (!request["terms"].is_object())
                return {Status::invalid, "Missing candidate terms"};
            check.tokenize = tokenizer(std::move(request));
        }
    }
    auto result = image->private_check(std::move(check));
    if (!result.accepted)
        return failure(std::move(result.diagnostic));
    return {Status::ok, std::move(result.documents)};
}
inline Receipt execute(Action action, Json request) noexcept {
    if (action == Action::snapshot)
        return audit(action, std::move(request));
    auto& cfg = request["embedding"];
    if (!request["root"].is_string() || !request["generation"].is_string() || !cfg.is_array() ||
        cfg.size() != 9 || !cfg[0].is_string() || !cfg[1].is_string() || !cfg[2].is_string() ||
        !cfg[3].is_string() || !cfg[4].is_string() || !cfg[5].is_array() || !cfg[6].is_number() ||
        !cfg[7].is_number() || !cfg[8].is_number())
        return {Status::invalid, "Invalid Dreaming embedding configuration"};
    for (auto& url : cfg[5])
        if (!url.is_string())
            return {Status::invalid, "Invalid Dreaming embedding endpoint"};
    b::ReviewEmbeddingConfiguration settings{
        cfg[0].get<std::string>(), cfg[1].get<std::string>(),
        cfg[2].get<std::string>(), cfg[3].get<std::string>(),
        cfg[4].get<std::string>(), cfg[5].get<std::vector<std::string>>(),
        cfg[6].get<double>(),      cfg[7].get<double>(),
        cfg[8].get<double>()};
    if (action != Action::index)
        return audit(action, std::move(request), std::move(settings));
    auto plan = b::ollama_query::plan_for(settings);
    auto* routes = std::get_if<o::Routes>(&plan);
    if (!routes || routes->targets.empty())
        return failure("Dreaming embedding route unavailable");
    auto image = load(request, std::move(settings));
    if (!image)
        return failure("Dreaming SQLite image unavailable");
    if (request.value("bind", Json(false)) == true) {
        auto bound = image->private_check({b::PrivateCheck::bind_space, {}, {}});
        if (!bound.accepted)
            return failure(std::move(bound.diagnostic));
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
        for (auto& row : batch->rows)
            inputs.push_back(std::move(row.text));
        auto response = oe::drive([&](o::PoolAccess pool, std::unique_ptr<oe::Receiver> reply) {
            o::submit(std::move(pool), std::move(*routes), std::move(inputs), {}, batch->dimension,
                      std::move(reply));
        });
        if (!response.routes || !response.result)
            return failure("Dreaming embedding transport receipt unavailable");
        *routes = std::move(*response.routes);
        auto* vectors = std::get_if<b::RefreshVectors>(&*response.result);
        auto error = b::ollama_query::reason(*response.result);
        if (!vectors && error.empty())
            return failure("Unexpected Dreaming embedding receipt");
        auto written = image->private_publish(std::move(*batch),
                                              vectors ? std::move(*vectors) : b::RefreshVectors{},
                                              std::move(error));
        if (written.code != memory::index_refresh::Code::completed)
            return failure(written.diagnostic);
        auto summary = Json::parse(written.state, nullptr, false);
        if (!summary.is_object() || !summary["refreshed"].is_number_unsigned())
            return failure("Invalid Dreaming index receipt");
        if (summary["refreshed"] == 0)
            return {Status::ok, std::move(written.state)};
    }
}
}
