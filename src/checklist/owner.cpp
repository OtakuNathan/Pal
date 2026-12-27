#include "owner.hpp"
#include "pal_native/text_trim.hpp"
#include <algorithm>
#include <span>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native passive checklist owner must compile without exceptions
#endif

namespace pal::native_v1::checklist {
namespace p = persistence;
std::string_view spelling(Status status) noexcept {
    switch (status) {
    case Status::pending:
        return "pending";
    case Status::in_progress:
        return "in_progress";
    case Status::completed:
        return "completed";
    }
    std::terminate();
}
namespace {
std::optional<Status> status(std::string input) {
    if (input.empty())
        return Status::pending;
    auto value = text::strip(transfer::move(input));
    if (value == "pending")
        return Status::pending;
    if (value == "in_progress")
        return Status::in_progress;
    if (value == "completed")
        return Status::completed;
    return {};
}
std::size_t completed(std::span<Item const> items) noexcept {
    return static_cast<std::size_t>(std::ranges::count(items, Status::completed, &Item::status));
}
}
template <bool OwnerAffine>
Outcome<Prepared> BasicOwner<OwnerAffine>::prepare(std::vector<ProposedItem> plan) {
    if (plan.empty())
        return Failure{Code::empty_plan};
    if (plan.size() > 64)
        return Failure{Code::too_many};
    std::vector<Item> items;
    items.reserve(plan.size());
    for (std::size_t i = 0; i < plan.size(); ++i) {
        auto step = text::strip(std::exchange(plan[i].step, {}));
        if (step.empty() || !p::valid_utf8(step))
            return Failure{Code::invalid_step, i};
        auto chars = std::count_if(step.begin(), step.end(),
                                   [](unsigned char ch) { return (ch & 0xc0) != 0x80; });
        if (chars > 1000)
            return Failure{Code::step_too_long, i};
        if (std::ranges::find(items, step, &Item::step) != items.end())
            return Failure{Code::duplicate, i};
        auto value = status(std::exchange(plan[i].status, {}));
        if (!value)
            return Failure{Code::invalid_status, i};
        items.push_back({transfer::move(step), *value});
    }
    return Prepared(transfer::move(items));
}
template <bool OwnerAffine>
Snapshot BasicOwner<OwnerAffine>::render(std::vector<Item> items, bool active) {
    auto done = completed(items);
    std::string markdown =
        "Checklist progress " + std::to_string(done) + "/" + std::to_string(items.size());
    for (auto item = items.begin(); item != items.end(); ++item) {
        markdown += item->status == Status::completed ? "\n✅ " : "\n⬜ ";
        markdown += item->step;
    }
    return {transfer::move(items), done, transfer::move(markdown), active};
}
template <bool OwnerAffine>
Outcome<Snapshot> BasicOwner<OwnerAffine>::replace(std::vector<ProposedItem> plan) {
    if (!on_owner())
        return Failure{Code::wrong_owner};
    auto result = prepare(transfer::move(plan));
    if (auto* failure = std::get_if<Failure>(&result))
        return *failure;
    auto items = std::get<Prepared>(transfer::move(result)).items_;
    auto snapshot = render(items, completed(items) != items.size());
    if (snapshot.active)
        active_.emplace(transfer::move(items));
    else
        active_.reset();
    return snapshot;
}
template <bool OwnerAffine> Outcome<Marked> BasicOwner<OwnerAffine>::mark(std::string input) {
    if (!on_owner())
        return Failure{Code::wrong_owner};
    if (!active_)
        return Marked{};
    auto step = text::strip(transfer::move(input));
    if (!p::valid_utf8(step))
        return Failure{Code::invalid_step};
    auto candidate = *active_;
    auto found = std::ranges::find(candidate, step, &Item::step);
    bool present = found != candidate.end(),
         changed = present && found->status != Status::completed;
    if (present)
        found->status = Status::completed;
    bool cleared = present && completed(candidate) == candidate.size();
    auto index = static_cast<std::size_t>(found - candidate.begin());
    auto snapshot = render(transfer::move(candidate), !cleared);
    if (cleared)
        active_.reset();
    else if (changed)
        (*active_)[index].status = Status::completed;
    return Marked{changed, present, cleared, transfer::move(snapshot)};
}
template <bool OwnerAffine> Outcome<std::optional<Snapshot>> BasicOwner<OwnerAffine>::show() const {
    if (!on_owner())
        return Failure{Code::wrong_owner};
    return !active_ ? std::optional<Snapshot>{} : std::optional<Snapshot>{render(*active_, true)};
}
template <bool OwnerAffine> Outcome<bool> BasicOwner<OwnerAffine>::clear() {
    if (!on_owner())
        return Failure{Code::wrong_owner};
    bool changed = active_.has_value();
    active_.reset();
    return changed;
}
template <bool OwnerAffine>
Outcome<p::ModuleContribution> BasicOwner<OwnerAffine>::capture() const {
    if (!on_owner())
        return Failure{Code::wrong_owner};
    auto plan = active_ ? p::Json::array() : p::Json(nullptr);
    if (active_)
        for (auto item = active_->begin(); item != active_->end(); ++item)
            plan.push_back({{"step", item->step}, {"status", spelling(item->status)}});
    auto packed = p::encode_value(p::Json{{"plan", transfer::move(plan)}});
    if (!packed.failure.ok())
        return Failure{Code::storage, 0, packed.failure};
    return p::ModuleContribution{"checklist", "1", {transfer::move(packed).value}};
}
template <bool OwnerAffine>
Outcome<Prepared> BasicOwner<OwnerAffine>::prepare_restore(p::ModuleContribution input) {
    if (input.module_id != "checklist" || input.schema_version != "1")
        return Failure{Code::schema};
    auto decoded = p::decode_value(transfer::move(input).payload.bytes);
    if (!decoded.failure.ok())
        return Failure{Code::storage, 0, decoded.failure};
    auto* value = &decoded.value;
    if (!value->is_object() || value->size() != 1 || !value->contains("plan"))
        return Failure{Code::invalid_payload};
    auto const* plan = &(*value)["plan"];
    if (plan->is_null())
        return Prepared({});
    if (!plan->is_array())
        return Failure{Code::invalid_payload};
    std::vector<ProposedItem> proposed;
    if (plan->size() > 64)
        return Failure{Code::too_many};
    proposed.reserve(plan->size());
    for (std::size_t i = 0; i < plan->size(); ++i) {
        auto const* item = &(*plan)[i];
        if (!item->is_object() || item->size() != 2 || !item->contains("step") ||
            !item->contains("status") || !(*item)["step"].is_string() ||
            !(*item)["status"].is_string())
            return Failure{Code::invalid_payload, i};
        proposed.push_back(
            {(*item)["step"].get<std::string>(), (*item)["status"].get<std::string>()});
    }
    return prepare(transfer::move(proposed));
}
template <bool OwnerAffine> Outcome<bool> BasicOwner<OwnerAffine>::install(Prepared value) {
    if (!on_owner())
        return Failure{Code::wrong_owner};
    if (!value.valid_)
        return Failure{Code::stale_prepared};
    if (completed(value.items_) == value.items_.size())
        active_.reset();
    else
        active_.emplace(transfer::move(value).items_);
    return true;
}
template class BasicOwner<true>;
template class BasicOwner<false>;
}
