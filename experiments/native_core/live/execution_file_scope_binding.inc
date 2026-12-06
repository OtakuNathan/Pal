template <class Callback> logical::Status PAL_FILE_SCOPE_CLASS::file_registry_scope(Callback& callback) {
  LogicalWithoutGil unlock;
  const auto code = lane_.with_registry_scope([&] {
    struct Reenter {
      LogicalWithoutGil& unlock;
      explicit Reenter(LogicalWithoutGil& value) : unlock(value) {
        PyEval_RestoreThread(unlock.state);
        unlock.state = nullptr;
      }
      ~Reenter() { unlock.state = PyEval_SaveThread(); }
    } reenter(unlock);
    portal::call_file_registry_body(callback);
  });
  return {code, code == logical::Code::ok};
}
