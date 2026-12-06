#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::persistence::archive::Query> {
  using Value = ::pal::native_v1::persistence::archive::Query;
  static optional<Value> from(context_t& ctx, PyObject* value) {
    using namespace ::pal::native_v1::persistence::archive;
    using catalog_py_detail::tuple;
    using catalog_py_detail::text;
    using catalog_py_detail::strings;
    if(!tuple(value, 4)) return {};
    auto incarnation = text(ctx, PyTuple_GET_ITEM(value, 0));
    auto* live = PyTuple_GET_ITEM(value, 1);
    auto compact = strings(ctx, PyTuple_GET_ITEM(value, 2));
    auto* batches = PyTuple_GET_ITEM(value, 3);
    if(!incarnation || !compact || !PyTuple_CheckExact(live) || !PyTuple_CheckExact(batches)) return {};
    Value out{std::move(*incarnation), {}, std::move(*compact), {}};
    out.live.reserve(PyTuple_GET_SIZE(live));
    for(Py_ssize_t i = 0; i < PyTuple_GET_SIZE(live); ++i) {
      auto* item = PyTuple_GET_ITEM(live, i);
      if(!tuple(item, 2)) return {};
      auto source = text(ctx, PyTuple_GET_ITEM(item, 0)), id = text(ctx, PyTuple_GET_ITEM(item, 1));
      if(!source || !id) return {};
      out.live.emplace_back(std::move(*source), std::move(*id));
    }
    out.batches.reserve(PyTuple_GET_SIZE(batches));
    for(Py_ssize_t i = 0; i < PyTuple_GET_SIZE(batches); ++i) {
      auto* item = PyTuple_GET_ITEM(batches, i);
      if(!tuple(item, 6)) return {};
      auto kind = text(ctx, PyTuple_GET_ITEM(item, 0)), state = text(ctx, PyTuple_GET_ITEM(item, 1));
      auto operation = text(ctx, PyTuple_GET_ITEM(item, 2)), source = text(ctx, PyTuple_GET_ITEM(item, 3));
      auto* target = PyTuple_GET_ITEM(item, 4);
      auto ids = strings(ctx, PyTuple_GET_ITEM(item, 5));
      if(!kind || (*kind != "compact" && *kind != "reset") || !state || (*state != "prepared" && *state != "committed") || !operation || !source || !ids)
        return {};
      std::optional<std::string> target_id;
      if(target != Py_None) {
        auto parsed = text(ctx, target);
        if(!parsed) return {};
        target_id = std::move(*parsed);
      }
      out.batches.push_back({*kind == "compact" ? Kind::compact : Kind::reset, *state == "prepared" ? State::prepared : State::committed, std::move(*operation),
                             std::move(*source), std::move(target_id), std::move(*ids)});
    }
    return out;
  }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::archive::Receipt> {
  static PyObject* to(context_t&, ::pal::native_v1::persistence::archive::Receipt value) {
    auto* rows = PyTuple_New(value.decisions.size());
    if(!rows) return nullptr;
    Py_ssize_t i = 0;
    for(auto decision : value.decisions) {
      auto* row = Py_BuildValue("(Ki)", static_cast<unsigned long long>(decision.index), static_cast<int>(decision.disposition));
      if(!row) {
        Py_DECREF(rows);
        return nullptr;
      }
      PyTuple_SET_ITEM(rows, i++, row);
    }
    return Py_BuildValue("(iN)", static_cast<int>(value.code), rows);
  }
};
}
