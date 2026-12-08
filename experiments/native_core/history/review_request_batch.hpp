#pragma once
#include "review_state.hpp"
#include "../persistence/legacy_display.hpp"
#include "../persistence/format.hpp"

namespace pal::native_v1::memory::review_state {
// One projection, one digest over the exact projected provider values.
// The legacy provider independently hashes the decoded request dataclasses.
struct BatchReply {
  Code code = Code::ok;
  std::string diagnostic, requests, digest;
};
inline BatchReply request_batch(std::string raw, std::string source_task) {
  auto rows = requests(std::move(raw), std::move(source_task));
  if(rows.code != Code::ok) return {rows.code, std::move(rows.diagnostic), {}, {}};
  auto canonical = persistence::legacy_display::canonical_json(rows.state);
  if(!canonical) return {Code::malformed, "invalid review request digest input", {}, {}};
  auto digest = persistence::sha256({reinterpret_cast<unsigned char const*>(canonical->data()), canonical->size()});
  if(!digest.failure.ok()) return {Code::malformed, "review request digest calculation failed", {}, {}};
  return {Code::ok, {}, std::move(rows.state), persistence::hex(digest.value)};
}
}
