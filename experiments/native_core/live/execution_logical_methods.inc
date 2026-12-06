logical::Receipt<logical::StoreNumber> logical_create() noexcept {
  LogicalWithoutGil unlock;
  return lane_.logical_create();
}
logical::Status logical_retire(logical::StoreNumber id) noexcept {
  LogicalWithoutGil unlock;
  return lane_.logical_retire(id);
}
logical::Receipt<logical::Context> logical_begin(logical::StoreNumber id, logical::Begin request) noexcept {
  LogicalWithoutGil unlock;
  return lane_.logical_call<logical::Receipt<logical::Context>>(id, [request = std::move(request)](logical::Store& s) { return s.begin(request); });
}
logical::Receipt<logical::Context> logical_context(logical::StoreNumber id, std::string session) noexcept {
  LogicalWithoutGil unlock;
  return lane_.logical_call<logical::Receipt<logical::Context>>(id, [session = std::move(session)](logical::Store& s) { return s.context(session); });
}
logical::Receipt<logical::Context> logical_begin_turn(logical::StoreNumber id, logical::BeginTurn request) noexcept {
  LogicalWithoutGil unlock;
  return lane_.logical_call<logical::Receipt<logical::Context>>(id, [request = std::move(request)](logical::Store& s) { return s.begin_turn(request); });
}
logical::Receipt<logical::Context> logical_turn_context(logical::StoreNumber id, logical::TurnQuery request) noexcept {
  LogicalWithoutGil unlock;
  return lane_.logical_call<logical::Receipt<logical::Context>>(id, [request = std::move(request)](logical::Store& s) { return s.context_for_turn(request); });
}
logical::Status logical_forget_turn(logical::StoreNumber id, std::string turn) noexcept {
  LogicalWithoutGil unlock;
  return lane_.logical_call<logical::Status>(id, [turn = std::move(turn)](logical::Store& s) { return s.forget_turn(turn); });
}
logical::Status logical_set_visible(logical::StoreNumber id, logical::VisibleResults request) noexcept {
  LogicalWithoutGil unlock;
  return lane_.logical_call<logical::Status>(id, [request = std::move(request)](logical::Store& s) mutable { return s.set_visible(std::move(request)); });
}
logical::Receipt<std::optional<std::vector<std::string>>> logical_visible(logical::StoreNumber id, std::string turn) noexcept {
  LogicalWithoutGil unlock;
  return lane_.logical_read<logical::Receipt<std::optional<std::vector<std::string>>>>(
      id, [turn = std::move(turn)](logical::Store const& s) { return s.visible(turn); });
}
logical::Status logical_clear_visible(logical::StoreNumber id, std::string turn) noexcept {
  LogicalWithoutGil unlock;
  return lane_.logical_call<logical::Status>(id, [turn = std::move(turn)](logical::Store& s) { return s.clear_visible(turn); });
}
logical::Receipt<logical::StateBundle> logical_bundle(logical::StoreNumber id) noexcept {
  LogicalWithoutGil unlock;
  return lane_.logical_read<logical::Receipt<logical::StateBundle>>(id, [](logical::Store const& s) { return s.bundle(); });
}
logical::Receipt<logical::Context> logical_record(logical::StoreNumber id, logical::DeliveryRequest request) noexcept {
  LogicalWithoutGil unlock;
  return lane_.logical_call<logical::Receipt<logical::Context>>(id, [request = std::move(request)](logical::Store& s) { return s.record(request); });
}
logical::Receipt<std::optional<logical::Grant>> logical_grant(logical::StoreNumber id, logical::GrantQuery query) noexcept {
  LogicalWithoutGil unlock;
  return lane_.logical_read<logical::Receipt<std::optional<logical::Grant>>>(
      id, [query = std::move(query)](logical::Store const& s) { return s.file_grant(query); });
}
logical::Receipt<std::optional<logical::Snapshot>> logical_snapshot(logical::StoreNumber id, logical::FileQuery query) noexcept {
  LogicalWithoutGil unlock;
  return lane_.logical_read<logical::Receipt<std::optional<logical::Snapshot>>>(
      id, [query = std::move(query)](logical::Store const& s) { return s.file_snapshot(query); });
}
logical::Status logical_set_snapshot(logical::StoreNumber id, logical::SnapshotRequest request) noexcept {
  LogicalWithoutGil unlock;
  return lane_.logical_call<logical::Status>(id, [request = std::move(request)](logical::Store& s) { return s.set_snapshot(request); });
}
logical::Status logical_invalidate(logical::StoreNumber id, logical::FileKey request) noexcept {
  LogicalWithoutGil unlock;
  return lane_.logical_call<logical::Status>(id, [request = std::move(request)](logical::Store& s) { return s.invalidate(request); });
}
logical::Status logical_retire_session(logical::StoreNumber id, std::string session) noexcept {
  LogicalWithoutGil unlock;
  return lane_.logical_call<logical::Status>(id, [session = std::move(session)](logical::Store& s) { return s.retire_session(session); });
}
logical::Receipt<std::vector<std::string>> logical_retire_results(logical::StoreNumber id, logical::RetireResults request) noexcept {
  LogicalWithoutGil unlock;
  return lane_.logical_call<logical::Receipt<std::vector<std::string>>>(
      id, [request = std::move(request)](logical::Store& s) { return s.retire_results(request); });
}
logical::Receipt<logical::StateData> logical_state(logical::StoreNumber id) noexcept {
  LogicalWithoutGil unlock;
  return lane_.logical_read<logical::Receipt<logical::StateData>>(id, [](logical::Store const& s) { return s.snapshot(); });
}
logical::Receipt<logical::CandidateNumber> logical_prepare(logical::StoreNumber id, logical::StateBundle data) noexcept {
  LogicalWithoutGil unlock;
  return lane_.logical_call<logical::Receipt<logical::CandidateNumber>>(
      id, [data = std::move(data)](logical::Store& s) mutable { return s.prepare(std::move(data)); });
}
logical::Status logical_install(logical::StoreNumber id, logical::CandidateNumber candidate) noexcept {
  LogicalWithoutGil unlock;
  return lane_.logical_call<logical::Status>(id, [candidate](logical::Store& s) { return s.install(candidate); });
}
logical::Status logical_discard(logical::StoreNumber id, logical::CandidateNumber candidate) noexcept {
  LogicalWithoutGil unlock;
  return lane_.logical_call<logical::Status>(id, [candidate](logical::Store& s) { return s.discard_prepared(candidate); });
}
logical::Status logical_reset(logical::StoreNumber id) noexcept {
  LogicalWithoutGil unlock;
  return lane_.logical_call<logical::Status>(id, [](logical::Store& s) { return s.reset(); });
}
