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
namespace turn_guard_py_detail {
// Python canonical hashing deliberately accepts surrogate code units; the
// ordinary IR UTF-8 converter must not silently drop them at this boundary.
inline optional<std::string> canonical_text(PyObject* value) {
  if(!PyUnicode_Check(value)) return {};
  Py_ssize_t size = 0;
  if(auto* data = PyUnicode_AsUTF8AndSize(value, &size)) return std::string(data, static_cast<std::size_t>(size));
  if(!PyErr_ExceptionMatches(PyExc_UnicodeEncodeError)) throw py_backend::python_error("tool digest text conversion failed");
  PyErr_Clear();
  py_backend::object_ref bytes(history_py_detail::checked(PyUnicode_AsEncodedString(value, "utf-8", "surrogatepass")), py_backend::ref_policy::owned);
  return std::string(PyBytes_AS_STRING(bytes.get()), static_cast<std::size_t>(PyBytes_GET_SIZE(bytes.get())));
}
}
template <> struct py_backend::converter<::pal::native_v1::turn_guard::AuthoredObservation> {
  static optional<::pal::native_v1::turn_guard::AuthoredObservation> from(context_t& ctx, PyObject* value) {
    using namespace ::pal::native_v1::turn_guard;
    using namespace catalog_py_detail;
    if(!tuple(value, 5)) return {};
    auto turn = text(ctx, PyTuple_GET_ITEM(value, 0));
    auto name = turn_guard_py_detail::canonical_text(PyTuple_GET_ITEM(value, 1));
    auto provider = turn_guard_py_detail::canonical_text(PyTuple_GET_ITEM(value, 2));
    auto args = text(ctx, PyTuple_GET_ITEM(value, 3));
    if(!turn || !name || !provider || !args) return {};
    auto* payload = PyTuple_GET_ITEM(value, 4);
    AuthoredObservation input{std::move(*turn), std::move(*name), std::move(*provider), {std::move(*args)}, CanonicalJson{}};
    if(tuple(payload, 3)) {
      auto* ok = PyTuple_GET_ITEM(payload, 0);
      auto structured = text(ctx, PyTuple_GET_ITEM(payload, 1));
      auto body = turn_guard_py_detail::canonical_text(PyTuple_GET_ITEM(payload, 2));
      if(!PyBool_Check(ok) || !structured || !body) return {};
      input.result = ResultFields{ok == Py_True, {std::move(*structured)}, std::move(*body)};
    } else {
      auto bytes = text(ctx, payload);
      if(!bytes) return {};
      input.result = CanonicalJson{std::move(*bytes)};
    }
    return input;
  }
};
template <> struct py_backend::converter<::pal::native_v1::turn_guard::Verdict> {
  static PyObject* to(context_t& ctx, ::pal::native_v1::turn_guard::Verdict const& value) {
    py_backend::object_ref repeated(history_py_detail::checked(PyBool_FromLong(value.last_repeated)), py_backend::ref_policy::owned);
    py_backend::object_ref matched(catalog_py_detail::strings_to(ctx, value.matched), py_backend::ref_policy::owned);
    return history_py_detail::checked(Py_BuildValue("(iNN)", static_cast<int>(value.kind), repeated.release(), matched.release()));
  }
};
template <> struct py_backend::converter<::pal::native_v1::turn_guard::AuthoredVerdict> {
  static PyObject* to(context_t& ctx, ::pal::native_v1::turn_guard::AuthoredVerdict const& value) {
    return history_py_detail::checked(
        Py_BuildValue("(iN)", static_cast<int>(value.code), converter<::pal::native_v1::turn_guard::Verdict>::to(ctx, value.verdict)));
  }
};
}
