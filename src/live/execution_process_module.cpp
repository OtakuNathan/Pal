#include "../execution/local_process.hpp"
namespace portal::pal_live {
namespace process = ::pal::native_v1::execution::local_process;
class LocalProcess final {
    process::LocalProcess owner_;

  public:
    explicit LocalProcess(std::string root) noexcept : owner_(std::move(root)) {}
    unsigned start(process::Input request) noexcept {
        return owner_.start(std::move(request));
    }
    process::Poll poll(unsigned cancel) noexcept {
        return owner_.poll(cancel);
    }
};
using ProcessInput = process::Input;
using ProcessPoll = process::Poll;
}
#define PORTAL_EXPORT_DEF "execution_process_export.def"
#include "portal/portal.h"
#include "portal_image.hpp"

namespace portal::image {
namespace process = pal_live::process;
template <> struct Codec<process::Input> {
    static optional<process::Input> from(PyObject* row) noexcept {
        if (!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 4)
            return {};
        process::Input request;
        auto* args = PyTuple_GET_ITEM(row, 0);
        if (!PyTuple_CheckExact(args))
            return {};
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(args); ++i) {
            auto arg = Codec<std::string>::from(PyTuple_GET_ITEM(args, i));
            if (!arg)
                return {};
            request.argv.push_back(std::move(*arg));
        }
        auto cwd = Codec<std::string>::from(PyTuple_GET_ITEM(row, 1));
        auto* duration = PyTuple_GET_ITEM(row, 2);
        if (!cwd || !PyLong_CheckExact(duration))
            return {};
        auto timeout = Codec<unsigned>::from(duration);
        if (!timeout)
            return {};
        request.cwd = std::move(*cwd);
        request.timeout = *timeout;
        auto* data = PyTuple_GET_ITEM(row, 3);
        if (data != Py_None) {
            if (!PyBytes_CheckExact(data))
                return {};
            request.input.emplace(PyBytes_AS_STRING(data), PyBytes_GET_SIZE(data));
        }
        return request;
    }
};
template <> struct Codec<process::Stream> {
    static Object to(process::Stream value) noexcept {
        if (value.data.size > static_cast<std::size_t>(PY_SSIZE_T_MAX))
            return Object(PyErr_NoMemory());
        Object bytes(PyBytes_FromStringAndSize(value.data.bytes.get(),
                                               static_cast<Py_ssize_t>(value.data.size)));
        if (!bytes)
            return {};
        return receipt(std::move(bytes), std::move(value.sha256), value.error);
    }
};
template <> struct Codec<bool> {
    static Object to(bool value) noexcept {
        return Object(PyBool_FromLong(value));
    }
};
template <> struct Codec<process::Poll> {
    static Object to(process::Poll poll) noexcept {
        if (!poll.result)
            return receipt(poll.descriptor, poll.delay_ms, Object(Py_NewRef(Py_None)));
        auto& value = *poll.result;
        Object status(value.status ? PyLong_FromLong(*value.status) : Py_NewRef(Py_None));
        if (!status)
            return {};
        auto result =
            receipt(value.error, value.started, std::move(status), value.expired, value.cancelled,
                    value.signalled, std::move(value.out), std::move(value.err));
        if (!result)
            return {};
        return receipt(-1, -1, std::move(result));
    }
};
}
namespace {
PyModuleDef definition = {PyModuleDef_HEAD_INIT,
                          "_pal_execution_process",
                          nullptr,
                          0,
                          nullptr,
                          nullptr,
                          nullptr,
                          nullptr,
                          nullptr};
}
PyMODINIT_FUNC PyInit__pal_execution_process() {
    return portal::image::create<portal::exports::LocalProcess>(&definition, [](PyObject* module) {
        return PyModule_AddIntConstant(module, "EXECUTION_PROCESS_VERSION", 1) == 0;
    });
}
