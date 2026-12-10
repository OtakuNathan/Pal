#pragma once
#include "pal_native/prompt_ir.hpp"
#include <optional>
#include <set>

namespace pal::native_v1::history::warm_suffix {
struct Input {
  bool valid = true;
  std::vector<ir::InputPin> batches;
  std::optional<std::vector<std::string>> left, expected;
  std::string anchor;
};
enum class Code { ok, coverage, invalid };
struct Range {
  std::size_t batch, first, count;
};
struct Receipt {
  Code code = Code::invalid;
  std::vector<Range> ranges;
};

// The immutable selected batches own every message identity. The raw
// left membership is an explicit caller cut, not inferred from body text.
inline Receipt plan(Input input) {
  if(!input.valid || input.anchor.empty() || input.left.has_value() != input.expected.has_value()) return {};
  std::set<std::string, std::less<>> allowed, seen;
  if(input.left) allowed.insert(input.left->begin(), input.left->end());
  Receipt result{Code::ok, {}};
  bool found = false;
  std::size_t covered = 0;
  for(std::size_t ordinal = 0; ordinal < input.batches.size(); ++ordinal) {
    auto pin = std::move(input.batches[ordinal]);
    std::size_t position = 0;
    auto visit = [&](auto messages) {
      for(auto const& message : messages) {
        const auto pos = position++;
        auto const& id = message.message_id;
        if(input.left && !allowed.contains(id)) continue;
        if(id.empty()) return Code::invalid;
        if(!seen.emplace(id).second) return Code::coverage;
        if(!found) {
          found = id == input.anchor;
          continue;
        }
        if(input.expected && (covered >= input.expected->size() || (*input.expected)[covered] != id)) return Code::coverage;
        ++covered;
        if(!result.ranges.empty() && result.ranges.back().batch == ordinal && result.ranges.back().first + result.ranges.back().count == pos)
          ++result.ranges.back().count;
        else result.ranges.push_back({ordinal, pos, 1});
      }
      return Code::ok;
    };
    if(auto batch = std::get_if<ir::MessageBatch>(&pin); batch && *batch) {
      if(auto code = visit(ir::MessageRange(*batch)); code != Code::ok) return {code, {}};
    } else if(auto frozen = std::get_if<ir::FrozenInput>(&pin); frozen && *frozen) {
      for(auto const& slice : (*frozen)->slices())
        if(auto code = visit(slice.messages()); code != Code::ok) return {code, {}};
    } else return {};
  }
  if(!found || (input.expected && covered != input.expected->size())) return {Code::coverage, {}};
  return result;
}
}
