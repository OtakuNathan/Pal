#pragma once
#include "pal_native/demo.hpp"

namespace pal::native_v1::demo {
// One fresh private experiment directory: mutable roots, evidence directories and the
// report are separate so neither writer can read the other's mutable state.
struct Layout {
    std::filesystem::path base;
    std::filesystem::path report_dir;
    std::filesystem::path native_root;
    std::filesystem::path reference_root;
    std::filesystem::path native_evidence;
    std::filesystem::path reference_evidence;
};

struct IncarnationConfig {
    bool stop{false};
    std::filesystem::path root;
    std::filesystem::path evidence_dir;
    std::filesystem::path corpus_file;
    std::string sha256;
    Replay script{Replay::restart};
    Wire wire{Wire::openai_completion};
    std::size_t first_input{0};
};

// The CLI resolves and validates the immutable launch inputs before
// transferring control to the linked runtime and its pinned dependencies.
Report execute_demo(DemoInput const&, Layout, FixtureCorpus);
int execute_incarnation(IncarnationConfig);
}
