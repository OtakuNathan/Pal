#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::persistence::memory_metadata::Query> {
  using Value = ::pal::native_v1::persistence::memory_metadata::Query;
  static optional<Value> from(context_t&, PyObject* value) {
    if(!PyBytes_CheckExact(value)) return {};
    auto size = PyBytes_GET_SIZE(value);
    if(size < 0 || static_cast<std::uint64_t>(size) > ::pal::native_v1::persistence::max_record) return {};
    auto* data = reinterpret_cast<unsigned char const*>(PyBytes_AS_STRING(value));
    return Value{{data, data + size}};
  }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::memory_metadata::Receipt> {
  static PyObject* to(context_t& ctx, ::pal::native_v1::persistence::memory_metadata::Receipt value) {
    using catalog_py_detail::strings_to;
    using Text = converter<std::string>;
    auto* records = PyTuple_New(value.receipts.size());
    if(!records) return nullptr;
    Py_ssize_t i = 0;
    for(auto& record : value.receipts) {
      auto* row = history_py_detail::checked(Py_BuildValue(
          "(NNKKNNNKNNNN)", Text::to(ctx, std::move(record.op_id)), Text::to(ctx, std::move(record.status)),
          static_cast<unsigned long long>(record.epoch_before), static_cast<unsigned long long>(record.epoch_after),
          Text::to(ctx, std::move(record.summary_source_id)), Text::to(ctx, std::move(record.source_stamp)), Text::to(ctx, std::move(record.successor_turn_id)),
          static_cast<unsigned long long>(record.successor_revision), strings_to(ctx, record.removed_turn_ids), strings_to(ctx, record.removed_result_refs),
          Text::to(ctx, std::move(record.cleanup_status)), Text::to(ctx, std::move(record.created_at))));
      if(!row) {
        Py_DECREF(records);
        return nullptr;
      }
      PyTuple_SET_ITEM(records, i++, row);
    }
    return history_py_detail::checked(Py_BuildValue("(iNKNN)", static_cast<int>(value.code), Text::to(ctx, std::move(value.field)),
                                                    static_cast<unsigned long long>(value.context_epoch), strings_to(ctx, value.background_ids), records));
  }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::memory_metadata::WriteQuery> {
  static optional<::pal::native_v1::persistence::memory_metadata::WriteQuery> from(context_t& ctx, PyObject* value) {
    using namespace ::pal::native_v1::persistence::memory_metadata;
    using namespace catalog_py_detail;
    if(!tuple(value, 3)) return {};
    auto epoch = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
    auto ids = strings(ctx, PyTuple_GET_ITEM(value, 1));
    auto* rows = PyTuple_GET_ITEM(value, 2);
    if(!epoch || !ids || !PyTuple_CheckExact(rows)) return {};
    WriteQuery query{*epoch, std::move(*ids), {}};
    query.receipts.reserve(PyTuple_GET_SIZE(rows));
    for(Py_ssize_t i = 0; i < PyTuple_GET_SIZE(rows); ++i) {
      auto* row = PyTuple_GET_ITEM(rows, i);
      if(!tuple(row, 12)) return {};
      auto op = text(ctx, PyTuple_GET_ITEM(row, 0)), status = text(ctx, PyTuple_GET_ITEM(row, 1));
      auto before = history_py_detail::integer(PyTuple_GET_ITEM(row, 2)), after = history_py_detail::integer(PyTuple_GET_ITEM(row, 3));
      auto summary = text(ctx, PyTuple_GET_ITEM(row, 4)), stamp = text(ctx, PyTuple_GET_ITEM(row, 5)), successor = text(ctx, PyTuple_GET_ITEM(row, 6));
      auto revision = history_py_detail::integer(PyTuple_GET_ITEM(row, 7));
      auto turns = strings(ctx, PyTuple_GET_ITEM(row, 8)), refs = strings(ctx, PyTuple_GET_ITEM(row, 9));
      auto cleanup = text(ctx, PyTuple_GET_ITEM(row, 10)), created = text(ctx, PyTuple_GET_ITEM(row, 11));
      if(!op || !status || !before || !after || !summary || !stamp || !successor || !revision || !turns || !refs || !cleanup || !created) return {};
      query.receipts.push_back({std::move(*op), std::move(*status), *before, *after, std::move(*summary), std::move(*stamp), std::move(*successor), *revision,
                                std::move(*turns), std::move(*refs), std::move(*cleanup), std::move(*created)});
    }
    return optional<WriteQuery>(std::move(query));
  }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::memory_metadata::Encoded> {
  static PyObject* to(context_t&, ::pal::native_v1::persistence::memory_metadata::Encoded value) {
    return history_py_detail::checked(
        Py_BuildValue("(iN)", static_cast<int>(value.code),
                      history_py_detail::checked(PyBytes_FromStringAndSize(reinterpret_cast<char const*>(value.bytes.data()), value.bytes.size()))));
  }
};

}
