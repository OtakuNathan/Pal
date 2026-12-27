namespace portal::pal_live {
template <class Callback>
::pal::native_v1::memory::review_coordinator::Receipt MemoryReviewStore::coordinate(::pal::native_v1::memory::review_coordinator::Command input,
                                                                                    Callback& callback) {
  namespace c = ::pal::native_v1::memory::review_coordinator;
  Unlock unlock;
  return c::run(lane_.get(), std::move(input), [&](c::FacetRequest request) {
    // Mandatory scoped Python ABI borrow; this call is synchronous and
    // the callback and interpreter state never escape to the FF lane.
    struct Reenter {
      Unlock& unlock;
      explicit Reenter(Unlock& value) : unlock(value) {
        PyEval_RestoreThread(unlock.state);
        unlock.state = nullptr;
      }
      ~Reenter() { unlock.state = PyEval_SaveThread(); }
    } reenter(unlock);
    try {
      return portal::call_review_effect_facet(callback, std::move(request));
    } catch(...) {
      PyErr_Clear();
      return c::FacetReply{c::FacetCode::unavailable, {}, {}, {}, {}, "Memory review provider receipt unavailable"};
    }
  });
}
}
