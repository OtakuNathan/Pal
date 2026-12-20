#define PY_SSIZE_T_CLEAN
#include <Python.h>
#include <pal_native/sidecar.hpp>
namespace {
namespace api = pal::native_v1::sidecar;
PyObject* unpack(PyObject*, PyObject* value) {
    char* p = nullptr;
    Py_ssize_t n{};
    if (PyBytes_AsStringAndSize(value, &p, &n) < 0)
        return nullptr;
    auto result =
        api::decode(api::w::view(reinterpret_cast<const std::uint8_t*>(p), static_cast<size_t>(n)));
    if (!result)
        return PyErr_Format(PyExc_ValueError, "invalid Portal request (%d)", int(result.error));
    auto r = std::move(result.value);
    return Py_BuildValue("(KKKy#)", static_cast<unsigned long long>(r.method),
                         static_cast<unsigned long long>(r.attachment),
                         static_cast<unsigned long long>(r.serial), r.body.data(),
                         static_cast<Py_ssize_t>(r.body.size()));
}
PyObject* respond(PyObject*, PyObject* args) {
    unsigned long long method, attachment, serial;
    int accepted{};
    const char* p;
    Py_ssize_t n;
    if (!PyArg_ParseTuple(args, "KKKpy#", &method, &attachment, &serial, &accepted, &p, &n))
        return nullptr;
    if (n > 1048576)
        return PyErr_Format(PyExc_ValueError, "sidecar reply too large");
    api::w::bytes frame;
    auto code = api::respond(frame, method, {attachment, serial, accepted != 0, std::string(p, n)});
    if (code != api::w::errc::ok)
        return PyErr_Format(PyExc_ValueError, "invalid Portal response (%d)", int(code));
    return PyBytes_FromStringAndSize(reinterpret_cast<const char*>(frame.data()), frame.size());
}
template <class Method> PyObject* peer_request(PyObject*, PyObject* args) {
    unsigned long long channel, serial;
    const char* data;
    Py_ssize_t length;
    if (!PyArg_ParseTuple(args, "KKy#", &channel, &serial, &data, &length))
        return nullptr;
    if (!channel || !serial || length > 1048576)
        return PyErr_Format(PyExc_ValueError, "invalid peer request");
    api::w::bytes frame;
    auto rc = api::rpc::encode_request<Method>(frame, api::limits, std::uint64_t(channel),
                                               std::uint64_t(serial), std::string(data, length));
    if (rc != api::w::errc::ok)
        return PyErr_Format(PyExc_ValueError, "invalid peer payload");
    return PyBytes_FromStringAndSize(reinterpret_cast<char const*>(frame.data()), frame.size());
}
PyObject* peer_receipt(PyObject*, PyObject* args) {
    unsigned long long channel, serial;
    const char* data;
    Py_ssize_t length;
    if (!PyArg_ParseTuple(args, "KKy#", &channel, &serial, &data, &length))
        return nullptr;
    auto result = api::read_reply(
        api::w::view(reinterpret_cast<std::uint8_t const*>(data), static_cast<std::size_t>(length)),
        api::Peer::id);
    if (!channel || !serial || !result || result.value.attachment != channel ||
        result.value.serial != serial)
        return PyErr_Format(PyExc_ValueError, "unmatched peer receipt");
    return Py_BuildValue("(Oy#)", result.value.accepted ? Py_True : Py_False,
                         result.value.body.data(),
                         static_cast<Py_ssize_t>(result.value.body.size()));
}
PyMethodDef methods[] = {{"acquire", peer_request<api::Acquire>, METH_VARARGS, nullptr},
                         {"peer_request", peer_request<api::Peer>, METH_VARARGS, nullptr},
                         {"peer_receipt", peer_receipt, METH_VARARGS, nullptr},
                         {"unpack", unpack, METH_O, nullptr},
                         {"respond", respond, METH_VARARGS, nullptr},
                         {nullptr, nullptr, 0, nullptr}};
PyModuleDef module = {PyModuleDef_HEAD_INIT,
                      "_pal_sidecar",
                      nullptr,
                      -1,
                      methods,
                      nullptr,
                      nullptr,
                      nullptr,
                      nullptr};
}
PyMODINIT_FUNC PyInit__pal_sidecar() {
    auto* m = PyModule_Create(&module);
    if (!m)
        return nullptr;
#define PAL_SIDECAR(name, id, bound)                                                               \
    if (PyModule_AddIntConstant(m, #name, id) < 0) {                                               \
        Py_DECREF(m);                                                                              \
        return nullptr;                                                                            \
    }
#include <pal_native/sidecar.def>
#undef PAL_SIDECAR
    return m;
}
