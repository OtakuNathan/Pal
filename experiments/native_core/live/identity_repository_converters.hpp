#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::identity::StorageCommand> {
  using Command = ::pal::native_v1::identity::StorageCommand;
  static optional<Command> from(context_t& ctx, PyObject* value) {
    using namespace ::pal::native_v1::identity;
    using namespace identity_py_detail;
    if(!PyTuple_CheckExact(value) || PyTuple_GET_SIZE(value) < 1) return {};
    auto op = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
    if(!op) return {};
    if(*op == 0 && tuple(value, 1)) return Command(ReadIdentity{});
    if(*op == 1 && tuple(value, 2)) {
      auto stamp = text(ctx, PyTuple_GET_ITEM(value, 1));
      if(!stamp) return {};
      return Command(EnsureDefaults{std::move(*stamp)});
    }
    if(*op == 2 && tuple(value, 3)) {
      std::optional<std::string> timezone;
      auto stamp = text(ctx, PyTuple_GET_ITEM(value, 2));
      if(!stamp || !optional_text(ctx, PyTuple_GET_ITEM(value, 1), timezone)) return {};
      return Command(UpdateTimezone{std::move(timezone), std::move(*stamp)});
    }
    return {};
  }
};
template <> struct py_backend::converter<::pal::native_v1::identity::StorageReply> {
  using Value = ::pal::native_v1::identity::StorageReply;
  static PyObject* to(context_t& ctx, Value value) {
    using namespace identity_py_detail;
    PyObject* person = Py_NewRef(Py_None);
    if(value.rows.persona) {
      auto row = std::move(*value.rows.persona);
      Py_DECREF(person);
      person = history_py_detail::checked(Py_BuildValue("(NNNNNN)", string_to(ctx, std::move(row.id)), string_to(ctx, std::move(row.name)),
                                                        string_to(ctx, std::move(row.language)), optional_to(ctx, std::move(row.vibe)),
                                                        optional_to(ctx, std::move(row.tone)), optional_to(ctx, std::move(row.policy_json))));
    }
    PyObject* preferences = Py_NewRef(Py_None);
    if(value.rows.preferences) {
      auto row = std::move(*value.rows.preferences);
      Py_DECREF(preferences);
      preferences = history_py_detail::checked(Py_BuildValue("(NNNN)", string_to(ctx, std::move(row.id)), optional_to(ctx, std::move(row.style)),
                                                             optional_to(ctx, std::move(row.timezone)), optional_to(ctx, std::move(row.preferences_json))));
    }
    return history_py_detail::checked(
        Py_BuildValue("(iiiiNN)", static_cast<int>(value.code), value.sqlite_code, value.cleanup_code, static_cast<int>(value.extent), person, preferences));
  }
};
}
