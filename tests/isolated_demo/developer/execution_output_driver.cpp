#include "output_geometry.hpp"
#include <cstdlib>
#include <iostream>
#include <limits>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) &&                                                   \
    (defined(__cpp_exceptions) || defined(__EXCEPTIONS))
#error "Native output geometry driver must compile with exceptions disabled"
#endif
using namespace pal::native_v1::execution;
void check(bool value) {
    if (!value) {
        std::cerr << "native output geometry contract failed\n";
        std::abort();
    }
}
constexpr Position marker = 24;
static_assert(head_tail({10, 10, marker}).kind == PreviewKind::full);
static_assert(head_tail({100, 23, marker}).kind == PreviewKind::empty);
static_assert(head_tail({100, 25, marker}).segments[0].end == 1);
static_assert(head_tail({std::numeric_limits<Position>::max(),
                         std::numeric_limits<Position>::max() - 1, marker})
                  .code == OutputCode::ok);
int main() {
    auto edges = head_tail({100, 31, marker});
    check(edges.kind == PreviewKind::edges && edges.characters == 31);
    check(edges.segments[0].end == 4 && edges.segments[1].begin == 97 &&
          edges.segments[1].display_begin == 28);
    auto plan =
        spill({100, 45, 35, 10, marker, {{0, 10, 1, 1, 0, 10, 10}, {90, 100, 2, 2, 0, 10, 10}}});
    check(plan.preview.characters == 31 && plan.proof == OutputCode::ok && plan.spans.size() == 2);
    check(plan.spans[0].begin == 0 && plan.spans[0].end == 4 && plan.spans[0].visible_end == 4);
    check(plan.spans[1].begin == 28 && plan.spans[1].end == 31 && plan.spans[1].visible_begin == 7);
    auto bad =
        spill({100, 45, 35, 10, marker, {{0, 10, 1, 1, 0, 10, 10}, {90, 101, 2, 2, 0, 11, 11}}});
    check(bad.preview.code == OutputCode::ok && bad.proof == OutputCode::invalid_span &&
          bad.spans.empty());
    auto tiny = spill(
        {100, 10, 100, std::numeric_limits<Position>::max(), marker, {{0, 10, 1, 1, 0, 10, 10}}});
    check(tiny.preview.kind == PreviewKind::prefix_or_fact && tiny.preview.characters == 0 &&
          tiny.spans.empty());
    check(spill({10, 10, 10, 0, marker, {}}).preview.code == OutputCode::invalid_request);
    auto quiet = metadata({PresentationKind::complete, pal::native_v1::ir::Effect::none, false,
                           false, false, false, false, false});
    check(quiet.code == OutputCode::ok && quiet.fields == 0);
    auto applied = metadata({PresentationKind::complete, pal::native_v1::ir::Effect::applied, false,
                             false, true, false, false, false});
    check(applied.fields == (static_cast<unsigned>(MetadataField::effect) |
                             static_cast<unsigned>(MetadataField::recovery)));
    auto failure = metadata({PresentationKind::failed, pal::native_v1::ir::Effect::applied, false,
                             false, false, false, true, true});
    check(failure.fields == 13);
    check(metadata({PresentationKind::rejected, pal::native_v1::ir::Effect::applied, false, false,
                    false, false, false, false})
              .code == OutputCode::invalid_request);
    std::cout << "native output layout, exact projection, invalid proof and metadata passed\n";
}
