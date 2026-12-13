template <class Callback, class Work>::pal::native_v1::memory::embedding_resume::Receipt with_embedding_facet(Callback& callback, Work work) {
  namespace m = ::pal::native_v1::memory::embedding_resume;
  WithoutGil unlock;
  // Mandatory synchronous CPython/Portal ABI borrow. Both objects outlive
  // the unique facet, which is destroyed before this call/GIL scope ends.
  struct Bridge final : m::Facet {
    Callback* callback;
    WithoutGil* unlock;
    Bridge(Callback& body, WithoutGil& scope) : callback(&body), unlock(&scope) {}
    m::Reply invoke(m::Request request) override {
      struct Reenter {
        WithoutGil* unlock;
        explicit Reenter(WithoutGil* scope) : unlock(scope) {
          PyEval_RestoreThread(unlock->state);
          unlock->state = nullptr;
        }
        ~Reenter() { unlock->state = PyEval_SaveThread(); }
      } reenter(unlock);
      try {
        return portal::call_embedding_index_facet(*callback, std::move(request));
      } catch(...) {
        // Exceptions are confined to the Python converter boundary.
        PyErr_Clear();
        return {false, "Embedding provider facet callback receipt unavailable"};
      }
    }
  };
  return work(std::make_unique<Bridge>(callback, unlock));
}
template <class Callback>::pal::native_v1::memory::embedding_resume::Receipt EmbeddingMigration::resume(unsigned batch, Callback& callback) {
  namespace m = ::pal::native_v1::memory::embedding_resume;
  return with_embedding_facet(callback,
                              [root = root_, batch](std::unique_ptr<m::Facet> facet) mutable { return m::run(std::move(root), batch, std::move(facet)); });
}
template <class Callback>::pal::native_v1::memory::embedding_resume::Receipt EmbeddingMigration::migrate(std::string file, unsigned batch, Callback& callback) {
  namespace m = ::pal::native_v1::memory::embedding_resume;
  return with_embedding_facet(callback, [root = root_, file = std::move(file), batch](std::unique_ptr<m::Facet> facet) mutable {
    return m::migrate(std::move(root), std::move(file), batch, std::move(facet));
  });
}
template <class Callback>
::pal::native_v1::memory::embedding_resume::Receipt EmbeddingMigration::upgrade(std::string file, bool remote_only, Callback& callback) {
  namespace m = ::pal::native_v1::memory::embedding_resume;
  return with_embedding_facet(callback, [root = root_, file = std::move(file), remote_only](std::unique_ptr<m::Facet> facet) mutable {
    return m::upgrade(std::move(root), std::move(file), remote_only, std::move(facet));
  });
}
