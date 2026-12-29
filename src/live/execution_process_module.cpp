#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "../execution/local_process.hpp"
namespace portal::pal_live {
namespace process = ::pal::native_v1::execution::local_process;
class LocalProcess final {
    process::LocalProcess owner_;

  public:
    explicit LocalProcess(std::string root) noexcept
        : owner_(::pal::native_v1::transfer::move(root)) {}
    unsigned start(process::Input request) noexcept {
        return owner_.start(::pal::native_v1::transfer::move(request));
    }
    process::Poll poll(unsigned cancel) noexcept {
        return owner_.poll(cancel);
    }
};
using ProcessInput = process::Input;
using ProcessPoll = process::Poll;
}
#define PORTAL_EXPORT_DEF "execution_process_export.def"
#include "portal_value_export.hpp"
#include "portal_image.hpp"

namespace portal::image {
namespace process = pal_live::process;
template <> struct Codec<process::Input> {
    static optional<process::Input> from(PyObject* row) noexcept {
        if (!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 4)
            return {};
        process::Input request;
        auto* args = PyTuple_GetItem(row, 0);
        if (!PyTuple_CheckExact(args))
            return {};
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(args); ++i) {
            auto arg = Codec<std::string>::from(PyTuple_GetItem(args, i));
            if (!arg)
                return {};
            request.argv.push_back(*::pal::native_v1::transfer::move(arg));
        }
        auto cwd = Codec<std::string>::from(PyTuple_GetItem(row, 1));
        auto* duration = PyTuple_GetItem(row, 2);
        if (!cwd || !PyLong_CheckExact(duration))
            return {};
        auto timeout = Codec<unsigned>::from(duration);
        if (!timeout)
            return {};
        request.cwd.assign(*::pal::native_v1::transfer::move(cwd));
        request.timeout = *timeout;
        auto* data = PyTuple_GetItem(row, 3);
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
        auto bytes = copy_bytes(std::exchange(value.data.bytes, {}), value.data.size);
        if (!bytes)
            return {};
        return receipt(::pal::native_v1::transfer::move(bytes), std::exchange(value.sha256, {}),
                       value.error);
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
            return receipt(poll.descriptor, poll.delay_ms, none());
        auto* value = &*poll.result;
        auto status = value->status ? Object(PyLong_FromLong(*value->status)) : none();
        if (!status)
            return {};
        auto result =
            receipt(value->error, value->started, ::pal::native_v1::transfer::move(status),
                    value->expired, value->cancelled, value->signalled,
                    std::exchange(value->out, {}), std::exchange(value->err, {}));
        if (!result)
            return {};
        return receipt(-1, -1, ::pal::native_v1::transfer::move(result));
    }
};
}
namespace {
const portal::image::Module definition{"_pal_execution_process", nullptr, 0};
}
PyMODINIT_FUNC PyInit__pal_execution_process() {
    return portal::image::create<portal::exports::LocalProcess>(
        portal::image::instantiate<&definition>(), [](PyObject* module) {
            return PyModule_AddIntConstant(module, "EXECUTION_PROCESS_VERSION", 1) == 0;
        });
}
