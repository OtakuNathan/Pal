#pragma once
#include "pal_native/prompt_ir.hpp"

namespace pal::native_v1::model {
// Stateless shape-owned operation used at the cold history-closure
// boundary. No endpoint credentials, connection or provider service
// instance is required to repair already accepted replay evidence.
enum class ReplayRepairCode { ok, invalid };
struct ReplayRepairResult {
    ReplayRepairCode code = ReplayRepairCode::invalid;
    std::optional<ir::Replay> replay{};
};
#if defined(JSON_NOEXCEPTION)
inline constexpr std::uint32_t replay_repair_abi = 1 | (1u << 16);
#else
inline constexpr std::uint32_t replay_repair_abi = 1;
#endif
struct ReplayRepairV1 {
    std::uint32_t version;
    std::size_t size;
    char const* shape_id;
    ReplayRepairResult (*repair)(ir::Replay, std::vector<std::string>) noexcept;
};
using ReplayRepairEntry = ReplayRepairV1 const* (*)() noexcept;
}
