#pragma once
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include "dreaming_output.hpp"
#include <set>
#include "../history/dreaming_batch.hpp"
#include <nlohmann/json.hpp>
#include <vector>
#include <utility>

namespace pal::native_v1::dreaming::batch {
// One plan owns the ordered identities of one level and at most one
// normalized batch. Source documents and provider text never survive resume.
class Plan final {
    using J = nlohmann::json;
    struct Range {
        std::size_t first, last;
    };
    struct Group {
        std::string id, kind;
        std::vector<std::string> refs;
    };
    std::optional<std::vector<Group>> groups_;
    std::optional<Candidates> candidates_;
    std::vector<Range> retry_;
    std::size_t limit_{}, next_{}, item_{};
    Range batch_{};
    State phase_ = State::Ready;
    bool oversized_{};
    unsigned corrections_{};
    std::uint64_t ticket_{};
    static Receipt invalid() {
        return {Status::invalid, "invalid or stale Dreaming receipt"};
    }
    Receipt issue(Event event, const char* op, Range range, const char* decision, bool progress,
                  std::string correction) {
        auto target = advance(phase_, event);
        if (!target)
            return {Status::unavailable, "Dreaming batch transition refused"};
        J step{{"ticket", ticket_ + 1}, {"op", op},
               {"begin", range.first},  {"end", range.last},
               {"decision", decision},  {"progress", progress}};
        bool review = *target == State::ReviewBudget || *target == State::Review;
        bool submit = *target == State::Merge || *target == State::Review;
        if (review || submit || *target == State::Probe || *target == State::Budget) {
            if (!groups_ || range.first >= range.last || range.last > groups_->size())
                return invalid();
            wire_json::put(&step, "request",
                           {{"kind", (*groups_)[range.first].kind},
                            {"review", review},
                            {"submit", submit},
                            {"correction", transfer::move(correction)}});
        }
        if (review) {
            if (!candidates_ || item_ < batch_.first || item_ - batch_.first >= candidates_->size())
                return invalid();
            wire_json::put(&step, "candidate", (*candidates_)[item_ - batch_.first]);
        }
        phase_ = *target;
        ++ticket_;
        return {Status::ok, step.dump()};
    }
    Receipt commit(Event event, Range range, J record, std::string keep) {
        if (advance(phase_, event) != State::Commit)
            return {Status::unavailable, "Dreaming disposition refused"};
        if (!groups_ || range.first >= range.last || range.last > groups_->size())
            return invalid();
        if (keep.empty() && (!candidates_ || range.last != range.first + 1 ||
                             range.first - batch_.first >= candidates_->size()))
            return invalid();
        phase_ = State::Commit;
        J step{{"ticket", ++ticket_},
               {"op", "commit"},
               {"begin", range.first},
               {"end", range.last},
               {"progress", false}};
        wire_json::put(&step, "record", transfer::move(record));
        auto results = J::array();
        for (auto i = range.first; i < range.last; ++i) {
            auto* group = &(*groups_)[i];
            if (keep.empty())
                results.push_back(std::exchange((*candidates_)[i - batch_.first], {}));
            else
                results.push_back(keep_result(group->id, std::exchange(group->refs, {}), keep));
        }
        wire_json::put(&step, "results", transfer::move(results));
        return {Status::ok, step.dump()};
    }
    Range one() const {
        return {item_, item_ + 1};
    }
    Receipt inspect(Event event) {
        auto offset = item_ - batch_.first;
        if (!candidates_ || offset >= candidates_->size() ||
            advance(phase_, event) != State::Inspect)
            return invalid();
        phase_ = State::Inspect;
        corrections_ = 0;
        if ((*candidates_)[offset].at("merges").empty())
            return commit(Event::Unchanged, one(), {{"no_changes", true}}, {});
        return issue(Event::Candidate, "review_budget", one(), "", false, {});
    }
    Receipt correct(std::string detail) {
        bool review = phase_ == State::Review;
        if (++corrections_ < 3)
            return issue(Event::Correct, review ? "review" : "merge", review ? one() : batch_,
                         "correct", false, transfer::move(detail));
        return issue(Event::Invalid, "failed", {}, review ? "review" : "output", false, {});
    }
    Receipt generated(J value) {
        if (!value["text"].is_string())
            return invalid();
        // nlohmann accepts a BOM and treats a raw NUL as end of input.
        // The model contract requires one complete JSON document.
        auto const* raw = value["text"].get_ptr<const std::string*>();
        auto response = raw->starts_with("\xEF\xBB\xBF") || raw->find('\0') != raw->npos
                            ? J(nullptr)
                            : J::parse(*raw, nullptr, false);
        if (phase_ == State::Review) {
            auto result = approval(&response);
            if (!result)
                return correct("expected only approved (boolean) and issues (array of strings)");
            if (*result)
                return commit(Event::Approved, one(), transfer::move(response), {});
            return commit(Event::Rejected, one(), transfer::move(response),
                          "Independent review did not confirm a faithful duplicate merge");
        }
        auto clusters = std::exchange(value["clusters"], {});
        if (!clusters.is_array() || clusters.size() != batch_.last - batch_.first)
            return invalid();
        for (std::size_t i = 0; i < clusters.size(); ++i) {
            auto index = batch_.first + i;
            auto const* group = &(*groups_)[index];
            auto* cluster = &clusters[i];
            if (!cluster->is_object() || (*cluster)["cluster_id"] != group->id ||
                (*cluster)["kind"] != group->kind)
                return invalid();
            auto* members = &(*cluster)["members"];
            if (!members->is_array() || members->size() != group->refs.size())
                return invalid();
            for (std::size_t j = 0; j < members->size(); ++j)
                if (!(*members)[j].is_object() || (*members)[j]["document_id"] != group->refs[j])
                    return invalid();
        }
        auto output = decode(transfer::move(clusters), transfer::move(response));
        if (auto* failure = std::get_if<Receipt>(&output)) {
            if (failure->status == Status::invalid)
                return correct(std::exchange(failure->text, {}));
            return std::get<Receipt>(transfer::move(output));
        }
        candidates_.emplace(std::get<Candidates>(transfer::move(output)));
        return inspect(Event::Parsed);
    }
    Receipt pack(bool progress) {
        next_ = batch_.last;
        if (next_ < groups_->size() && batch_.last - batch_.first < limit_ &&
            (*groups_)[next_].kind == (*groups_)[batch_.first].kind)
            return issue(Event::Extend, "probe", {batch_.first, next_ + 1}, "", progress, {});
        return issue(Event::Measure, "budget", batch_, "", progress, {});
    }
    Receipt select(bool progress) {
        corrections_ = 0;
        if (!retry_.empty()) {
            batch_.first = retry_.back().first;
            batch_.last = retry_.back().last;
            retry_.pop_back();
            return issue(Event::Measure, "budget", batch_, "", progress, {});
        }
        if (next_ == groups_->size())
            return issue(Event::Finish, "done", {}, "", progress, {});
        batch_.first = next_;
        batch_.last = next_ + 1;
        return pack(progress);
    }
    Receipt replan(Event event, bool progress) {
        auto target = advance(phase_, event);
        if (target != State::Ready)
            return {Status::unavailable, "Dreaming batch handoff refused"};
        phase_ = *target;
        candidates_.reset();
        return select(progress);
    }

