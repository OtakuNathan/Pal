#define PY_SSIZE_T_CLEAN
#include <Python.h>
#include <pal_native/sidecar.hpp>
#include <pal_native/interop/octets/character.hpp>
#include "python_object.hpp"
#include <cstring>
namespace {
using portal::image::Object;
using pal::native_v1::interop::octets;
namespace transfer = pal::native_v1::transfer;
namespace api = pal::native_v1::sidecar;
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
        PyErr_Format(PyExc_ValueError, "invalid Portal request (%d)", int(result.error));
        return nullptr;
    }
    auto r = transfer::move(result).value;
    auto body = wire_bytes(std::exchange(r.body, {}));
    if (!body)
        return nullptr;
    return Py_BuildValue("(KKKN)", static_cast<unsigned long long>(r.method),
                         static_cast<unsigned long long>(r.attachment),
                         static_cast<unsigned long long>(r.serial), body.release());
}
PyObject* respond(PyObject*, PyObject* args) {
    unsigned long long method, attachment, serial;
    int accepted{};
    const char* p;
    Py_ssize_t n;
    if (!PyArg_ParseTuple(args, "KKKpy#", &method, &attachment, &serial, &accepted, &p, &n))
        return nullptr;
    if (n > 1048576) {
        PyErr_Format(PyExc_ValueError, "sidecar reply too large");
        return nullptr;
    }
    api::w::bytes frame;
    auto code = api::respond(
        &frame, method,
        {attachment, serial, accepted != 0, std::string(p, static_cast<std::size_t>(n))});
    if (code != api::w::errc::ok) {
        PyErr_Format(PyExc_ValueError, "invalid Portal response (%d)", int(code));
        return nullptr;
    }
    return wire_bytes(transfer::move(frame)).release();
}
template <class Method> PyObject* peer_request(PyObject*, PyObject* args) {
    unsigned long long channel, serial;
    const char* data;
    Py_ssize_t length;
    if (!PyArg_ParseTuple(args, "KKy#", &channel, &serial, &data, &length))
        return nullptr;
    if (!channel || !serial || length > 1048576) {
        PyErr_Format(PyExc_ValueError, "invalid peer request");
        return nullptr;
    }
    api::w::bytes frame;
    auto rc = api::rpc::encode_request<Method>(frame, api::limits, std::uint64_t(channel),
                                               std::uint64_t(serial),
                                               std::string(data, static_cast<std::size_t>(length)));
    if (rc != api::w::errc::ok) {
        PyErr_Format(PyExc_ValueError, "invalid peer payload");
        return nullptr;
    }
    return wire_bytes(transfer::move(frame)).release();
}
PyObject* peer_receipt(PyObject*, PyObject* args) {
    unsigned long long channel, serial;
    const char* data;
    Py_ssize_t length;
    if (!PyArg_ParseTuple(args, "KKy#", &channel, &serial, &data, &length))
        return nullptr;
    auto result = api::read_reply(api::w::view(octets(data), static_cast<std::size_t>(length)),
                                  api::Peer::id);
    if (!channel || !serial || !result || result.value.attachment != channel ||
        result.value.serial != serial) {
        PyErr_Format(PyExc_ValueError, "unmatched peer receipt");
        return nullptr;
    }
    auto accepted = result.value.accepted;
    auto body = wire_bytes(transfer::move(result).value.body);
    if (!body)
        return nullptr;
    return Py_BuildValue("(NN)", PyBool_FromLong(accepted), body.release());
}
PyMethodDef methods[] = {{"acquire", peer_request<api::Acquire>, METH_VARARGS, nullptr},
                         {"peer_request", peer_request<api::Peer>, METH_VARARGS, nullptr},
                         {"peer_receipt", peer_receipt, METH_VARARGS, nullptr},
                         {"unpack", unpack, METH_O, nullptr},
                         {"respond", respond, METH_VARARGS, nullptr},
                         {nullptr, nullptr, 0, nullptr}};
portal::image::Module module{"_pal_sidecar", methods};
}
PyMODINIT_FUNC PyInit__pal_sidecar() {
    auto m = module.create();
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
