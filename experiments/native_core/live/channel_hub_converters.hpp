#pragma once
namespace portal {
namespace channel_hub_py {
using namespace ::pal::native_v1::channel;
inline optional<HubAction> action(PyObject* value) {
  auto integer = history_py_detail::integer(value);
  if(!integer || *integer > static_cast<unsigned>(HubAction::RemoveComplete)) return {};
  return static_cast<HubAction>(*integer);
}
inline optional<HubSnapshot> snapshot(PyObject* value) {
  if(!catalog_py_detail::tuple(value, 5)) return {};
  auto state = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
  if(!state || *state > static_cast<unsigned>(HubState::Removing)) return {};
  for(int i = 1; i < 5; ++i)
    if(!PyBool_Check(PyTuple_GET_ITEM(value, i))) return {};
  return HubSnapshot{static_cast<HubState>(*state), PyTuple_GET_ITEM(value, 1) == Py_True, PyTuple_GET_ITEM(value, 2) == Py_True,
                     PyTuple_GET_ITEM(value, 3) == Py_True, PyTuple_GET_ITEM(value, 4) == Py_True};
}
}
template <> struct py_backend::converter<::pal::native_v1::channel::HubReduce> {
  using Value = ::pal::native_v1::channel::HubReduce;
  static optional<Value> from(context_t&, PyObject* value) {
    if(!catalog_py_detail::tuple(value, 3)) return {};
    auto snapshot = channel_hub_py::snapshot(PyTuple_GET_ITEM(value, 0));
    auto action = channel_hub_py::action(PyTuple_GET_ITEM(value, 1));
    if(!snapshot || !action || !PyBool_Check(PyTuple_GET_ITEM(value, 2))) return {};
    return Value{*snapshot, *action, PyTuple_GET_ITEM(value, 2) == Py_True};
  }
};
template <> struct py_backend::converter<::pal::native_v1::channel::HubPrepare> {
  using Value = ::pal::native_v1::channel::HubPrepare;
  static optional<Value> from(context_t&, PyObject* value) {
    if(!catalog_py_detail::tuple(value, 2)) return {};
    auto action = channel_hub_py::action(PyTuple_GET_ITEM(value, 0));
    if(!action || !PyBool_Check(PyTuple_GET_ITEM(value, 1))) return {};
    return Value{*action, PyTuple_GET_ITEM(value, 1) == Py_True};
  }
};
template <> struct py_backend::converter<::pal::native_v1::channel::HubSettle> {
  using Value = ::pal::native_v1::channel::HubSettle;
  static optional<Value> from(context_t&, PyObject* value) {
    if(!catalog_py_detail::tuple(value, 2)) return {};
    auto ticket = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
    if(!ticket || !*ticket || !PyBool_Check(PyTuple_GET_ITEM(value, 1))) return {};
    return Value{*ticket, PyTuple_GET_ITEM(value, 1) == Py_True};
  }
};
template <> struct py_backend::converter<::pal::native_v1::channel::HubReceipt> {
  static PyObject* to(context_t&, ::pal::native_v1::channel::HubReceipt value) {
    auto snapshot = value.value;
    return history_py_detail::checked(Py_BuildValue("(i(iOOOO)K)", static_cast<int>(value.code), static_cast<int>(snapshot.state),
                                                    snapshot.physical ? Py_True : Py_False, snapshot.transport ? Py_True : Py_False,
                                                    snapshot.published ? Py_True : Py_False, snapshot.intent ? Py_True : Py_False,
                                                    static_cast<unsigned long long>(value.ticket)));
  }
};
}
