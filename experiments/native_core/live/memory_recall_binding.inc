namespace portal::pal_live {
template <class Callback>::pal::native_v1::memory::recall::Receipt MemoryRecall::recall(::pal::native_v1::memory::recall::Input input, Callback& callback) {
  namespace r = ::pal::native_v1::memory::recall;
  if(!valid_) return r::failure(r::Code::invalid_version, "unsupported native memory recall contract");
  // This is a synchronous physical provider facet on the existing caller's
  // execution lane. The Python ABI callable never escapes the invocation.
  return r::run(std::move(input), [&](r::Query query) {
    try {
      return portal::call_memory_recall_facet(callback, std::move(query));
    } catch(...) {
      PyErr_Clear();
      return r::FacetReply{false, {}, {}, {}, "memory recall provider receipt unavailable"};
    }
  });
}
}