  public:
    Receipt resume(std::string wire) noexcept {
        auto value = J::parse(wire, nullptr, false);
        if (!value.is_object() || !value["ticket"].is_number_unsigned() ||
            value["ticket"] != ticket_ || !value["event"].is_string())
            return invalid();
        auto event = value["event"].get<std::string>();
        switch (phase_) {
        case State::Ready: {
            if (ticket_ || event != "start" || !value["limit"].is_number_unsigned() ||
                value["limit"] == 0 || value["limit"] > 3 || !value["groups"].is_array())
                return invalid();
            std::vector<Group> groups;
            std::set<std::string> unique;
            for (auto group_it = (value["groups"]).begin(); group_it != (value["groups"]).end();
                 ++group_it) {
                auto* group = &*group_it;
                if (!group->is_object() || !(*group)["cluster_id"].is_string() ||
                    (*group)["cluster_id"] == "")
                    return invalid();
                auto const* kind = &(*group)["kind"];
                if (*kind != "fact" && *kind != "case")
                    return invalid();
                auto id = (*group)["cluster_id"].get<std::string>();
                if (!unique.emplace(id).second)
                    return invalid();
                auto* refs = &(*group)["refs"];
                if (!string_list(refs) || refs->empty())
                    return invalid();
                std::set<std::string> seen;
                for (auto ref = (*refs).cbegin(); ref != (*refs).cend(); ++ref)
                    if (*ref == "" || !seen.insert(ref->get<std::string>()).second)
                        return invalid();
                groups.push_back({transfer::move(id), kind->get<std::string>(),
                                  refs->get<std::vector<std::string>>()});
            }
            groups_.emplace(transfer::move(groups));
            limit_ = value["limit"].get<std::size_t>();
            return select(false);
        }
        case State::Probe:
            if (event == "full")
                return issue(Event::Measure, "budget", batch_, "", false, {});
            if (event != "fits")
                return invalid();
            ++batch_.last;
            return pack(false);
        case State::Budget:
            if (event != "fits" && event != "full")
                return invalid();
            item_ = batch_.first;
            oversized_ = event == "full";
            if (event == "full") {
                item_ = batch_.last - 1;
                return commit(Event::Oversized, batch_, {{"oversized", true}},
                              "Complete group exceeds request budget");
            }
            return issue(Event::Submit, "merge", batch_, "", false, {});
        case State::ReviewBudget:
            if (event == "full")
                return commit(Event::Oversized, one(), {{"oversized", true}},
                              "Complete transformation exceeds review budget");
            if (event == "fits")
                return issue(Event::Submit, "review", one(), "", false, {});
            return invalid();
        case State::Merge:
        case State::Review: {
            bool review = phase_ == State::Review;
            if (event == "generated")
                return generated(transfer::move(value));
            if (event == "capacity") {
                if (!value["detail"].is_string())
                    return invalid();
                if (review || batch_.last - batch_.first == 1) {
                    auto detail = value["detail"].get<std::string>();
                    return commit(
                        Event::Exhausted, one(), nullptr,
                        review ? "Review capacity limit (" + detail +
                                     "); unreviewed merge discarded and originals retained"
                               : "Merge capacity limit (" + detail +
                                     "); originals retained without a completed duplicate check");
                }
                auto mid = batch_.first + (batch_.last - batch_.first) / 2;
                retry_.push_back({mid, batch_.last});
                retry_.push_back({batch_.first, mid});
                return replan(Event::Split, false);
            }
            return invalid();
        }
        case State::Commit:
            if (event != "settled")
                return invalid();
            if (++item_ < batch_.last)
                return inspect(Event::NextItem);
            return replan(Event::NextBatch, !oversized_);
        default:
            return invalid();
        }
    }
};
inline PlanOwner make_plan() noexcept {
    return storage::try_opaque<Plan>();
}
}
