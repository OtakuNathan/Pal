#pragma once
#include "../persistence/journal.hpp"
#include "memory_index_refresh.hpp"
#include "memory_swap_status_values.hpp"
#include <variant>
#include <optional>
#include <string>
#include <vector>

namespace pal::native_v1::memory::l3_inventory {
namespace p = persistence;
enum class Stage {
    catalogue,
    binding,
    generation,
    readers,
    inventory,
    migration,
    identity,
    close,
    swap_job
};
struct Fault {
    Stage stage;
    int sqlite = 0, system = 0, cleanup = 0;
    p::Extent extent = p::Extent::not_applied;
};
struct EmbeddingError {
    std::string embedding, document, kind, provider, model;
    std::optional<std::string> error;
    std::string updated_at;
};
struct Inventory {
    std::uint64_t facts, cases, topics, embeddings, ready, pending, stale, failed;
    std::vector<EmbeddingError> recent;
    [[nodiscard]] std::uint64_t retryable() const noexcept {
        return pending + stale + failed;
    }
};
struct EmbeddingIdentity {
    std::string provider, model;
    std::optional<std::string> revision;
    std::string processing, fingerprint;
};
struct Snapshot {
    std::string generation;
    Inventory counts;
    EmbeddingIdentity embedding_identity;
    std::string migration;
};
struct ProviderSnapshot {
    std::string generation, provider;
    std::vector<std::string> declarations{}, mounted_declarations{};
    bool mounted = false;
};
using Outcome = std::variant<Snapshot, ProviderSnapshot, Fault, index_refresh::Receipt,
                             SwapStatusSnapshot, SwapWorkerFault>;

struct InspectionFailure {
    p::Failure transport;
    std::optional<Outcome> joined{};
};
using Inspection = std::variant<Outcome, InspectionFailure>;
}
