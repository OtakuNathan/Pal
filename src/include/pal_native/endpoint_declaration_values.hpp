#pragma once
#include "pal_native/endpoint_catalog_values.hpp"
#include "pal_native/prompt_ir.hpp"

namespace pal::native_v1::model::endpoints {
// Cold data-only values. The installed images and their policy contracts
// still own provider semantics, ABI admission and access behavior.
struct ImageDeclaration {
    std::string assembly, common_strategy, replay_contract;
    std::vector<std::string> features;
    ir::Json options;
};
struct Declaration {
    Row persisted;
    std::vector<std::string> levels, input_modalities, output_modalities;
    std::string default_level;
    ir::Json request_capabilities;
    std::optional<ImageDeclaration> image;
};
enum class DeclarationField {
    none,
    identity,
    transport,
    access,
    capacity,
    levels,
    modalities,
    capabilities,
    image,
    replay_aliases
};
struct DeclarationInventory {
    settings::Code code = settings::Code::ok;
    int sqlite_code = 0;
    std::string diagnostic;
    DeclarationField field = DeclarationField::none;
    std::string refused{};
    std::vector<Declaration> rows{};
    explicit operator bool() const noexcept {
        return code == settings::Code::ok;
    }
};
}
