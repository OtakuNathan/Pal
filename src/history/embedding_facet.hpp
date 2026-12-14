#pragma once
#include "pal_native/runtime_config.hpp"
#include <cstdint>
#include <optional>
#include <string>
namespace pal::native_v1::memory::embedding_resume {
// One explicit provider facet, bound for the duration of this offline
// human operation. It cannot select the generation, commit the head,
// change the journal or update runtime configuration.
enum class Action { open, prepare, refresh, retrieval, close, describe };
struct Request {
    Action action;
    std::string generation{}, patch{}, digest{}, document{}, text{};
    bool remote_only = false, rebuild = false;
    std::uint64_t batch = 0;
    std::optional<config::RuntimeConfig> configuration{};
};
struct Reply {
    bool ok = false;
    std::string error{}, identity{}, digest{};
    std::uint64_t refreshed = 0;
};
class Facet {
  public:
    virtual ~Facet() = default;
    virtual Reply invoke(Request request) = 0;
};
}
