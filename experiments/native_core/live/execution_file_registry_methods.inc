logical::Receipt<file_registry::Error> file_registry_configure(file_registry::Configure request) noexcept {
  LogicalWithoutGil unlock;
  return lane_.file_registry_call<logical::Receipt<file_registry::Error>>(
      [request](file_registry::Registry& registry, logical::StorePool&) { return registry.configure(request.capacity); });
}
logical::Receipt<file_registry::Error> file_registry_sync(file_registry::Sync request) noexcept {
  LogicalWithoutGil unlock;
  return lane_.file_registry_call<logical::Receipt<file_registry::Error>>(
      [request = std::move(request)](file_registry::Registry& registry, logical::StorePool& pool) mutable { return registry.sync(pool, std::move(request)); });
}
logical::Receipt<file_registry::Admission> file_registry_begin(file_registry::Begin request) noexcept {
  LogicalWithoutGil unlock;
  return lane_.file_registry_call<logical::Receipt<file_registry::Admission>>(
      [request = std::move(request), control = lane_.file_registry_controller()](file_registry::Registry& registry, logical::StorePool& pool) mutable {
        return registry.begin(pool, std::move(request), std::move(control));
      });
}
logical::Receipt<file_registry::Error> file_registry_finish(file_registry::Finish request) noexcept {
  LogicalWithoutGil unlock;
  return lane_.file_registry_call<logical::Receipt<file_registry::Error>>(
      [request = std::move(request)](file_registry::Registry& registry, logical::StorePool&) mutable { return registry.finish(std::move(request)); });
}
logical::Receipt<file_registry::Error> file_registry_close() noexcept {
  LogicalWithoutGil unlock;
  return lane_.file_registry_call<logical::Receipt<file_registry::Error>>(
      [](file_registry::Registry& registry, logical::StorePool& pool) { return registry.close(pool); });
}
template <class Callback> logical::Status file_registry_scope(Callback& callback);
logical::Receipt<file_commit::Result> file_registry_commit(file_commit::Request request) noexcept {
  LogicalWithoutGil unlock;
  return lane_.file_registry_commit(std::move(request));
}
logical::Receipt<file_io::Result> file_registry_io(file_io::Request request) noexcept {
  LogicalWithoutGil unlock;
  return lane_.file_registry_io(std::move(request));
}
logical::Receipt<file_read::Result> file_registry_read_view(file_read::Request request) noexcept {
  LogicalWithoutGil unlock;
  return lane_.file_registry_read_view(std::move(request));
}
logical::Receipt<file_text::Result> file_registry_text(file_text::Request request) noexcept {
  LogicalWithoutGil unlock;
  return lane_.file_registry_text(std::move(request));
}
logical::Status file_registry_cancel(file_registry::Cancel request) noexcept {
  LogicalWithoutGil unlock;
  return lane_.file_registry_call<logical::Status>(
      [request = std::move(request)](file_registry::Registry& registry, logical::StorePool&) { return registry.cancel(request); });
}

logical::Receipt<file_mutation::Result> file_registry_mutation(file_mutation::Request request) noexcept {
  LogicalWithoutGil unlock;
  return lane_.file_registry_mutation(std::move(request));
}

logical::Receipt<std::optional<file_registry::Effect>> file_registry_effect(file_registry::Cancel request) noexcept {
  LogicalWithoutGil unlock;
  return lane_.file_registry_call<logical::Receipt<std::optional<file_registry::Effect>>>(
      [request = std::move(request)](file_registry::Registry& registry, logical::StorePool&) { return registry.effect(request); });
}

logical::Receipt<file_mutation::Prepared> file_registry_helper_prepare(file_mutation::Request request) noexcept {
  LogicalWithoutGil unlock;
  return lane_.file_registry_helper_prepare(std::move(request));
}
logical::Receipt<file_mutation::Result> file_registry_helper_finish(file_mutation::HelperCompletion request) noexcept {
  LogicalWithoutGil unlock;
  return lane_.file_registry_helper_finish(request);
}
logical::Receipt<std::uint64_t> file_registry_helper_release() noexcept {
  LogicalWithoutGil unlock;
  return lane_.file_registry_helper_release();
}

logical::Receipt<file_mutation::Claimed> file_registry_helper_claim(file_mutation::HelperClaim request) noexcept {
  LogicalWithoutGil unlock;
  return lane_.file_registry_helper_claim(request.intent);
}
