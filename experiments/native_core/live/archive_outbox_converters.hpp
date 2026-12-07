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
template <> struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::Stage> {
  using Value = ::pal::native_v1::persistence::archive_outbox::Stage;
  static optional<Value> from(context_t& ctx, PyObject* raw) {
    if(!catalog_py_detail::tuple(raw, 4)) return {};
    auto operation = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 0));
    auto* bytes = PyTuple_GET_ITEM(raw, 1);
    auto timestamp = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2));
    auto* ranges = PyTuple_GET_ITEM(raw, 3);
    if(!operation || !PyBytes_CheckExact(bytes) || !timestamp || !PyBool_Check(ranges)) return {};
    return Value{std::move(*operation), std::string(PyBytes_AS_STRING(bytes), static_cast<std::size_t>(PyBytes_GET_SIZE(bytes))), *timestamp,
                 ranges == Py_True};
  }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::ResetTarget> {
  using Value = ::pal::native_v1::persistence::archive_outbox::ResetTarget;
  static optional<Value> from(context_t& ctx, PyObject* raw) {
    if(!catalog_py_detail::tuple(raw, 3)) return {};
    auto operation = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 0));
    auto target = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 1));
    auto timestamp = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2));
    if(!operation || !target || !timestamp) return {};
    return Value{std::move(*operation), std::move(*target), *timestamp};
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
template <> struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::TaskReceipt> {
  using Value = ::pal::native_v1::persistence::archive_outbox::TaskReceipt;
  static PyObject* to(context_t& ctx, Value value) {
    using Receipt = ::pal::native_v1::persistence::archive_outbox::Receipt;
    using BatchReceipt = ::pal::native_v1::persistence::archive_range::BatchReceipt;
    return history_py_detail::checked(Py_BuildValue("(iNN)", static_cast<int>(value.stage), converter<Receipt>::to(ctx, value.outbox),
                                                    converter<BatchReceipt>::to(ctx, std::move(value.ranges))));
  }
};

template <> struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::CalendarTask> {
  using Value = ::pal::native_v1::persistence::archive_outbox::CalendarTask;
  static optional<Value> from(context_t& ctx, PyObject* raw) {
    using ::pal::native_v1::persistence::archive_range::Boundary;
    if(!catalog_py_detail::tuple(raw, 7)) return {};
    auto operation = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 0));
    auto predecessor = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 1));
    auto recorded = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 2));
    auto tz = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 3));
    auto timestamp = history_py_detail::integer(PyTuple_GET_ITEM(raw, 4));
    auto* dates = PyTuple_GET_ITEM(raw, 5);
    auto* parts = PyTuple_GET_ITEM(raw, 6);
    if(!operation || !predecessor || !recorded || !tz || !timestamp || !PyTuple_CheckExact(dates) || !PyTuple_CheckExact(parts)) return {};
    Value out{std::move(*operation), std::move(*predecessor), std::move(*recorded), std::move(*tz), *timestamp, {}, {}};
    out.row_days.reserve(PyTuple_GET_SIZE(dates));
    for(Py_ssize_t i = 0; i < PyTuple_GET_SIZE(dates); ++i) {
      auto day = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(dates, i));
      if(!day) return {};
      out.row_days.push_back(std::move(*day));
    }
    out.partitions.reserve(PyTuple_GET_SIZE(parts));
    for(Py_ssize_t i = 0; i < PyTuple_GET_SIZE(parts); ++i) {
      auto* raw_part = PyTuple_GET_ITEM(parts, i);
      if(!catalog_py_detail::tuple(raw_part, 2)) return {};
      auto day = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw_part, 0));
      auto* base = PyTuple_GET_ITEM(raw_part, 1);
      if(!day) return {};
      std::optional<Boundary> fresh;
      if(base != Py_None) {
        fresh = archive_range_py_detail::boundary(ctx, base);
        if(!fresh) return {};
      }
      out.partitions.push_back({std::move(*day), std::move(fresh)});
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

