#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "pal_native/memory_checkpoint_metadata.hpp"
#include "pal_native/text_trim.hpp"
#include "memory_checkpoint_value.hpp"
#include <array>
#include <algorithm>
#include <iterator>
#if defined(PAL_NATIVE_REQUIRE_MANIFEST_NOEXCEPT) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Resident metadata codec must compile without exceptions
#endif

namespace pal::native_v1::persistence::memory_metadata {
namespace {
constexpr std::array<std::string_view, 9> payload_fields{
    "l1_turns",         "l2_entries",    "l2_top_of_mind_refs", "l2_heat",
    "role_recall_refs", "context_epoch", "compaction_receipts", "background_handoff_ids",
    "history_root"};
constexpr std::array<std::string_view, 12> receipt_fields{"op_id",
                                                          "status",
                                                          "epoch_before",
                                                          "epoch_after",
                                                          "summary_source_id",
                                                          "source_stamp",
                                                          "successor_turn_id",
                                                          "successor_revision",
                                                          "removed_turn_ids",
                                                          "removed_result_refs",
                                                          "cleanup_status",
                                                          "created_at"};

Outcome<std::string> text_field(Json const* object, std::string_view field) {
    auto item = object->find(field);
    if (item == object->end() || item->is_null())
        return {};
    if (!item->is_string())
        return {{persistence::Code::invalid}};
    return {{}, item->get<std::string>()};
}
Outcome<std::uint64_t> integer_field(Json const* object, std::string_view field) {
    auto item = object->find(field);
    if (item == object->end() || !unsigned_number(&*item))
        return {{persistence::Code::invalid}};
    return {{}, item->get<std::uint64_t>()};
}
Outcome<std::vector<std::string>> strings(Json const* value, bool nonempty) {
    if (!value->is_array())
        return {{persistence::Code::invalid}};
    std::vector<std::string> result;
    result.reserve(value->size());
    for (auto item = (*value).cbegin(); item != (*value).cend(); ++item) {
        if (!item->is_string() || (nonempty && item->get_ref<std::string const&>().empty()))
            return {{persistence::Code::invalid}};
        result.push_back(item->get<std::string>());
    }
    return {{}, transfer::move(result)};
}
Receipt refuse(Code code, std::string_view field) {
    Receipt out;
    out.code = code;
    out.field.assign(field);
    return out;
}
Receipt refuse(Code code) {
    return refuse(code, {});
}
// The resident has no L2 owner. Historical projection bytes are checked
// for structural integrity but never become L2/HeatState runtime objects.
enum class RetiredIssue { none, entries, top, heat, roles };
RetiredIssue retired_projection_issue(Json const* value) {
    std::set<std::string, std::less<>> entries, top_seen;
    auto l2 = value->find("l2_entries");
    if (l2 != value->end() && !l2->is_null()) {
        if (!l2->is_array())
            return RetiredIssue::entries;
        for (auto row = (*l2).cbegin(); row != (*l2).cend(); ++row) {
            if (!row->is_object())
                return RetiredIssue::entries;
            auto id = text_field(&*row, "entry_id");
            if (!id.failure.ok() || id.value.empty() ||
                !entries.insert(std::exchange(id.value, {})).second)
                return RetiredIssue::entries;
            auto payload = row->find("payload");
            if (payload != row->end() && !payload->is_null() && !payload->is_object())
                return RetiredIssue::entries;
        }
    }
    auto top = value->find("l2_top_of_mind_refs");
    if (top != value->end() && !top->is_null()) {
        if (!top->is_array())
            return RetiredIssue::top;
        for (auto ref = (*top).cbegin(); ref != (*top).cend(); ++ref) {
            if (!ref->is_string())
                return RetiredIssue::top;
            auto id = ref->get<std::string>();
            if (!entries.contains(id) || !top_seen.insert(transfer::move(id)).second)
                return RetiredIssue::top;
        }
    }
    auto heat = value->find("l2_heat");
    if (heat != value->end() && !heat->is_null()) {
        if (!heat->is_object())
            return RetiredIssue::heat;
        for (auto it = heat->begin(); it != heat->end(); ++it) {
            auto const* row = &it.value();
            if (!row->is_object() || !entries.contains(it.key()))
                return RetiredIssue::heat;
            auto key = text_field(row, "key");
            if (!key.failure.ok() || (!key.value.empty() && key.value != it.key()))
                return RetiredIssue::heat;
            auto level = text_field(row, "heat_level");
            if (!level.failure.ok() ||
                (level.value != "DORMANT" && level.value != "HOT" && level.value != "GHOST"))
                return RetiredIssue::heat;
            for (auto field : {"hot_ttl", "ghost_ttl", "renewal_count"}) {
                auto ttl = row->find(field);
                if (ttl != row->end() && !ttl->is_null() && !ttl->is_number_integer())
                    return RetiredIssue::heat;
            }
        }
    }
    auto roles = value->find("role_recall_refs");
    if (roles != value->end()) {
        if (!roles->is_object())
            return RetiredIssue::roles;
        for (auto it = roles->begin(); it != roles->end(); ++it) {
            if (it.key().empty() || !it.value().is_string())
                return RetiredIssue::roles;
            std::string_view ref = it.value().get_ref<std::string const&>();
            if (!ref.starts_with("fact:") && !ref.starts_with("case:"))
                return RetiredIssue::roles;
        }
    }
    return {};
}
}

Receipt decode(Query query) noexcept {
    auto decoded = decode_value(std::exchange(query.bytes, {}));
    if (!decoded.failure.ok() || !decoded.value.is_object())
        return refuse(Code::invalid_wire);
    auto* value = &decoded.value;
    for (auto it = value->begin(); it != value->end(); ++it) {
        if (std::find(payload_fields.begin(), payload_fields.end(), it.key()) ==
            payload_fields.end())
            return refuse(Code::unknown_field);
    }
    if (query.projection == Projection::detached_retired &&
        (value->contains("l1_turns") || value->contains("history_root")))
        return refuse(Code::unknown_field);
    Receipt out;
    auto epoch = value->find("context_epoch");
    if (epoch != value->end() && !epoch->is_null()) {
        if (!unsigned_number(&*epoch))
            return refuse(Code::invalid_epoch);
        out.context_epoch = epoch->get<std::uint64_t>();
    }
    auto background = value->find("background_handoff_ids");
    if (background != value->end()) {
        auto ids = strings(&*background, true);
        if (!ids.failure.ok())
            return refuse(Code::invalid_background);
        out.background_ids.assign(std::make_move_iterator(ids.value.begin()),
                                  std::make_move_iterator(ids.value.end()));
    }
    if (query.projection != Projection::opaque)
        switch (retired_projection_issue(value)) {
        case RetiredIssue::none:
            break;
        case RetiredIssue::entries:
            return refuse(Code::invalid_legacy_projection, "l2_entries");
        case RetiredIssue::top:
            return refuse(Code::invalid_legacy_projection, "l2_top_of_mind_refs");
        case RetiredIssue::heat:
            return refuse(Code::invalid_legacy_projection, "l2_heat");
        case RetiredIssue::roles:
            return refuse(Code::invalid_legacy_projection, "role_recall_refs");
        }
    auto ledger = value->find("compaction_receipts");
    if (ledger == value->end() || ledger->is_null())
        return out;
    if (!ledger->is_object())
        return refuse(Code::invalid_receipts);
    out.receipts.reserve(ledger->size());
    for (auto it = ledger->begin(); it != ledger->end(); ++it) {
        auto* record = &it.value();
        if (!record->is_object())
            return refuse(Code::invalid_receipt);
        for (auto field = record->begin(); field != record->end(); ++field) {
            if (std::find(receipt_fields.begin(), receipt_fields.end(), field.key()) ==
                receipt_fields.end())
                return refuse(Code::unknown_field, "compaction_receipts");
        }
        CompactionRecord receipt;
        auto op_id = text_field(record, "op_id");
        auto status = text_field(record, "status");
        auto stamp = text_field(record, "source_stamp");
        if (!op_id.failure.ok() || !status.failure.ok() || !stamp.failure.ok())
            return refuse(Code::invalid_receipt);
        receipt.op_id.assign(text::strip(transfer::move(op_id).value));
        receipt.status.assign(text::strip(transfer::move(status).value));
        receipt.source_stamp.assign(text::strip(transfer::move(stamp).value));
        if (receipt.op_id.empty() || receipt.status.empty() || receipt.source_stamp.empty())
            return refuse(Code::invalid_receipt);
        if (receipt.op_id != it.key())
            return refuse(Code::identity_mismatch);
        auto integer = [record](std::string_view field, std::uint64_t* dst) {
            auto item = integer_field(record, field);
            if (!item.failure.ok())
                return false;
            *dst = item.value;
            return true;
        };
        auto optional_text = [record](std::string_view field, std::string* dst) {
            auto item = text_field(record, field);
            if (!item.failure.ok())
                return false;
            dst->assign(transfer::move(item).value);
            return true;
        };
        if (!integer("epoch_before", &receipt.epoch_before))
            return refuse(Code::invalid_field, "epoch_before");
        if (!integer("epoch_after", &receipt.epoch_after))
            return refuse(Code::invalid_field, "epoch_after");
        if (!integer("successor_revision", &receipt.successor_revision))
            return refuse(Code::invalid_field, "successor_revision");
        if (!optional_text("summary_source_id", &receipt.summary_source_id))
            return refuse(Code::invalid_field, "summary_source_id");
        if (!optional_text("successor_turn_id", &receipt.successor_turn_id))
            return refuse(Code::invalid_field, "successor_turn_id");
        if (!optional_text("created_at", &receipt.created_at))
            return refuse(Code::invalid_field, "created_at");
        if (!optional_text("cleanup_status", &receipt.cleanup_status))
            return refuse(Code::invalid_field, "cleanup_status");
        if (receipt.cleanup_status.empty())
            receipt.cleanup_status.assign("ok");
        if (receipt.cleanup_status != "ok" && receipt.cleanup_status != "pending")
            return refuse(Code::invalid_field, "cleanup_status");
        auto array = [record](std::string_view field, std::vector<std::string>* dst) {
            auto item = record->find(field);
            if (item == record->end())
                return false;
            auto parsed = strings(&*item, false);
            if (!parsed.failure.ok())
                return false;
            dst->assign(std::make_move_iterator(parsed.value.begin()),
                        std::make_move_iterator(parsed.value.end()));
            return true;
        };
        if (!array("removed_turn_ids", &receipt.removed_turn_ids))
            return refuse(Code::invalid_field, "removed_turn_ids");
        if (!array("removed_result_refs", &receipt.removed_result_refs))
            return refuse(Code::invalid_field, "removed_result_refs");
        out.receipts.push_back(transfer::move(receipt));
    }
    return out;
}
Receipt Owner::read() const noexcept {
    if (!thread_.here())
        return refuse(Code::wrong_owner);
    if (version_ != 1)
        return refuse(Code::invalid_field, "owner_version");
    return *state_;
}

namespace {
Code normalize_background(std::vector<std::string>* ids, bool permit_absent) {
    if (!permit_absent &&
        std::any_of(ids->begin(), ids->end(), [](std::string_view id) { return id.empty(); }))
        return Code::invalid_background;
    std::sort(ids->begin(), ids->end());
    ids->erase(std::unique(ids->begin(), ids->end()), ids->end());
    return Code::ok;
}
Code validate_receipts(std::span<const CompactionRecord> records) {
    std::set<std::string> ids;
    for (auto row = records.begin(); row != records.end(); ++row) {
        if (row->op_id.empty() || text::strip(row->op_id) != row->op_id || row->status.empty() ||
            text::strip(row->status) != row->status || row->source_stamp.empty() ||
            text::strip(row->source_stamp) != row->source_stamp)
            return Code::invalid_receipt;
        if (row->cleanup_status != "ok" && row->cleanup_status != "pending")
            return Code::invalid_field;
        if (!ids.insert(row->op_id).second)
            return Code::identity_mismatch;
    }
    return Code::ok;
}
}

Receipt Owner::replace(WriteQuery query) noexcept {
    if (!thread_.here())
        return refuse(Code::wrong_owner);
    if (version_ != 1)
        return refuse(Code::invalid_field, "owner_version");
    if (query.history_root)
        return refuse(Code::invalid_field, "history_root");
    if (auto status = normalize_background(&query.background_ids, false); status != Code::ok)
        return refuse(status);
    if (auto status = validate_receipts(query.receipts); status != Code::ok)
        return refuse(status, status == Code::invalid_field ? "cleanup_status" : "");
    state_.emplace(Receipt{Code::ok,
                           {},
                           query.context_epoch,
                           std::exchange(query.background_ids, {}),
                           transfer::move(query).receipts});
    return {};
}

CaptureReceipt Owner::capture(CaptureQuery query) const noexcept {
    if (!thread_.here())
        return {Code::wrong_owner};
    if (version_ != 1)
        return {Code::invalid_field, "owner_version"};
    return {Code::ok,
            {},
            WriteQuery{state_->context_epoch, state_->background_ids, state_->receipts,
                       transfer::move(query).history_root}};
}

Receipt Owner::restore(Query query) noexcept {
    if (!thread_.here())
        return refuse(Code::wrong_owner);
    if (version_ != 1)
        return refuse(Code::invalid_field, "owner_version");
    auto decoded = decode(transfer::move(query));
    if (decoded.code != Code::ok)
        return decoded;
    return replace({decoded.context_epoch, std::exchange(decoded.background_ids, {}),
                    std::exchange(decoded.receipts, {})});
}

Receipt Owner::apply(Mutation query) noexcept {
    if (!thread_.here())
        return refuse(Code::wrong_owner);
    if (version_ != 1)
        return refuse(Code::invalid_field, "owner_version");
    using Kind = MutationKind;
    auto* values = &query.values;
    bool records = query.kind == Kind::replace_receipts || query.kind == Kind::merge_receipts;
    bool background = query.kind == Kind::replace_background ||
                      query.kind == Kind::union_background ||
                      query.kind == Kind::subtract_background;
    if (values->history_root || (query.kind != Kind::epoch && values->context_epoch) ||
        (!records && !values->receipts.empty()) ||
        (!background && !values->background_ids.empty()) ||
        (query.kind != Kind::erase_receipt && !query.receipt_id.empty()))
        return refuse(Code::invalid_field, "mutation");
    if (records) {
        if (auto status = validate_receipts(values->receipts); status != Code::ok)
            return refuse(status, status == Code::invalid_field ? "cleanup_status" : "");
    }
    if (background) {
        if (auto status = normalize_background(&values->background_ids,
                                               query.kind == Kind::subtract_background);
            status != Code::ok)
            return refuse(status);
    }
    switch (query.kind) {
    case Kind::epoch:
        state_->context_epoch = values->context_epoch;
        break;
    case Kind::replace_receipts:
        state_.emplace(Receipt{Code::ok,
                               {},
                               state_->context_epoch,
                               std::exchange(state_->background_ids, {}),
                               transfer::move(query).values.receipts});
        break;
    case Kind::merge_receipts: {
        auto candidate = state_->receipts;
        for (auto row : transfer::Drain{transfer::move(query).values.receipts}) {
            auto found = std::ranges::find(candidate, row.op_id, &CompactionRecord::op_id);
            if (found == candidate.end())
                candidate.push_back(transfer::move(row));
            else {
                auto position = candidate.erase(found);
                candidate.insert(position, transfer::move(row));
            }
        }
        state_.emplace(Receipt{Code::ok,
                               {},
                               state_->context_epoch,
                               std::exchange(state_->background_ids, {}),
                               transfer::move(candidate)});
        break;
    }
    case Kind::erase_receipt: {
        auto found =
            std::ranges::find(state_->receipts, query.receipt_id, &CompactionRecord::op_id);
        if (found == state_->receipts.end())
            return refuse(Code::missing_receipt);
        state_->receipts.erase(found);
        break;
    }
    case Kind::replace_background:
        state_.emplace(Receipt{Code::ok,
                               {},
                               state_->context_epoch,
                               transfer::move(query).values.background_ids,
                               std::exchange(state_->receipts, {})});
        break;
    case Kind::union_background:
    case Kind::subtract_background: {
        std::vector<std::string> candidate;
        auto const* current = &state_->background_ids;
        auto const* incoming = &values->background_ids;
        if (query.kind == Kind::union_background)
            std::set_union(current->begin(), current->end(), incoming->begin(), incoming->end(),
                           std::back_inserter(candidate));
        else
            std::set_difference(current->begin(), current->end(), incoming->begin(),
                                incoming->end(), std::back_inserter(candidate));
        state_.emplace(Receipt{Code::ok,
                               {},
                               state_->context_epoch,
                               transfer::move(candidate),
                               std::exchange(state_->receipts, {})});
        break;
    }
    default:
        return refuse(Code::invalid_field, "mutation");
    }
    return {};
}

Encoded encode(WriteQuery query) noexcept {
    auto value = make_payload(transfer::move(query));
    auto packed = encode_snapshot(&value);
    if (!packed.failure.ok())
        return {packed.failure.code == persistence::Code::overflow ? EncodeCode::overflow
                                                                   : EncodeCode::invalid,
                {}};
    return {EncodeCode::ok, transfer::move(packed).value};
}

}
