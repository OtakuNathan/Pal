#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::turn_guard::Observation> {
  using Observation = ::pal::native_v1::turn_guard::Observation;
  static optional<Observation> from(context_t& ctx, PyObject* value) {
    using namespace catalog_py_detail;
    if(!tuple(value, 2)) return {};
    auto turn = text(ctx, PyTuple_GET_ITEM(value, 0));
    auto* rows = PyTuple_GET_ITEM(value, 1);
    if(!turn || !PyTuple_CheckExact(rows)) return {};
    Observation observation{std::move(*turn), {}};
    observation.stamps.reserve(PyTuple_GET_SIZE(rows));
    for(Py_ssize_t i = 0; i < PyTuple_GET_SIZE(rows); ++i) {
      auto* row = PyTuple_GET_ITEM(rows, i);
      if(!tuple(row, 2)) return {};
      auto signature = text(ctx, PyTuple_GET_ITEM(row, 0));
      auto fingerprint = text(ctx, PyTuple_GET_ITEM(row, 1));
      if(!signature || !fingerprint) return {};
      observation.stamps.push_back({std::move(*signature), std::move(*fingerprint)});
    }
    return optional<Observation>(std::move(observation));
  }
};
template <> struct py_backend::converter<::pal::native_v1::turn_guard::Verdict> {
  static PyObject* to(context_t& ctx, ::pal::native_v1::turn_guard::Verdict const& value) {
    py_backend::object_ref repeated(history_py_detail::checked(PyBool_FromLong(value.last_repeated)), py_backend::ref_policy::owned);
    py_backend::object_ref matched(catalog_py_detail::strings_to(ctx, value.matched), py_backend::ref_policy::owned);
    return history_py_detail::checked(Py_BuildValue("(iNN)", static_cast<int>(value.kind), repeated.release(), matched.release()));
  }
};
}
