#pragma once
#include "../include/pal_native/interop/posix/symbol.hpp"
#include "../include/pal_native/transfer.hpp"
#include "pal_native/replay_repair.hpp"
#include <dlfcn.h>
#include <filesystem>
#include <algorithm>

namespace pal::native_v1::history::replay_repair {
enum class Code { image, abi, invalid, close };
struct Failure {
    Code code;
    std::string_view diagnostic;
};
using Result = std::variant<ir::Replay, Failure>;
inline bool valid_shape(std::string_view shape) noexcept {
    return !shape.empty() && shape.size() <= 64 &&
           std::all_of(shape.begin(), shape.end(), [](char c) {
               return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
           });
}
// This is a scoped synchronous pure conversion, not a second endpoint
// registry. The selected package image is pinned by the loader only for
// the call. Results contain ordinary owning IR values; no module-owned
// callback, view, diagnostic or service survives dlclose.
[[nodiscard]] inline Result repair(std::string_view root, ir::Replay source,
                                   std::vector<std::string> ids) {
    if (!valid_shape(source.shape.value) || root.empty())
        return Failure{Code::image, "replay repair image unavailable"};
    std::filesystem::path path(root);
    if (!path.is_absolute())
        return Failure{Code::image, "replay repair root is not absolute"};
    std::error_code error;
    auto directory = std::filesystem::canonical(path, error);
    if (error)
        return Failure{Code::image, "replay repair root unavailable"};
    auto image =
        std::filesystem::canonical(directory / ("pal_model_" + source.shape.value + ".so"), error);
    if (error || image.parent_path() != directory ||
        !std::filesystem::is_regular_file(image, error) || error)
        return Failure{Code::image, "replay repair image unavailable"};
    auto* library = ::dlopen(image.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!library)
        return Failure{Code::image, "replay repair image load failed"};
    auto invoke = [library](ir::Replay source, std::vector<std::string> ids) -> Result {
        ::dlerror();
        auto entry =
            interop::symbol<model::ReplayRepairEntry>(library, "pal_model_replay_repair_v1");
        if (::dlerror() || !entry)
            return Failure{Code::abi, "replay repair entry unavailable"};
        auto const* descriptor = entry();
        if (!descriptor || descriptor->version != model::replay_repair_abi ||
            descriptor->size != sizeof(model::ReplayRepairV1) || !descriptor->shape_id ||
            source.shape.value != descriptor->shape_id || !descriptor->repair)
            return Failure{Code::abi, "replay repair ABI mismatch"};
        auto result = descriptor->repair(transfer::move(source), transfer::move(ids));
        if (result.code != model::ReplayRepairCode::ok || !result.replay)
            return Failure{Code::invalid, "shape refused replay repair"};
        if (result.replay->shape.value != descriptor->shape_id)
            return Failure{Code::invalid, "shape returned foreign replay"};
        return *transfer::move(result).replay;
    };
    auto result = invoke(transfer::move(source), transfer::move(ids));
    if (::dlclose(library) != 0)
        return Failure{Code::close, "replay repair image release failed"};
    return result;
}
}
