#pragma once
namespace portal {
namespace logical_py_detail {
namespace snap = ::pal::native_v1::execution::snapshots;
template <> struct Reader<snap::OwnerKind> {
  static std::optional<snap::OwnerKind> from(ContextT& c, PyObject* v) {
    auto n = read<std::uint64_t>(c, v);
    if(!n || *n < 1 || *n > 5) return {};
    return static_cast<snap::OwnerKind>(*n);
  }
};
template <> struct Reader<snap::LedgerNumber> {
  static std::optional<snap::LedgerNumber> from(ContextT& c, PyObject* v) {
    auto n = read<std::uint64_t>(c, v);
    if(!n) return {};
    return snap::LedgerNumber{*n};
  }
};
template <> struct Reader<snap::ClaimNumber> {
  static std::optional<snap::ClaimNumber> from(ContextT& c, PyObject* v) {
    auto n = read<std::uint64_t>(c, v);
    if(!n) return {};
    return snap::ClaimNumber{*n};
  }
};
template <> struct Reader<snap::Ref> {
  static std::optional<snap::Ref> from(ContextT& c, PyObject* v) {
    return aggregate<snap::Ref, std::string, std::string, std::string, std::uint64_t, std::string, std::string>(c, v);
  }
};
template <> struct Reader<snap::OwnerKey> {
  static std::optional<snap::OwnerKey> from(ContextT& c, PyObject* v) { return aggregate<snap::OwnerKey, snap::OwnerKind, std::string, std::string>(c, v); }
};
template <> struct Reader<snap::PendingKey> {
  static std::optional<snap::PendingKey> from(ContextT& c, PyObject* v) { return aggregate<snap::PendingKey, std::string, std::string>(c, v); }
};
template <> struct Reader<snap::OwnerUpdate> {
  static std::optional<snap::OwnerUpdate> from(ContextT& c, PyObject* v) { return aggregate<snap::OwnerUpdate, snap::OwnerKey, std::vector<snap::Ref>>(c, v); }
};
template <> struct Reader<snap::Transfer> {
  static std::optional<snap::Transfer> from(ContextT& c, PyObject* v) {
    return aggregate<snap::Transfer, std::vector<snap::OwnerUpdate>, std::vector<snap::OwnerKey>>(c, v);
  }
};
template <> struct Reader<snap::PendingUpdate> {
  static std::optional<snap::PendingUpdate> from(ContextT& c, PyObject* v) {
    return aggregate<snap::PendingUpdate, snap::PendingKey, std::vector<snap::Ref>>(c, v);
  }
};
template <> struct Reader<snap::PinRequest> {
  static std::optional<snap::PinRequest> from(ContextT& c, PyObject* v) { return aggregate<snap::PinRequest, std::string, std::string>(c, v); }
};
template <> struct Reader<snap::Settlement> {
  static std::optional<snap::Settlement> from(ContextT& c, PyObject* v) { return aggregate<snap::Settlement, snap::ClaimNumber, std::string, bool>(c, v); }
};
template <> struct Writer<snap::LedgerNumber> {
  static PyObject* to(ContextT& c, snap::LedgerNumber v) { return write(c, v.value); }
};
template <> struct Writer<snap::ClaimNumber> {
  static PyObject* to(ContextT& c, snap::ClaimNumber v) { return write(c, v.value); }
};
template <> struct Writer<snap::OwnerKind> {
  static PyObject* to(ContextT&, snap::OwnerKind v) { return PyLong_FromLong(static_cast<int>(v)); }
};
template <> struct Writer<snap::OwnerKey> {
  static PyObject* to(ContextT& c, snap::OwnerKey const& v) { return pack(c, v.kind, v.scope, v.turn); }
};
template <> struct Writer<snap::Ref> {
  static PyObject* to(ContextT& c, snap::Ref const& v) { return pack(c, v.id, v.path, v.digest, v.size, v.origin, v.coverage); }
};
template <> struct Writer<snap::Claim> {
  static PyObject* to(ContextT& c, snap::Claim const& v) { return pack(c, v.ticket, v.ref); }
};
}
namespace snapshot_py_detail {
using namespace ::pal::native_v1::execution::snapshots;
template <class C, class T> optional<Command> command(py_backend::context_t& c, PyObject* v) {
  auto value = logical_py_detail::read<T>(c, v);
  if(!value) return {};
  return optional<Command>(Command{C{std::move(*value)}});
}
template <class C> optional<Command> empty_command(PyObject* v) {
  if(v != Py_None) return {};
  return optional<Command>(Command{C{}});
}
}
template <> struct py_backend::converter<::pal::native_v1::execution::snapshots::LedgerNumber> {
  static optional<::pal::native_v1::execution::snapshots::LedgerNumber> from(context_t& c, PyObject* v) {
    auto value = logical_py_detail::read<::pal::native_v1::execution::snapshots::LedgerNumber>(c, v);
    if(!value) return {};
    return *value;
  }
};
template <> struct py_backend::converter<::pal::native_v1::execution::snapshots::Command> {
  static optional<::pal::native_v1::execution::snapshots::Command> from(context_t& c, PyObject* value) {
    using namespace snapshot_py_detail;
    if(!catalog_py_detail::tuple(value, 2)) return {};
    auto op = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
    if(!op) return {};
    auto* v = PyTuple_GET_ITEM(value, 1);
    switch(*op) {
    case 1:
      return command<Own, OwnerUpdate>(c, v);
    case 2:
      return command<TransferOwners, Transfer>(c, v);
    case 3:
      return command<Retain, PendingUpdate>(c, v);
    case 4:
      return command<Release, OwnerKey>(c, v);
    case 5:
      return command<FinishDelivery, PendingKey>(c, v);
    case 6:
      return command<FinishRefs, std::vector<std::string>>(c, v);
    case 7:
      return command<PinHistory, PinRequest>(c, v);
    case 8:
      return command<LoanRequest, std::string>(c, v);
    case 9:
      return command<FinishTurn, std::string>(c, v);
    case 10:
      return command<DropHistory, std::string>(c, v);
    case 11:
      return empty_command<DetachHistories>(v);
    case 12:
      return empty_command<ResetTransient>(v);
    case 13:
      return empty_command<DiscardPending>(v);
    case 14:
      return command<Restore, std::vector<Ref>>(c, v);
    case 15:
      return empty_command<FinishRestore>(v);
    case 16:
      return empty_command<Disable>(v);
    case 17:
      return command<Lookup, std::string>(c, v);
    case 18:
      return empty_command<References>(v);
    case 19:
      return empty_command<ClaimReap>(v);
    case 20:
      return command<Settle, Settlement>(c, v);
    case 21:
      return empty_command<IsConservative>(v);
    case 22:
      return command<PublishCapture, PendingUpdate>(c, v);
    case 23:
      return command<RecoverOwner, OwnerUpdate>(c, v);
    case 24:
      return command<ExtendOwner, OwnerUpdate>(c, v);
    default:
      return {};
    }
  }
};
template <class T> struct py_backend::converter<::pal::native_v1::execution::snapshots::Receipt<T>> {
  static PyObject* to(context_t& c, ::pal::native_v1::execution::snapshots::Receipt<T> const& v) {
    using namespace ::pal::native_v1::execution::snapshots;
    if(v.code != Code::ok) return history_py_detail::checked(Py_BuildValue("(iO)", static_cast<int>(v.code), Py_None));
    return history_py_detail::checked(Py_BuildValue("(iN)", static_cast<int>(v.code), history_py_detail::checked(logical_py_detail::write(c, v.value))));
  }
};
template <> struct py_backend::converter<::pal::native_v1::execution::snapshots::Response> {
  static PyObject* to(context_t& c, ::pal::native_v1::execution::snapshots::Response const& v) {
    return std::visit(
        [&](auto const& item) -> PyObject* {
          using T = std::remove_cvref_t<decltype(item)>;
          if constexpr(std::is_same_v<T, std::monostate>) return history_py_detail::checked(Py_BuildValue("(iiO)", static_cast<int>(v.code), 0, Py_None));
          else
            return history_py_detail::checked(Py_BuildValue("(iiN)", static_cast<int>(v.code), static_cast<int>(v.value.index()),
                                                            history_py_detail::checked(logical_py_detail::write(c, item))));
        },
        v.value);
  }
};
}
