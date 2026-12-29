#pragma once
#include "tool_facet.hpp"
#include "../execution/admission.hpp"

namespace pal::native_v1::bootstrap {
// Wire-neutral tool declarations. Admission and presentation derive from
// one immutable table for the lifetime of the published generation.
struct DeclaredTools {
    ToolFacetManifest manifest;
    execution::admission::Table rules;
};
std::variant<DeclaredTools, std::string> parse_tool_facet_manifest(std::string raw);
}
