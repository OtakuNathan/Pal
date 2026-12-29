#pragma once
#include "../persistence/journal.hpp"
#include "../include/pal_native/thread_affinity.hpp"
#include "../include/pal_native/transfer.hpp"

namespace pal::native_v1::checklist {
// Passive progress record. These values provide no execution, proof of
// task completion, scheduling, or access authority.
enum class Status { pending, in_progress, completed };
enum class Code {
    wrong_owner,
    empty_plan,
    too_many,
    invalid_step,
    step_too_long,
    duplicate,
    invalid_status,
    invalid_payload,
    schema,
    storage,
    stale_prepared
};
struct Failure {
    Code code;
    std::size_t index{};
    persistence::Failure storage{};
};
struct ProposedItem {
    std::string step, status;
};
struct Item {
    std::string step;
    Status status;
};
struct Snapshot {
    std::vector<Item> plan;
    std::size_t done{};
    std::string markdown;
    bool active{};
};
struct Marked {
    bool changed{}, found{}, cleared{};
    std::optional<Snapshot> snapshot;
};
template <class T> using Outcome = std::variant<T, Failure>;
template <bool OwnerAffine> class BasicOwner;
class Prepared {
    template <bool> friend class BasicOwner;
    std::vector<Item> items_;
    bool valid_ = true;
    explicit Prepared(std::vector<Item> items) : items_(transfer::move(items)) {}

  public:
    Prepared(Prepared&& other) noexcept
        : items_(std::exchange(other.items_, {})), valid_(std::exchange(other.valid_, false)) {}
    Prepared& operator=(Prepared&&) = delete;
    Prepared(Prepared const&) = delete;
};
template <bool OwnerAffine> class BasicOwner final {
    ThreadAffinity owner_;
    // Disengaged means no active record. A completed plan is returned as detached
    // evidence, but is not retained in the owner.
    std::optional<std::vector<Item>> active_;
    [[nodiscard]] bool on_owner() const noexcept {
        return !OwnerAffine || owner_.here();
    }
    [[nodiscard]] static Snapshot render(std::vector<Item> items, bool active);
    [[nodiscard]] static Outcome<Prepared> prepare(std::vector<ProposedItem>);

  public:
    BasicOwner() = default;
    BasicOwner(BasicOwner const&) = delete;
    BasicOwner& operator=(BasicOwner const&) = delete;
    [[nodiscard]] Outcome<Snapshot> replace(std::vector<ProposedItem>);
    [[nodiscard]] Outcome<Marked> mark(std::string step);
    [[nodiscard]] Outcome<std::optional<Snapshot>> show() const;
    [[nodiscard]] Outcome<bool> clear();
    [[nodiscard]] Outcome<persistence::ModuleContribution> capture() const;
    [[nodiscard]] static Outcome<Prepared> prepare_restore(persistence::ModuleContribution);
    [[nodiscard]] Outcome<bool> install(Prepared);
};
using Owner = BasicOwner<true>;
// Only an explicitly serialized adapter may use this form. It must
// hold exclusive access across every call and keep the same interpreter.
using SerializedAdapterOwner = BasicOwner<false>;
[[nodiscard]] std::string_view spelling(Status) noexcept;
}
