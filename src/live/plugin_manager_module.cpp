#include "../bootstrap/plugin_child.hpp"
#include <optional>
#include <Python.h>
#include <lease/lease.hpp>

namespace portal::pal_live {
namespace child = ::pal::native_v1::bootstrap::plugin_child;
namespace lifecycle = ::pal::native_v1::config::plugin_service;
using ManagerLaunch = child::Launch;
struct ManagerStatus {
    int error, descriptor;
    std::optional<int> status;
};
// The installed service attachment retains a single process capability.
// Readiness is a separate receipt from the service's PID/ABI health check.
// Never restart a process beneath its old tool or event bindings.
class PluginManager final {
    uv_loop_t loop_{};
    int init_;
    struct Inbox {
        mutable std::optional<child::Exit> value;
        void deliver(child::Exit receipt) const noexcept {
            value = receipt;
        }
    } inbox_;
    child::Child owner_;
    std::optional<int> result_;
    int collect() noexcept {
        if (init_ || result_)
            return init_;
        uv_run(&loop_, UV_RUN_NOWAIT);
        if (inbox_.value) {
            auto receipt = *inbox_.value;
            inbox_.value.reset();
            auto step = owner_.exited(receipt.generation, uv_now(&loop_));
            if (step.code != lifecycle::Code::ok)
                return UV_EPROTO;

            // The Hub must rebuild the complete attachment on failure. An old
            // projection never receives a replacement through this handle.
            if (step.action == lifecycle::Action::delay ||
                step.action == lifecycle::Action::unavailable) {
                if (owner_.stop(receipt.generation).action != lifecycle::Action::detached)
                    return UV_EPROTO;
            }
            uv_run(&loop_, UV_RUN_NOWAIT);
            // The facade can outlive retirement in Python cycles. The exit
            // receipt must release the loop and its backend descriptors now.
            if (int error = uv_loop_close(&loop_))
                return error;
            result_ = receipt.signal ? -receipt.signal : static_cast<int>(receipt.status);
        }
        return 0;
    }

  public:
    explicit PluginManager(unsigned abi) noexcept
        : init_(abi == 1 ? uv_loop_init(&loop_) : UV_EINVAL) {}
    PluginManager(PluginManager const&) = delete;
    PluginManager& operator=(PluginManager const&) = delete;
    ~PluginManager() {
        if (init_)
            return;
        if (owner_.pid()) {
            std::fputs("plugin Manager released before exit acknowledgement\n", stderr);
            if (int rc = stop(SIGKILL); rc && rc != UV_ESRCH)
                std::fprintf(stderr, "plugin Manager stop failed (%d)\n", rc);
            // Last-resort teardown only. The installed lifecycle normally collects
            // the exit first. No Python code can run from this private loop.
            Py_BEGIN_ALLOW_THREADS while (owner_.pid()) uv_run(&loop_, UV_RUN_ONCE);
            Py_END_ALLOW_THREADS
        }
        if (int rc = collect())
            std::fprintf(stderr, "plugin Manager join failed (%d)\n", rc);
        if (result_)
            return;
        if (int rc = uv_loop_close(&loop_))
            std::fprintf(stderr, "plugin Manager loop close failed (%d)\n", rc);
    }
    int start(ManagerLaunch launch) noexcept {
        if (init_)
            return init_;
        if (owner_.generation())
            return UV_EALREADY;
        launch.session_leader = true;
        auto step = owner_.launch();
        if (step.action != lifecycle::Action::spawn)
            return UV_EPROTO;
        int code = owner_.spawn(&loop_, step, std::move(launch),
                                [box = lease::access::make_ro<lease::access::shared>(std::as_const(
                                     inbox_))](child::Exit receipt) { box->deliver(receipt); });
        if (code) {
            uv_run(&loop_, UV_RUN_NOWAIT);
            return code;
        }
        return owner_.pid();
    }
    int confirm(unsigned pid) noexcept {
        if (auto code = collect())
            return code;
        if (!pid || pid != static_cast<unsigned>(owner_.pid()))
            return UV_ESRCH;
        if (owner_.admits(owner_.generation()))
            return 0;
        return owner_.authenticate(owner_.generation(), uv_now(&loop_)).action ==
                       lifecycle::Action::available
                   ? 0
                   : UV_EPROTO;
    }
    ManagerStatus observe() noexcept {
        int error = collect();
        return {error, error || result_ ? -1 : uv_backend_fd(&loop_), result_};
    }
    int stop(unsigned signal) noexcept {
        if (signal != SIGTERM && signal != SIGKILL)
            return UV_EINVAL;
        if (auto code = collect())
            return code;
        if (!owner_.pid())
            return UV_ESRCH;
        auto generation = owner_.generation();
        if (owner_.state() != lifecycle::S::Stopping &&
            owner_.stop(generation).action != lifecycle::Action::terminate)
            return UV_EPROTO;
        return owner_.terminate(generation, signal);
    }
};
}
#define PORTAL_EXPORT_DEF "plugin_manager_export.def"
#include "portal/portal.h"
#include "portal_image.hpp"
namespace portal::image {
template <> struct Codec<pal_live::ManagerLaunch> {
    static optional<pal_live::ManagerLaunch> from(PyObject* row) noexcept {
        if (!PyTuple_CheckExact(row) || (PyTuple_GET_SIZE(row) != 3 && PyTuple_GET_SIZE(row) != 4))
            return {};
        auto image = Codec<std::string>::from(PyTuple_GET_ITEM(row, 0));
        if (!image)
            return {};
        pal_live::ManagerLaunch spec;
        spec.image = std::move(*image);
        if (PyTuple_GET_SIZE(row) == 4) {
            auto* value = PyTuple_GET_ITEM(row, 3);
            if (!PyLong_CheckExact(value))
                return {};
            auto fd = PyLong_AsLong(value);
            if (fd < 3 || fd > std::numeric_limits<int>::max())
                return {};
            spec.private_fd = static_cast<int>(fd);
        }
        for (int i : {1, 2}) {
            auto* values = PyTuple_GET_ITEM(row, i);
            if (!PyTuple_CheckExact(values))
                return {};
            auto& output = i == 1 ? spec.arguments : spec.environment;
            for (Py_ssize_t j = 0; j < PyTuple_GET_SIZE(values); ++j) {
                auto value = Codec<std::string>::from(PyTuple_GET_ITEM(values, j));
                if (!value)
                    return {};
                output.push_back(std::move(*value));
            }
        }
        return spec;
    }
};
template <> struct Codec<pal_live::ManagerStatus> {
    static Object to(pal_live::ManagerStatus value) noexcept {
        return receipt(value.error, value.descriptor,
                       Object(value.status ? PyLong_FromLong(*value.status) : Py_NewRef(Py_None)));
    }
};
}
namespace {
PyModuleDef definition = {PyModuleDef_HEAD_INIT,
                          "_pal_plugin_manager",
                          nullptr,
                          0,
                          nullptr,
                          nullptr,
                          nullptr,
                          nullptr,
                          nullptr};
}
PyMODINIT_FUNC PyInit__pal_plugin_manager() {
    return portal::image::create<portal::exports::PluginManager>(&definition, [](PyObject* module) {
        return PyModule_AddIntConstant(module, "PLUGIN_MANAGER_VERSION", 1) == 0;
    });
}
