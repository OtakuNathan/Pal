#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::model::settings::Command> {
  using Value = ::pal::native_v1::model::settings::Command;
  static optional<Value> from(context_t& ctx, PyObject* value) {
    using namespace ::pal::native_v1::model::settings;
    using catalog_py_detail::text;
    if(!PyTuple_CheckExact(value) || PyTuple_GET_SIZE(value) < 2) return {};
    auto code = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
    if(!code) return {};
    auto count = PyTuple_GET_SIZE(value);
    if(*code == 0 && count == 2) {
      auto path = text(ctx, PyTuple_GET_ITEM(value, 1));
      if(!path) return {};
      return Value(Configure{std::move(*path)});
    }
    if((*code == 1 && count == 3) || (*code == 2 && count == 5)) {
      auto kind = history_py_detail::integer(PyTuple_GET_ITEM(value, 1));
      auto endpoint = text(ctx, PyTuple_GET_ITEM(value, 2));
      if(!kind || *kind > 2 || !endpoint) return {};
      Key key{static_cast<Kind>(*kind), std::move(*endpoint)};
      if(*code == 1) return Value(Read{std::move(key)});
      auto setting = text(ctx, PyTuple_GET_ITEM(value, 3));
      auto stamp = text(ctx, PyTuple_GET_ITEM(value, 4));
      if(!setting || !stamp) return {};
      return Value(Write{std::move(key), std::move(*setting), std::move(*stamp)});
    }
    if(*code == 3 && count == 5) {
      std::optional<std::string> expected;
      if(auto* raw = PyTuple_GET_ITEM(value, 1); raw != Py_None) {
        auto parsed = text(ctx, raw);
        if(!parsed) return {};
        expected.emplace(std::move(*parsed));
      }
      auto target = text(ctx, PyTuple_GET_ITEM(value, 2));
      auto effort = text(ctx, PyTuple_GET_ITEM(value, 3));
      auto stamp = text(ctx, PyTuple_GET_ITEM(value, 4));
      if(!target || !effort || !stamp) return {};
      return Value(Commit{std::move(expected), std::move(*target), std::move(*effort), std::move(*stamp)});
    }
    if(*code == 4 && count == 4) {
      auto* reads = PyTuple_GET_ITEM(value, 1);
      auto* writes = PyTuple_GET_ITEM(value, 2);
      auto stamp = text(ctx, PyTuple_GET_ITEM(value, 3));
      if(!PyTuple_CheckExact(reads) || !PyTuple_CheckExact(writes) || !stamp) return {};
      Batch batch{{}, {}, std::move(*stamp)};
      batch.expected.reserve(PyTuple_GET_SIZE(reads));
      batch.writes.reserve(PyTuple_GET_SIZE(writes));
      for(Py_ssize_t i = 0; i < PyTuple_GET_SIZE(reads); ++i) {
        auto* pair = PyTuple_GET_ITEM(reads, i);
        if(!catalog_py_detail::tuple(pair, 2)) return {};
        auto key = text(ctx, PyTuple_GET_ITEM(pair, 0));
        if(!key) return {};
        std::optional<std::string> expected;
        if(auto* raw = PyTuple_GET_ITEM(pair, 1); raw != Py_None) {
          auto parsed = text(ctx, raw);
          if(!parsed) return {};
          expected.emplace(std::move(*parsed));
        }
        batch.expected.push_back({std::move(*key), std::move(expected)});
      }
      for(Py_ssize_t i = 0; i < PyTuple_GET_SIZE(writes); ++i) {
        auto* pair = PyTuple_GET_ITEM(writes, i);
        if(!catalog_py_detail::tuple(pair, 2)) return {};
        auto key = text(ctx, PyTuple_GET_ITEM(pair, 0));
        auto setting = text(ctx, PyTuple_GET_ITEM(pair, 1));
        if(!key || !setting) return {};
        batch.writes.push_back({std::move(*key), std::move(*setting)});
      }
      return Value(std::move(batch));
    }
    return {};
  }
};
template <> struct py_backend::converter<::pal::native_v1::model::settings::Reply> {
  static PyObject* to(context_t& ctx, ::pal::native_v1::model::settings::Reply value) {
    auto* setting = value.value ? history_py_detail::checked(converter<std::string>::to(ctx, std::move(*value.value))) : Py_NewRef(Py_None);
    return history_py_detail::checked(
        Py_BuildValue("(iiiiN)", static_cast<int>(value.code), value.sqlite_code, value.cleanup_code, static_cast<int>(value.extent), setting));
  }
};
}
