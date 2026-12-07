#pragma once
#include "../history/compact_checkpoint.hpp"

namespace pal::native_v1::bootstrap {
// The portable semantic checkpoint schema remains the validation authority.
// This is an ordinary-text candidate only, with neither references nor
// provider/tool authority. The digest binds the validated document to
// the READY run and the subsequent durable archive receipt.
struct CompactTextCandidate {
  std::string identity, rendered;
  ir::TextSummaryRecord summary;
};
struct CompactCandidateFailure {
  history::checkpoint::Code code;
  std::string diagnostic;
};
using CompactTextResult = std::variant<CompactTextCandidate, CompactCandidateFailure>;

[[nodiscard]] inline CompactTextResult prepare_compact_text(std::string raw) {
  namespace checkpoint = history::checkpoint;
  if(raw.size() > 1024 * 1024) return CompactCandidateFailure{checkpoint::Code::validation, "compact checkpoint exceeds text bound"};
  auto candidate = checkpoint::validate(std::move(raw), std::string(checkpoint::schema), "pal", false, "[]");
  if(candidate.code != checkpoint::Code::ok) return CompactCandidateFailure{candidate.code, std::move(candidate.diagnostic)};
  auto digest = history::prompt_context::digest("pal.native.compact.text.v1:" + candidate.payload);
  auto* identity = std::get_if<std::string>(&digest);
  if(!identity) return CompactCandidateFailure{checkpoint::Code::capture, "compact candidate digest unavailable"};
  auto parsed = ir::parse_json(candidate.payload);
  auto* document = std::get_if<ir::Json>(&parsed);
  if(!document || !document->is_object()) return CompactCandidateFailure{checkpoint::Code::capture, "invalid validated compact document"};
  document->erase("schema");
  document->erase("kind");
  return CompactTextCandidate{std::move(*identity), std::move(candidate.rendered), {ir::TextSummaryKind::pal, std::move(*document)}};
}
}
