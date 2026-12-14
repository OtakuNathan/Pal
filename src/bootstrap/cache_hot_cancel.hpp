#pragma once

namespace pal::native_v1::bootstrap {
// Synchronous exact-owner intent receipt; never the physical action join.
enum class DialogueHotCancel { accepted, stale, too_late, wrong_owner };
}