template <> struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::Checkpoint> {
  using Value = ::pal::native_v1::persistence::archive_outbox::Checkpoint;
  static optional<Value> from(context_t& ctx, PyObject* raw) {
    using catalog_py_detail::text;
    using catalog_py_detail::tuple;
    if(!tuple(raw, 3)) return {};
    auto incarnation = text(ctx, PyTuple_GET_ITEM(raw, 0));
    auto* live = PyTuple_GET_ITEM(raw, 1);
    auto ids = catalog_py_detail::strings(ctx, PyTuple_GET_ITEM(raw, 2));
    if(!incarnation || !PyTuple_CheckExact(live) || !ids) return {};
    Value out{std::move(*incarnation), {}, std::move(*ids)};
    out.live.reserve(PyTuple_GET_SIZE(live));
    for(Py_ssize_t i = 0; i < PyTuple_GET_SIZE(live); ++i) {
      auto* raw_key = PyTuple_GET_ITEM(live, i);
      if(!tuple(raw_key, 2)) return {};
      auto source = text(ctx, PyTuple_GET_ITEM(raw_key, 0));
      auto key = text(ctx, PyTuple_GET_ITEM(raw_key, 1));
      if(!source || !key) return {};
      out.live.emplace_back(std::move(*source), std::move(*key));
    }
    return out;
  }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::ExpectedRecord> {
  using Value = ::pal::native_v1::persistence::archive_outbox::ExpectedRecord;
  static optional<Value> from(context_t& ctx, PyObject* raw) {
    if(!catalog_py_detail::tuple(raw, 2)) return {};
    auto name = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 0));
    auto digest = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 1));
    if(!name || !digest) return {};
    return Value{std::move(*name), std::move(*digest)};
  }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::Promotion> {
  using Value = ::pal::native_v1::persistence::archive_outbox::Promotion;
  static optional<Value> from(context_t& ctx, PyObject* raw) {
    using namespace ::pal::native_v1::persistence::archive_outbox;
    if(!catalog_py_detail::tuple(raw, 3)) return {};
    auto expected = converter<ExpectedRecord>::from(ctx, PyTuple_GET_ITEM(raw, 0));
    auto checkpoint = converter<Checkpoint>::from(ctx, PyTuple_GET_ITEM(raw, 1));
    auto timestamp = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2));
    if(!expected || !checkpoint || !timestamp) return {};
    return Value{std::move(*expected), std::move(*checkpoint), *timestamp};
  }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::RevisionReceipt> {
  using Value = ::pal::native_v1::persistence::archive_outbox::RevisionReceipt;
  static PyObject* to(context_t& ctx, Value value) {
    using Receipt = ::pal::native_v1::persistence::archive_outbox::Receipt;
    return history_py_detail::checked(
        Py_BuildValue("(NN)", converter<Receipt>::to(ctx, value.receipt), converter<std::string>::to(ctx, std::move(value.digest))));
  }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::PlanReceipt> {
  using Value = ::pal::native_v1::persistence::archive_outbox::PlanReceipt;
  static PyObject* to(context_t& ctx, Value value) {
    using Receipt = ::pal::native_v1::persistence::archive_outbox::Receipt;
    using Text = converter<std::string>;
    object_ref entries(history_py_detail::checked(PyTuple_New(value.entries.size())), ref_policy::owned);
    for(std::size_t i = 0; i < value.entries.size(); ++i) {
      auto& entry = value.entries[i];
      object_ref stamps(history_py_detail::checked(PyTuple_New(entry.timestamps.size())), ref_policy::owned);
      for(std::size_t j = 0; j < entry.timestamps.size(); ++j)
        PyTuple_SET_ITEM(stamps.get(), j, entry.timestamps[j] ? Text::to(ctx, std::move(*entry.timestamps[j])) : Py_NewRef(Py_None));
      auto* payload = Py_NewRef(Py_None);
      if(entry.cold_payload) {
        Py_DECREF(payload);
        payload = history_py_detail::checked(PyBytes_FromStringAndSize(entry.cold_payload->data(), entry.cold_payload->size()));
        OPENSSL_cleanse(entry.cold_payload->data(), entry.cold_payload->size());
      }
      PyTuple_SET_ITEM(entries.get(), i,
                       history_py_detail::checked(Py_BuildValue("(NNNNiiOiNN)", Text::to(ctx, std::move(entry.name)), Text::to(ctx, std::move(entry.operation)),
                                                                Text::to(ctx, std::move(entry.timezone)), Text::to(ctx, std::move(entry.digest)),
                                                                static_cast<int>(entry.state), static_cast<int>(entry.mode), entry.planned ? Py_True : Py_False,
                                                                static_cast<int>(entry.disposition), stamps.release(), payload)));
    }
    return history_py_detail::checked(Py_BuildValue("(NN)", converter<Receipt>::to(ctx, value.receipt), entries.release()));
  }
};

}
