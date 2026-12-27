#include "../demo/demo_input.hpp"
#include "pal_native/fixture_contract.hpp"

namespace pal::native_v1 {

ReferenceLaunch reference_launch(EdgeConfig const& config) {
    return {PAL_NATIVE_PYTHON_EXECUTABLE,
            {
                PAL_NATIVE_SOURCE_DIR "/reference/pal_native_reference.py",
                std::string(demo::script_name(config.corpus.selection.script)),
                std::string(demo::wire_name(config.corpus.selection.wire)),
                std::filesystem::absolute(config.corpus.file).string(),
                config.corpus.sha256,
                std::filesystem::absolute(config.temporary_root).string(),
                std::filesystem::absolute(config.evidence_dir).string(),
                std::to_string(config.capacity),
            }};
}

} // namespace pal::native_v1
