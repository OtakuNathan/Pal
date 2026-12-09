#pragma once
namespace portal {
namespace migration = ::pal::native_v1::memory::embedding_resume;
template <> struct py_backend::converter<migration::Request> {
  static PyObject* to(context_t& ctx, migration::Request value) {
    auto text = [&](std::string item) { return converter<std::string>::to(ctx, std::move(item)); };
    return history_py_detail::checked(Py_BuildValue("(iNNNNNiiK)", static_cast<int>(value.action), text(std::move(value.generation)),
                                                    text(std::move(value.patch)), text(std::move(value.digest)), text(std::move(value.document)),
                                                    text(std::move(value.text)), static_cast<int>(value.remote_only), static_cast<int>(value.rebuild),
                                                    static_cast<unsigned long long>(value.batch)));
  }
};
template <> struct py_backend::converter<migration::Reply> {
  static optional<migration::Reply> from(context_t& ctx, PyObject* value) {
    if(!PyTuple_Check(value) || PyTuple_GET_SIZE(value) != 5 || !PyBool_Check(PyTuple_GET_ITEM(value, 0)) || !PyLong_Check(PyTuple_GET_ITEM(value, 4)) ||
       PyBool_Check(PyTuple_GET_ITEM(value, 4)))
      return {};
    auto error = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 1));
    auto identity = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 2));
    auto digest = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 3));
    auto count = PyLong_AsUnsignedLongLong(PyTuple_GET_ITEM(value, 4));
    if(PyErr_Occurred()) {
      PyErr_Clear();
      return {};
    }
    if(!error || !identity || !digest) return {};
    return migration::Reply{PyTuple_GET_ITEM(value, 0) == Py_True, std::move(*error), std::move(*identity), std::move(*digest), count};
  }
};
template <> struct py_backend::converter<migration::Receipt> {
  static PyObject* to(context_t& ctx, migration::Receipt value) {
    return history_py_detail::checked(
        Py_BuildValue("(iNNiiiiiiiiiiii)", static_cast<int>(value.stage), converter<std::string>::to(ctx, std::move(value.record)),
                      converter<std::string>::to(ctx, std::move(value.error)), value.native_code, value.system, value.sqlite, value.cleanup,
                      static_cast<int>(value.journal), static_cast<int>(value.effects.recovered_guard), static_cast<int>(value.effects.recovered_marker),
                      static_cast<int>(value.effects.snapshot), static_cast<int>(value.effects.reservation), static_cast<int>(value.effects.seal),
                      static_cast<int>(value.effects.publication), static_cast<int>(value.effects.configuration)));
  }
};
}
