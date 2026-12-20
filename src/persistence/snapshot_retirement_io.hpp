#pragma once
#include "../execution/snapshot_exact_io.hpp"

namespace pal::native_v1::persistence::snapshot_retirement {
// Persistence callers hold the authenticated checkpoint guard and supply
// only durable debt. Failed retirement leaves the debt available for replay.
using execution::snapshots::exact_io::Receipt;
using execution::snapshots::exact_io::retire;
}
