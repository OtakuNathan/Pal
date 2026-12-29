#pragma once
#include "pal_native/model_host_values.hpp"

namespace pal::native_v1::model {
// Only this typed forwarding capability is visible outside the model lane
// image. In particular the Python bridge never instantiates the native
// Portal/FF executor, and cannot mix its exception policy with that lane.
#if defined(__GNUC__) || defined(__clang__)
#define PAL_MODEL_PORT_VISIBLE __attribute__((visibility("default")))
#else
#define PAL_MODEL_PORT_VISIBLE
#endif
class PAL_MODEL_PORT_VISIBLE ModelHostPort final {
    class Impl;
    std::unique_ptr<Impl> impl_;

  public:
    explicit ModelHostPort(unsigned capacity) noexcept;
    ~ModelHostPort();
    ModelHostPort(ModelHostPort const&) = delete;
    ModelHostPort& operator=(ModelHostPort const&) = delete;
    HostInit status() const noexcept;
    RegistryJoin shutdown() noexcept;
#define PAL_HOST_CALL(Name, Result, Argument) Result Name(Argument value) noexcept;
#include "pal_native/model_host_port.def"
#undef PAL_HOST_CALL
};
PAL_MODEL_PORT_VISIBLE budget::Decision settle_budget_count(budget::CountResult result) noexcept;
#undef PAL_MODEL_PORT_VISIBLE
}
