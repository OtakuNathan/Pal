#define PY_SSIZE_T_CLEAN
#include <Python.h>
#include <pal_native/sidecar.hpp>
#include <pal_native/interop/octets/character.hpp>
#include "python_arguments.hpp"
#include "python_receipts.hpp"
#include <cstring>
namespace {
using portal::image::Object;
using pal::native_v1::interop::octets;
namespace transfer = pal::native_v1::transfer;
namespace api = pal::native_v1::sidecar;
namespace arguments = portal::image::arguments;
// Match the unsigned-mask conversion of the original CPython K fields.
std::optional<unsigned long long> identifier(PyObject* value) noexcept {
#if PY_VERSION_HEX < 0x030e0000
    if (!PyLong_Check(value)) {
        PyErr_SetString(PyExc_TypeError, "expected an integer");
        return {};
    }
#endif
    auto id = PyLong_AsUnsignedLongLongMask(value);
    if (PyErr_Occurred())
        return {};
    return id;
}
struct PeerFrame {
    std::uint64_t channel, serial;
    std::string_view body;
};
std::optional<PeerFrame> peer_frame(PyObject* args) noexcept {
    if (!arguments::arity(args, 3))
        return {};
    auto channel = identifier(PyTuple_GetItem(args, 0));
    if (!channel)
        return {};
    auto serial = identifier(PyTuple_GetItem(args, 1));
    if (!serial)
        return {};
    auto data = arguments::bytes(PyTuple_GetItem(args, 2));
    if (!data)
        return {};
    return PeerFrame{*channel, *serial, *data};
}
template <class Payload> Object wire_bytes(Payload frame) {
    if (frame.size() > static_cast<std::size_t>(PY_SSIZE_T_MAX)) {
        PyErr_SetString(PyExc_OverflowError, "sidecar frame too large");
        return {};
    }
    Object result(PyBytes_FromStringAndSize(nullptr, static_cast<Py_ssize_t>(frame.size())));
    if (result && !frame.empty())
        std::memcpy(PyBytes_AsString(result.get()), frame.data(), frame.size());
    return result;
}
PyObject* unpack(PyObject*, PyObject* value) {
    char* p = nullptr;
    Py_ssize_t n{};
    if (PyBytes_AsStringAndSize(value, &p, &n) < 0)
        return nullptr;
    auto result = api::decode(api::w::view(octets(p), static_cast<size_t>(n)));
    if (!result) {
        PyErr_SetString(
            PyExc_ValueError,
            ("invalid Portal request (" + std::to_string(int(result.error)) + ")").c_str());
        return nullptr;
    }
    auto r = transfer::move(result).value;
    auto body = wire_bytes(std::exchange(r.body, {}));
    if (!body)
        return nullptr;
    return portal::image::receipt(r.method, r.attachment, r.serial, transfer::move(body)).release();
}
PyObject* respond(PyObject*, PyObject* args) {
    if (!arguments::arity(args, 5))
        return nullptr;
    auto method = identifier(PyTuple_GetItem(args, 0));
    if (!method)
        return nullptr;
    auto attachment = identifier(PyTuple_GetItem(args, 1));
    if (!attachment)
        return nullptr;
    auto serial = identifier(PyTuple_GetItem(args, 2));
    if (!serial)
        return nullptr;
    auto accepted = PyObject_IsTrue(PyTuple_GetItem(args, 3));
    if (accepted < 0)
        return nullptr;
    auto data = arguments::bytes(PyTuple_GetItem(args, 4));
    if (!data)
        return nullptr;
    if (data->size() > 1048576) {
        PyErr_SetString(PyExc_ValueError, "sidecar reply too large");
        return nullptr;
    }
    api::w::bytes frame;
    auto code =
        api::respond(&frame, *method, {*attachment, *serial, accepted != 0, std::string(*data)});
    if (code != api::w::errc::ok) {
        PyErr_SetString(PyExc_ValueError,
                        ("invalid Portal response (" + std::to_string(int(code)) + ")").c_str());
        return nullptr;
    }
    return wire_bytes(transfer::move(frame)).release();
}
template <class Method> PyObject* peer_request(PyObject*, PyObject* args) {
    auto data = peer_frame(args);
    if (!data)
        return nullptr;
    if (!data->channel || !data->serial || data->body.size() > 1048576) {
        PyErr_SetString(PyExc_ValueError, "invalid peer request");
        return nullptr;
    }
    api::w::bytes frame;
    auto rc = api::rpc::encode_request<Method>(frame, api::limits, data->channel, data->serial,
                                               std::string(data->body));
    if (rc != api::w::errc::ok) {
        PyErr_SetString(PyExc_ValueError, "invalid peer payload");
        return nullptr;
    }
    return wire_bytes(transfer::move(frame)).release();
}
PyObject* peer_receipt(PyObject*, PyObject* args) {
    auto data = peer_frame(args);
    if (!data)
        return nullptr;
    auto result =
        api::read_reply(api::w::view(octets(data->body.data()), data->body.size()), api::Peer::id);
    if (!data->channel || !data->serial || !result || result.value.attachment != data->channel ||
        result.value.serial != data->serial) {
        PyErr_SetString(PyExc_ValueError, "unmatched peer receipt");
        return nullptr;
    }
    auto accepted = result.value.accepted;
    auto body = wire_bytes(transfer::move(result).value.body);
    if (!body)
        return nullptr;
    return portal::image::receipt(Object(PyBool_FromLong(accepted)), transfer::move(body))
        .release();
}
constexpr std::array<PyMethodDef, 6> methods = {
    {{"acquire", peer_request<api::Acquire>, METH_VARARGS, nullptr},
     {"peer_request", peer_request<api::Peer>, METH_VARARGS, nullptr},
     {"peer_receipt", peer_receipt, METH_VARARGS, nullptr},
     {"unpack", unpack, METH_O, nullptr},
     {"respond", respond, METH_VARARGS, nullptr},
     {nullptr, nullptr, 0, nullptr}}};
const portal::image::Module module{"_pal_sidecar", portal::image::abi::methods<&methods>()};
}
PyMODINIT_FUNC PyInit__pal_sidecar() {
    auto m = portal::image::instantiate<&module>();
    if (!m)
        return nullptr;
#define PAL_SIDECAR(name, id, bound)                                                               \
    if (PyModule_AddIntConstant(m.get(), #name, id) < 0) {                                         \
        return nullptr;                                                                            \
    }
#include <pal_native/sidecar.def>
#undef PAL_SIDECAR
    return m.release();
}
