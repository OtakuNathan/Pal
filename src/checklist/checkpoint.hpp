#pragma once
#include "../persistence/values.hpp"
#include <pal_native/resident_manifest.hpp>
namespace pal::native_v1::checklist::checkpoint {
inline constexpr char id[] = "checklist";
inline constexpr char schema[] = "1";
inline persistence::manifest::Module declaration() { return {id, schema, {schema}, 150}; }
inline persistence::Json payload(persistence::Json plan) { return {{"plan", transfer::move(plan)}}; }
inline persistence::Json empty_payload() { return payload(nullptr); }
}
