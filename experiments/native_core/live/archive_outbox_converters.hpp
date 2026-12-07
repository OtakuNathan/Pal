#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::NameQuery> {
  using Value = ::pal::native_v1::persistence::archive_outbox::NameQuery;
  static optional<Value> from(context_t& ctx, PyObject* raw) {
    if(!catalog_py_detail::tuple(raw, 2)) return {};
    auto root = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 0));
    auto name = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 1));
    if(!root || !name) return {};
    return Value{std::move(*root), std::move(*name)};
  }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::Write> {
  using Value = ::pal::native_v1::persistence::archive_outbox::Write;
  static optional<Value> from(context_t& ctx, PyObject* raw) {
    if(!catalog_py_detail::tuple(raw, 3)) return {};
    auto operation = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 0));
    auto* value = PyTuple_GET_ITEM(raw, 1);
    auto timestamp = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2));
    if(!operation || !PyBytes_CheckExact(value) || !timestamp) return {};
    return Value{std::move(*operation), std::string(PyBytes_AS_STRING(value), static_cast<std::size_t>(PyBytes_GET_SIZE(value))), *timestamp};
  }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::Receipt> {
  using Value = ::pal::native_v1::persistence::archive_outbox::Receipt;
  static PyObject* to(context_t&, Value value) {
    return history_py_detail::checked(Py_BuildValue("(iiii)", static_cast<int>(value.code), static_cast<int>(value.extent), value.system, value.cleanup));
  }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::Inventory> {
  using Value = ::pal::native_v1::persistence::archive_outbox::Inventory;
  static PyObject* to(context_t& ctx, Value value) {
    using Receipt = ::pal::native_v1::persistence::archive_outbox::Receipt;
    return history_py_detail::checked(Py_BuildValue("(NN)", converter<Receipt>::to(ctx, value.receipt), catalog_py_detail::strings_to(ctx, value.names)));
  }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::ReadReceipt> {
  using Value = ::pal::native_v1::persistence::archive_outbox::ReadReceipt;
  static PyObject* to(context_t& ctx, Value value) {
    using Receipt = ::pal::native_v1::persistence::archive_outbox::Receipt;
    object_ref records(history_py_detail::checked(PyTuple_New(value.records.size())), ref_policy::owned);
    for(std::size_t i = 0; i < value.records.size(); ++i) {
      auto& record = value.records[i];
      auto* payload = history_py_detail::checked(PyBytes_FromStringAndSize(record.plaintext.data(), record.plaintext.size()));
      OPENSSL_cleanse(record.plaintext.data(), record.plaintext.size());
      PyTuple_SET_ITEM(records.get(), i, history_py_detail::checked(Py_BuildValue("(NN)", converter<std::string>::to(ctx, std::move(record.name)), payload)));
    }
    return history_py_detail::checked(Py_BuildValue("(NN)", converter<Receipt>::to(ctx, value.receipt), records.release()));
  }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::Task> {
  using Value = ::pal::native_v1::persistence::archive_outbox::Task;
  static optional<Value> from(context_t& ctx, PyObject* raw) {
    if(!catalog_py_detail::tuple(raw, 5)) return {};
    auto operation = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 0));
    auto* predecessor = PyTuple_GET_ITEM(raw, 1);
    auto recorded = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 2));
    auto timestamp = history_py_detail::integer(PyTuple_GET_ITEM(raw, 3));
    auto partitions = archive_range_py_detail::partitions(ctx, PyTuple_GET_ITEM(raw, 4));
    if(!operation || !PyBytes_CheckExact(predecessor) || !recorded || !timestamp || !partitions) return {};
    return Value{std::move(*operation), std::string(PyBytes_AS_STRING(predecessor), static_cast<std::size_t>(PyBytes_GET_SIZE(predecessor))),
                 std::move(*recorded), *timestamp, std::move(*partitions)};
  }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::TaskReceipt> {
  using Value = ::pal::native_v1::persistence::archive_outbox::TaskReceipt;
  static PyObject* to(context_t& ctx, Value value) {
    using Receipt = ::pal::native_v1::persistence::archive_outbox::Receipt;
    using BatchReceipt = ::pal::native_v1::persistence::archive_range::BatchReceipt;
    return history_py_detail::checked(Py_BuildValue("(iNN)", static_cast<int>(value.stage), converter<Receipt>::to(ctx, value.outbox),
                                                    converter<BatchReceipt>::to(ctx, std::move(value.ranges))));
  }
};

template <> struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::DailyTask> {
  using Value = ::pal::native_v1::persistence::archive_outbox::DailyTask;
  static optional<Value> from(context_t& ctx, PyObject* raw) {
    using ::pal::native_v1::persistence::archive_range::Boundary;
    if(!catalog_py_detail::tuple(raw, 6)) return {};
    auto operation = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 0));
    auto* predecessor = PyTuple_GET_ITEM(raw, 1);
    auto recorded = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 2));
    auto tz = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 3));
    auto timestamp = history_py_detail::integer(PyTuple_GET_ITEM(raw, 4));
    auto* parts = PyTuple_GET_ITEM(raw, 5);
    if(!operation || !PyBytes_CheckExact(predecessor) || !recorded || !tz || !timestamp || !PyTuple_CheckExact(parts)) return {};
    Value out{std::move(*operation),
              std::string(PyBytes_AS_STRING(predecessor), static_cast<std::size_t>(PyBytes_GET_SIZE(predecessor))),
              std::move(*recorded),
              std::move(*tz),
              *timestamp,
              {}};
    out.partitions.reserve(PyTuple_GET_SIZE(parts));
    for(Py_ssize_t i = 0; i < PyTuple_GET_SIZE(parts); ++i) {
      auto* raw_part = PyTuple_GET_ITEM(parts, i);
      if(!catalog_py_detail::tuple(raw_part, 3)) return {};
      auto day = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw_part, 0));
      auto* base = PyTuple_GET_ITEM(raw_part, 1);
      auto* body = PyTuple_GET_ITEM(raw_part, 2);
      if(!day || !PyBytes_CheckExact(body)) return {};
      std::optional<Boundary> fresh;
      if(base != Py_None) {
        fresh = archive_range_py_detail::boundary(ctx, base);
        if(!fresh) return {};
      }
      out.partitions.push_back({std::move(*day), std::move(fresh), std::string(PyBytes_AS_STRING(body), static_cast<std::size_t>(PyBytes_GET_SIZE(body)))});
    }
    return out;
  }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::DailyReceipt> {
  using Value = ::pal::native_v1::persistence::archive_outbox::DailyReceipt;
  static PyObject* to(context_t& ctx, Value value) {
    using Receipt = ::pal::native_v1::persistence::archive_outbox::TaskReceipt;
    object_ref proofs(history_py_detail::checked(PyTuple_New(value.proofs.size())), ref_policy::owned);
    for(std::size_t i = 0; i < value.proofs.size(); ++i) {
      auto& part = value.proofs[i];
      PyTuple_SET_ITEM(proofs.get(), i,
                       history_py_detail::checked(Py_BuildValue(
                           "(NNKN)", converter<std::string>::to(ctx, std::move(part.day)), archive_range_py_detail::boundary_to(ctx, std::move(part.base)),
                           static_cast<unsigned long long>(part.size), converter<std::string>::to(ctx, std::move(part.digest)))));
    }
    return history_py_detail::checked(Py_BuildValue("(NN)", converter<Receipt>::to(ctx, std::move(value.receipt)), proofs.release()));
  }
};

}
