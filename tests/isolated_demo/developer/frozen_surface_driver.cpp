#include "frozen_surface.hpp"
using namespace pal::native_v1::execution;
int main() {
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && defined(__cpp_exceptions)
#error Native value contract must compile without exceptions
#endif
    FrozenSurface surface({{{"z", "indirect", ""}, {"a", "shape", "provider"}}});
    if (surface.status().code != SurfaceCode::ok ||
        surface.contracts() != std::vector<std::string>{"provider"})
        return 1;
    if (surface.validate({{{"a", "shape", "new presentation"}, {"b", "indirect", ""}}}).code !=
        SurfaceCode::ok)
        return 2;
    if (surface.validate({{{"b", "shape", "new contract"}}}).code != SurfaceCode::new_direct)
        return 3;
    if (surface.validate({{{"a", "new shape", "provider"}}}).code != SurfaceCode::incompatible)
        return 4;
    if (surface.validate({{{"a", "shape", ""}}}).code != SurfaceCode::incompatible)
        return 5;
    if (surface.validate({}).code != SurfaceCode::ok ||
        surface.contracts() != std::vector<std::string>{"provider"})
        return 6;
    FrozenSurface bad({{{"a", "shape", "provider"}, {"a", "shape", "provider"}}});
    if (bad.status().code != SurfaceCode::invalid_manifest)
        return 7;
}
