#pragma once
#include "dreaming_image.hpp"
#include "../history/dreaming_batch.hpp"
#include <nlohmann/json.hpp>
#include <vector>
#include <utility>

namespace pal::native_v1::dreaming::batch {
inline std::optional<bool> approval(nlohmann::json review) {
  if(!review.is_object() || !review["approved"].is_boolean() || !review["issues"].is_array()) return {};
  for(auto const& issue : review["issues"])
    if(!issue.is_string()) return {};
  return review["approved"].get<bool>() && review["issues"].empty();
}

// One plan owns one level of the merge tree. Ranges refer to the ordered,
// immutable list of cache misses. Neither request bodies nor model outputs
// are retained across suspensions here.
class Plan final : public BatchPlan {
  using J = nlohmann::json;
  struct Range {
    std::size_t first, last;
  };
  std::vector<bool> facts_;
  std::vector<Range> retry_;
  std::size_t limit_{}, next_{}, item_{};
  Range batch_{};
  State phase_ = State::Ready;
  bool oversized_{};
  unsigned corrections_{};
  std::uint64_t ticket_{};
  static Receipt invalid() { return {Status::invalid, "invalid or stale Dreaming receipt"}; }
  Receipt issue(Event event, const char* op, Range range, const char* decision = "", bool progress = false, std::string correction = {}) {
    auto target = advance(phase_, event);
    if(!target) return {Status::unavailable, "Dreaming batch transition refused"};
    J step{{"ticket", ticket_ + 1}, {"op", op}, {"begin", range.first}, {"end", range.last}, {"decision", decision}, {"progress", progress}};
    bool review = *target == State::ReviewBudget || *target == State::Review;
    bool submit = *target == State::Merge || *target == State::Review;
    if(review || submit || *target == State::Probe || *target == State::Budget) {
      if(range.first >= range.last || range.last > facts_.size()) return invalid();
      step["request"] = {{"kind", facts_[range.first] ? "fact" : "case"}, {"review", review}, {"submit", submit}, {"correction", std::move(correction)}};
    }
    phase_ = *target;
    ++ticket_;
    return {Status::ok, step.dump()};
  }
  Receipt commit(Event event, Range range, J record, std::string keep = {}) {
    if(advance(phase_, event) != State::Commit) return {Status::unavailable, "Dreaming disposition refused"};
    phase_ = State::Commit;
    J step{{"ticket", ++ticket_}, {"op", "commit"}, {"begin", range.first}, {"end", range.last}, {"progress", false}};
    step["record"] = std::move(record);
    step["keep"] = std::move(keep);
    return {Status::ok, step.dump()};
  }
  Range one() const { return {item_, item_ + 1}; }
  Receipt pack(bool progress) {
    next_ = batch_.last;
    if(next_ < facts_.size() && batch_.last - batch_.first < limit_ && facts_[next_] == facts_[batch_.first])
      return issue(Event::Extend, "probe", {batch_.first, next_ + 1}, "", progress);
    return issue(Event::Measure, "budget", batch_, "", progress);
  }
  Receipt select(bool progress) {
    corrections_ = 0;
    if(!retry_.empty()) {
      batch_ = retry_.back();
      retry_.pop_back();
      return issue(Event::Measure, "budget", batch_, "", progress);
    }
    if(next_ == facts_.size()) return issue(Event::Finish, "done", {}, "", progress);
    batch_ = {next_, next_ + 1};
    return pack(progress);
  }
  Receipt replan(Event event, bool progress) {
    auto target = advance(phase_, event);
    if(target != State::Ready) return {Status::unavailable, "Dreaming batch handoff refused"};
    phase_ = *target;
    return select(progress);
  }

public:
  Receipt resume(std::string wire) noexcept override {
    auto value = J::parse(wire, nullptr, false);
    if(!value.is_object() || !value["ticket"].is_number_unsigned() || value["ticket"] != ticket_ || !value["event"].is_string()) return invalid();
    auto event = value["event"].get<std::string>();
    switch(phase_) {
    case State::Ready: {
      if(ticket_ || event != "start" || !value["limit"].is_number_unsigned() || value["limit"] == 0 || !value["kinds"].is_array()) return invalid();
      std::vector<bool> facts;
      for(auto const& kind : value["kinds"]) {
        if(kind != "fact" && kind != "case") return invalid();
        facts.push_back(kind == "fact");
      }
      facts_ = std::move(facts);
      limit_ = value["limit"].get<std::size_t>();
      return select(false);
    }
    case State::Probe:
      if(event == "full") return issue(Event::Measure, "budget", batch_);
      if(event != "fits") return invalid();
      ++batch_.last;
      return pack(false);
    case State::Budget:
      if(event != "fits" && event != "full") return invalid();
      item_ = batch_.first;
      oversized_ = event == "full";
      if(event == "full") {
        item_ = batch_.last - 1;
        return commit(Event::Oversized, batch_, {{"oversized", true}}, "Complete group exceeds request budget");
      }
      return issue(Event::Submit, "merge", batch_);
    case State::Inspect:
      if(event != "unchanged" && event != "candidate") return invalid();
      corrections_ = 0;
      if(event == "unchanged") return commit(Event::Unchanged, one(), {{"no_changes", true}});
      return issue(Event::Candidate, "review_budget", one());
    case State::ReviewBudget:
      if(event == "full") return commit(Event::Oversized, one(), {{"oversized", true}}, "Complete transformation exceeds review budget");
      if(event == "fits") return issue(Event::Submit, "review", one());
      return invalid();
    case State::Merge:
    case State::Review: {
      bool review = phase_ == State::Review;
      if(event == "invalid") {
        if(value.contains("detail") && !value["detail"].is_string()) return invalid();
        if(++corrections_ < 3)
          return issue(Event::Correct, review ? "review" : "merge", review ? one() : batch_, "correct", false, value.value("detail", std::string{}));
        return issue(Event::Invalid, "failed", {}, review ? "review" : "output");
      }
      if(event == "capacity") {
        if(!value["detail"].is_string()) return invalid();
        if(review || batch_.last - batch_.first == 1) {
          auto detail = value["detail"].get<std::string>();
          return commit(Event::Exhausted, one(), nullptr,
                        review ? "Review capacity limit (" + detail + "); unreviewed merge discarded and originals retained"
                               : "Merge capacity limit (" + detail + "); originals retained without a completed duplicate check");
        }
        auto mid = batch_.first + (batch_.last - batch_.first) / 2;
        retry_.push_back({mid, batch_.last});
        retry_.push_back({batch_.first, mid});
        return replan(Event::Split, false);
      }
      if(review) {
        if(event != "reviewed") return invalid();
        auto result = approval(value["record"]);
        if(!result) return invalid();
        if(*result) return commit(Event::Approved, one(), std::move(value["record"]));
        return commit(Event::Rejected, one(), std::move(value["record"]), "Independent review did not confirm a faithful duplicate merge");
      } else if(event == "parsed") return issue(Event::Parsed, "inspect", one());
      return invalid();
    }
    case State::Commit:
      if(event != "settled") return invalid();
      if(++item_ < batch_.last) return issue(Event::NextItem, "inspect", one());
      return replan(Event::NextBatch, !oversized_);
    default:
      return invalid();
    }
  }
};
inline std::unique_ptr<BatchPlan> make_plan() noexcept { return std::make_unique<Plan>(); }
}
