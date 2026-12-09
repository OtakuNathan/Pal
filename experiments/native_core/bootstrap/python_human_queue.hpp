#pragma once
#include "queued_human_transport.hpp"

namespace pal::native_v1::bootstrap {
// Optional host-only language boundary. The caller initializes the interpreter
// and releases its GIL before running the common Resident; all provider
// resources are retired before finalization. None of this is linked into the
// standalone native executable.
std::unique_ptr<ExternalChannelFactoryPort> make_python_human_queue_factory(std::string module) noexcept;
}
