#pragma once

#include "python_edge.hpp"
#include "resident.hpp"

namespace pal::native_v1 {

enum class RunMode { native, differential, measure };
struct DemoInput {
    RunMode mode;
    ReplayInput replay;
    Limits limits;
};
struct Report {
    std::filesystem::path directory;
    bool matched;
    std::vector<std::string> differences, unavailable;
};
// Standalone pal-native-demo <native|differential|measure> <script> <wire>.
// Script/wire names are the Replay/Wire enumerators. No production runtime-root,
// credentials, tool, network or deployment option. Illegal input fails before
// bootstrap. Create fresh private roots, synthetic keys and identical fixture
// inputs. Open/restore PythonEdge, then start Resident and drive real ingress.
// On every exit release fixture gates, join Resident BEFORE closing edge. Preserve
// only isolated evidence. Restart uses a stopped process and fresh owners on the
// same private point; no overlapping writer, no clean-save substitution for a crash.
//
// Differential and measure resolve select_fixture(replay) ONCE. Pass that same
// FixtureCorpus unchanged to PythonEdge::open and reference_launch, with distinct
// private roots/evidence directories. Post fixture_input envelopes, not copies
// generated from the script name. For the two lease races, run the ordered
// programs at ScheduleRecord in pal_native_corpus.pyi. Apply each named hold,
// indexed input, admission probe and duplicate task receipt at its specified
// boundary; observe reductions through the local Resident, wait_at/release the
// armed occurrence off-loop. Do not invent a second script or replay an effect
// callback. Spawn/reap the returned production-Python
// command in its own invocation; neither import private edge fixtures nor run
// the oracle behind the native bridge. Forward every native Trace through
// PythonEdge::observe_native. After joins, open one read_evidence reader per
// origin with the selected corpus; require matching selection and digest (not
// matching origin). Compare EvidenceRecords field-for-field through validated
// EOF on both streams, including causes and exact payload bytes. Report the first
// differing record/field or unreadable artifact; never treat missing evidence as
// a match or apply driver-specific normalization. Compare causal transitions, canonical L1, paired IDs/results,
// and local and remote receipts. Compare each CloseTurn memory fence and close
// point independently, even when both stages fail. On CloseUnconfirmed expect no
// further close attempt or admission in that session and the original ticket in
// the non-clean Drain, not a recovered close. Compare actual serialized or
// canonical requests, provider-visible prefix, replay, ordered
// tools and cache route on both wire shapes. Save discrepancies and exact checks;
// never normalize away an observable ordering or prefix change. An unavailable
// comparison is not a pass. Measure native dispatch, Portal crossing and full
// isolated latency separately where measurable, plus whole-tree idle PSS and peak
// memory for identical long input and equivalent loaded surfaces. Include units,
// sample/peak definition, conditions, unmatched plugins and reproducible commands.
// CLI exits zero only for the requested completed run with its expected observations;
// otherwise nonzero with a reason/report, including environment or dependency gaps.
Report run_demo(DemoInput const&);

} // namespace pal::native_v1
