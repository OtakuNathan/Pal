#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::prompt::Manifest> {
  static optional<::pal::native_v1::prompt::Manifest> from(context_t& ctx, PyObject* value) {
    using namespace ::pal::native_v1::prompt;
    using namespace catalog_py_detail;
    if(!PyTuple_CheckExact(value)) return {};
    ::pal::native_v1::prompt::Manifest manifest;
    manifest.fragments.reserve(PyTuple_GET_SIZE(value));
    for(Py_ssize_t i = 0; i < PyTuple_GET_SIZE(value); ++i) {
      auto* entry = PyTuple_GET_ITEM(value, i);
      if(!tuple(entry, 9)) return {};
      std::array<std::string, 4> fields;
      for(unsigned j = 0; j < fields.size(); ++j) {
        auto field = text(ctx, PyTuple_GET_ITEM(entry, j));
        if(!field) return {};
        fields[j] = std::move(*field);
      }
      auto* p = PyTuple_GET_ITEM(entry, 4);
      auto* rp = PyTuple_GET_ITEM(entry, 5);
      if(!PyLong_CheckExact(p) || !PyLong_CheckExact(rp)) return {};
      int overflow = 0;
      auto priority = PyLong_AsLongLongAndOverflow(p, &overflow);
      if(overflow || PyErr_Occurred()) return {};
      auto reminder = PyLong_AsLongLongAndOverflow(rp, &overflow);
      if(overflow || PyErr_Occurred()) return {};
      std::array<bool, 3> flags{};
      for(unsigned j = 0; j < flags.size(); ++j) {
        auto* flag = PyTuple_GET_ITEM(entry, 6 + j);
        if(!PyBool_Check(flag)) return {};
        flags[j] = flag == Py_True;
      }
      manifest.fragments.push_back(
          {std::move(fields[0]), std::move(fields[1]), std::move(fields[2]), std::move(fields[3]), priority, reminder, flags[0], flags[1], flags[2]});
    }
    return optional<::pal::native_v1::prompt::Manifest>(std::move(manifest));
  }
};
template <> struct py_backend::converter<::pal::native_v1::prompt::Plan> {
  static PyObject* to(context_t& ctx, ::pal::native_v1::prompt::Plan const& plan) {
    py_backend::object_ref blocks(history_py_detail::checked(PyTuple_New(plan.blocks.size())), py_backend::ref_policy::owned);
    for(std::size_t i = 0; i < plan.blocks.size(); ++i) {
      auto const& b = plan.blocks[i];
      PyTuple_SET_ITEM(blocks.get(), i,
                       history_py_detail::checked(Py_BuildValue("(KiNN)", static_cast<unsigned long long>(b.ordinal), static_cast<int>(b.region),
                                                                history_py_detail::checked(converter<std::string>::to(ctx, b.id)),
                                                                history_py_detail::checked(converter<std::string>::to(ctx, b.title)))));
    }
    return history_py_detail::checked(Py_BuildValue("(iKN)", static_cast<int>(plan.code), static_cast<unsigned long long>(plan.ordinal), blocks.release()));
  }
};
template <> struct py_backend::converter<::pal::native_v1::prompt::RenderBlocks> {
  static optional<::pal::native_v1::prompt::RenderBlocks> from(context_t& ctx, PyObject* value) {
    using namespace catalog_py_detail;
    if(!PyTuple_CheckExact(value)) return {};
    ::pal::native_v1::prompt::RenderBlocks result;
    result.values.reserve(PyTuple_GET_SIZE(value));
    for(Py_ssize_t i = 0; i < PyTuple_GET_SIZE(value); ++i) {
      auto* row = PyTuple_GET_ITEM(value, i);
      if(!tuple(row, 3)) return {};
      auto id = text(ctx, PyTuple_GET_ITEM(row, 0)), tag = text(ctx, PyTuple_GET_ITEM(row, 1)), body = text(ctx, PyTuple_GET_ITEM(row, 2));
      if(!id || !tag || !body) return {};
      result.values.push_back({std::move(*id), std::move(*tag), std::move(*body)});
    }
    return optional<::pal::native_v1::prompt::RenderBlocks>(std::move(result));
  }
};
template <> struct py_backend::converter<::pal::native_v1::prompt::RenderGroups> {
  static optional<::pal::native_v1::prompt::RenderGroups> from(context_t& ctx, PyObject* value) {
    using namespace catalog_py_detail;
    if(!PyTuple_CheckExact(value)) return {};
    ::pal::native_v1::prompt::RenderGroups result;
    result.values.reserve(PyTuple_GET_SIZE(value));
    for(Py_ssize_t i = 0; i < PyTuple_GET_SIZE(value); ++i) {
      auto* row = PyTuple_GET_ITEM(value, i);
      if(!tuple(row, 2)) return {};
      auto tag = text(ctx, PyTuple_GET_ITEM(row, 0)), body = text(ctx, PyTuple_GET_ITEM(row, 1));
      if(!tag || !body) return {};
      result.values.push_back({std::move(*tag), std::move(*body)});
    }
    return optional<::pal::native_v1::prompt::RenderGroups>(std::move(result));
  }
  static PyObject* to(context_t& ctx, ::pal::native_v1::prompt::RenderGroups const& groups) {
    py_backend::object_ref out(history_py_detail::checked(PyTuple_New(groups.values.size())), py_backend::ref_policy::owned);
    for(std::size_t i = 0; i < groups.values.size(); ++i) {
      auto const& v = groups.values[i];
      PyTuple_SET_ITEM(out.get(), i,
                       history_py_detail::checked(Py_BuildValue("(NN)", history_py_detail::checked(converter<std::string>::to(ctx, v.tag)),
                                                                history_py_detail::checked(converter<std::string>::to(ctx, v.body)))));
    }
    return out.release();
  }
};
template <> struct py_backend::converter<::pal::native_v1::prompt::Rendered> {
  static PyObject* to(context_t& ctx, ::pal::native_v1::prompt::Rendered const& result) {
    return history_py_detail::checked(Py_BuildValue("(iKN)", static_cast<int>(result.code), static_cast<unsigned long long>(result.ordinal),
                                                    history_py_detail::checked(converter<std::string>::to(ctx, result.text))));
  }
};

}
