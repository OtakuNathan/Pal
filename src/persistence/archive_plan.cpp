#include <utility>
#include "pal_native/drain.hpp"
#include "pal_native/archive_plan.hpp"
#include "format.hpp"
#include <algorithm>
#include <set>
#include <string_view>
#if defined(PAL_NATIVE_REQUIRE_MANIFEST_NOEXCEPT) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Archive classification must compile without exceptions
#endif

namespace pal::native_v1::persistence::archive {
AdmissionReceipt admit(AdmissionQuery query) noexcept {
    if (!query.kind || (*query.kind != "compact" && *query.kind != "reset") || !query.state ||
        (*query.state != "prepared" && *query.state != "committed") || !query.operation ||
        !query.source || !query.timezone || !query.rows)
        return {AdmissionCode::invalid_batch, {}};
    auto name = sha256_text(*query.operation);
    if (!name.failure.ok())
        return {AdmissionCode::hash_unavailable, {}};
    if (query.filename != hex(name.value) + ".json")
        return {AdmissionCode::invalid_batch, {}};
    Batch batch{*query.kind == "compact" ? Kind::compact : Kind::reset,
                *query.state == "prepared" ? State::prepared : State::committed,
                std::exchange(*query.operation, {}),
                std::exchange(*query.source, {}),
                std::exchange(query.target, {}),
                {}};
    batch.message_ids.reserve(query.rows->size());
    for (auto row = (*query.rows).begin(); row != (*query.rows).end(); ++row) {
        if (!row->type || *row->type != "message" || !row->identity || !row->source ||
            *row->source != batch.source)
            return {AdmissionCode::invalid_record, {}};
        batch.message_ids.push_back(std::exchange(*row->identity, {}));
    }
    return {AdmissionCode::ok, transfer::move(batch)};
}

Receipt admit_and_plan(AuthenticatedQuery query) noexcept {
    Query admitted{std::exchange(query.incarnation, {}),
                   std::exchange(query.live, {}),
                   std::exchange(query.compact_ids, {}),
                   {}};
    admitted.batches.reserve(query.batches.size());
    for (auto candidate : transfer::Drain{transfer::move(query).batches}) {
        auto receipt = admit(transfer::move(candidate));
        if (receipt.code == AdmissionCode::invalid_batch)
            return {Code::invalid_batch, {}};
        if (receipt.code == AdmissionCode::invalid_record)
            return {Code::invalid_record, {}};
        if (receipt.code == AdmissionCode::hash_unavailable)
            return {Code::hash_unavailable, {}};
        if (receipt.code != AdmissionCode::ok || !receipt.batch)
            return {Code::invalid, {}};
        admitted.batches.push_back(*transfer::move(receipt).batch);
    }
    return plan(transfer::move(admitted));
}

Receipt plan(Query query) noexcept {
    // Local views borrow only the owning Query for this synchronous call;
    // nothing is retained in the detached receipt.
    using KeyView = std::pair<std::string_view, std::string_view>;
    std::set<KeyView> live, covered;
    for (auto key = query.live.cbegin(); key != query.live.cend(); ++key)
        live.emplace(key->first, key->second);
    std::set<std::string_view> compact(query.compact_ids.begin(), query.compact_ids.end());
    Receipt receipt;
    receipt.decisions.reserve(query.batches.size());
    std::vector<std::size_t> prepared;
    prepared.reserve(query.batches.size());
    for (std::size_t i = 0; i != query.batches.size(); ++i) {
        auto const* batch = &query.batches[i];
        if ((batch->kind != Kind::compact && batch->kind != Kind::reset) ||
            (batch->state != State::prepared && batch->state != State::committed))
            return {Code::invalid, {}};
        bool committed =
            batch->state == State::committed ||
            (batch->kind == Kind::compact && batch->source == query.incarnation &&
             compact.contains(batch->operation_id)) ||
            (batch->kind == Kind::reset && batch->target && *batch->target == query.incarnation);
        if (!committed) {
            prepared.push_back(i);
            continue;
        }
        bool overlap = false;
        for (std::string_view id : batch->message_ids) {
            KeyView key{batch->source, id};
            overlap |= live.contains(key);
            covered.insert(key);
        }
        receipt.decisions.push_back({i, overlap ? Disposition::overlap : Disposition::publish});
    }
    // Preserve stable committed-first order and the original full committed
    // coverage set. Effects still consume the decisions in that order.
    for (auto i : prepared) {
        auto const* batch = &query.batches[i];
        bool source_live =
            batch->source == query.incarnation &&
            std::all_of(batch->message_ids.begin(), batch->message_ids.end(),
                        [source = std::string_view(batch->source), keys = &live](
                            std::string_view id) { return keys->contains({source, id}); });
        bool batch_covered =
            std::all_of(batch->message_ids.begin(), batch->message_ids.end(),
                        [source = std::string_view(batch->source), keys = &covered](
                            std::string_view id) { return keys->contains({source, id}); });
        receipt.decisions.push_back({i, source_live || batch_covered
                                            ? Disposition::retire_covered
                                            : Disposition::verify_published});
    }
    return receipt;
}
}
