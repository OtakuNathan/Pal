#include "owner.hpp"
#include "pal_native/text_trim.hpp"
#include <algorithm>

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
std::optional<Status> status(std::string value) {
    if (value.empty())
        return Status::pending;
    value = text::strip(std::move(value));
    if (value == "pending")
        return Status::pending;
    if (value == "in_progress")
        return Status::in_progress;
    if (value == "completed")
        return Status::completed;
    return {};
}
std::size_t completed(std::vector<Item> const& items) noexcept {
    return std::count_if(items.begin(), items.end(),
                         [](auto const& item) { return item.status == Status::completed; });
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
        auto step = text::strip(std::move(plan[i].step));
        if (step.empty() || !p::valid_utf8(step))
            return Failure{Code::invalid_step, i};
        auto chars = std::count_if(step.begin(), step.end(),
                                   [](unsigned char ch) { return (ch & 0xc0) != 0x80; });
        if (chars > 1000)
            return Failure{Code::step_too_long, i};
        if (std::any_of(items.begin(), items.end(),
                        [&](auto const& item) { return item.step == step; }))
            return Failure{Code::duplicate, i};
        auto value = status(std::move(plan[i].status));
        if (!value)
            return Failure{Code::invalid_status, i};
        items.push_back({std::move(step), *value});
    }
    return Prepared(std::move(items));
}
template <bool OwnerAffine>
Snapshot BasicOwner<OwnerAffine>::render(std::vector<Item> items, bool active) {
    auto done = completed(items);
    std::string markdown =
        "Checklist progress " + std::to_string(done) + "/" + std::to_string(items.size());
    for (auto const& item : items) {
        markdown += item.status == Status::completed ? "\n✅ " : "\n⬜ ";
        markdown += item.step;
    }
    return {std::move(items), done, std::move(markdown), active};
}
template <bool OwnerAffine>
Outcome<Snapshot> BasicOwner<OwnerAffine>::replace(std::vector<ProposedItem> plan) {
    if (!on_owner())
        return Failure{Code::wrong_owner};
    auto result = prepare(std::move(plan));
    if (auto* failure = std::get_if<Failure>(&result))
        return *failure;
    auto items = std::move(std::get<Prepared>(result).items_);
    auto snapshot = render(items, completed(items) != items.size());
    if (snapshot.active)
        active_ = std::move(items);
    else
        active_.clear();
    return snapshot;
}
template <bool OwnerAffine> Outcome<Marked> BasicOwner<OwnerAffine>::mark(std::string step) {
    if (!on_owner())
        return Failure{Code::wrong_owner};
    if (active_.empty())
        return Marked{};
    step = text::strip(std::move(step));
    if (!p::valid_utf8(step))
        return Failure{Code::invalid_step};
    auto candidate = active_;
    auto found = std::find_if(candidate.begin(), candidate.end(),
                              [&](auto const& item) { return item.step == step; });
    bool present = found != candidate.end(),
         changed = present && found->status != Status::completed;
    if (present)
        found->status = Status::completed;
    bool cleared = present && completed(candidate) == candidate.size();
    auto snapshot = render(candidate, !cleared);
    if (cleared)
        active_.clear();
    else if (changed)
        active_ = std::move(candidate);
    return Marked{changed, present, cleared, std::move(snapshot)};
}
template <bool OwnerAffine> Outcome<std::optional<Snapshot>> BasicOwner<OwnerAffine>::show() const {
    if (!on_owner())
        return Failure{Code::wrong_owner};
    return active_.empty() ? std::optional<Snapshot>{}
                           : std::optional<Snapshot>{render(active_, true)};
}
template <bool OwnerAffine> Outcome<bool> BasicOwner<OwnerAffine>::clear() {
    if (!on_owner())
        return Failure{Code::wrong_owner};
    bool changed = !active_.empty();
    active_.clear();
    return changed;
}
template <bool OwnerAffine>
Outcome<p::ModuleContribution> BasicOwner<OwnerAffine>::capture() const {
    if (!on_owner())
        return Failure{Code::wrong_owner};
    p::Json plan = nullptr;
    if (!active_.empty()) {
        plan = p::Json::array();
        for (auto const& item : active_)
            plan.push_back({{"step", item.step}, {"status", spelling(item.status)}});
    }
    auto packed = p::encode_value(p::Json{{"plan", std::move(plan)}});
    if (!packed.failure.ok())
        return Failure{Code::storage, 0, packed.failure};
    return p::ModuleContribution{"checklist", "1", {std::move(packed.value)}};
}
template <bool OwnerAffine>
Outcome<Prepared> BasicOwner<OwnerAffine>::prepare_restore(p::ModuleContribution input) {
    if (input.module_id != "checklist" || input.schema_version != "1")
        return Failure{Code::schema};
    auto decoded = p::decode_value(std::move(input.payload.bytes));
    if (!decoded.failure.ok())
        return Failure{Code::storage, 0, decoded.failure};
    auto& value = decoded.value;
    if (!value.is_object() || value.size() != 1 || !value.contains("plan"))
        return Failure{Code::invalid_payload};
    auto const& plan = value["plan"];
    if (plan.is_null())
        return Prepared({});
    if (!plan.is_array())
        return Failure{Code::invalid_payload};
    std::vector<ProposedItem> proposed;
    if (plan.size() > 64)
        return Failure{Code::too_many};
    proposed.reserve(plan.size());
    for (std::size_t i = 0; i < plan.size(); ++i) {
        auto const& item = plan[i];
        if (!item.is_object() || item.size() != 2 || !item.contains("step") ||
            !item.contains("status") || !item["step"].is_string() || !item["status"].is_string())
            return Failure{Code::invalid_payload, i};
        proposed.push_back({item["step"].get<std::string>(), item["status"].get<std::string>()});
    }
    return prepare(std::move(proposed));
}
template <bool OwnerAffine> Outcome<bool> BasicOwner<OwnerAffine>::install(Prepared value) {
    if (!on_owner())
        return Failure{Code::wrong_owner};
    if (!value.valid_)
        return Failure{Code::stale_prepared};
    if (completed(value.items_) == value.items_.size())
        active_.clear();
    else
        active_ = std::move(value.items_);
    return true;
}
template class BasicOwner<true>;
template class BasicOwner<false>;
}
