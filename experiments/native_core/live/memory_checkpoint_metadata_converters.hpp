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
}
