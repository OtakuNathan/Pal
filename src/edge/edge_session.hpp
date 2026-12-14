#pragma once

#include "edge_owner.hpp"
#include "pal_native/python_edge.hpp"

#include <memory>

namespace pal::native_v1::edge {

// Internal seam behind PythonEdge::open. The production path validates the corpus
// and digest, binds the pinned Portal owner and then hands it to this factory; the
// developer test builds the identical session over a fake owner so the edge
// machinery is exercised without an interpreter. Not part of the frozen contract.
std::unique_ptr<PythonEdge> open_session_with_owner(EdgeConfig const&, std::unique_ptr<Owner>);

} // namespace pal::native_v1::edge
