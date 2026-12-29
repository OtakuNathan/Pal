#define PY_SSIZE_T_CLEAN
#include <Python.h>
#include "../plugins/dreaming_image.hpp"
#include "python_object.hpp"
#include "python_arguments.hpp"
#include "../include/pal_native/interop/posix/symbol.hpp"
#include "../include/pal_native/interop/posix/loader/credit.hpp"
#include "../include/pal_native/transfer.hpp"
#include <optional>
#include <memory>
#include <sys/stat.h>
namespace {
using namespace pal::native_v1::dreaming;
using portal::image::Object;
namespace transfer = pal::native_v1::transfer;
constexpr auto tag = "pal.dreaming.v5";
PyObject* reply_text(std::string_view text) noexcept {
    if (text.size() > static_cast<std::size_t>(PY_SSIZE_T_MAX)) {
        PyErr_SetString(PyExc_OverflowError, "Dreaming reply too large");
        return nullptr;
    }
    return PyUnicode_FromStringAndSize(text.data(), static_cast<Py_ssize_t>(text.size()));
}
struct Mount {
    pal::native_v1::interop::Library handle;
    std::optional<Contract> contract;
    // The bound capsule pins Mount. Count physical calls under the GIL so a
    // concurrent release cannot unload the code while SQLite runs without it.
    std::size_t calls{};
    explicit Mount(std::string path) : handle(path.c_str(), RTLD_NOW | RTLD_LOCAL) {}
    Mount(Mount const&) = delete;
    Mount& operator=(Mount const&) = delete;
    bool close() noexcept {
        // A consumed loader credit with a surviving contract records a failed release.
        if (!handle)
            return !contract;
        if (!handle.close())
            return false;
        contract.reset();
        return true;
    }
    ~Mount() {
        if (!close()) {
            PyErr_SetString(PyExc_RuntimeError, "Dreaming image release failed");
            PyErr_WriteUnraisable(nullptr);
        }
    }
};
void release(PyObject* capsule) noexcept {
    std::unique_ptr<Mount> reclaim(static_cast<Mount*>(PyCapsule_GetPointer(capsule, tag)));
}
constexpr auto plan_tag = "pal.dreaming.batch.v5";
struct BoundPlan {
    Object owner;
    PlanOwner plan;
    void finish() noexcept {
        if (!plan)
            return;
        plan.reset();
        auto* mount = static_cast<Mount*>(PyCapsule_GetPointer(owner.get(), tag));
        --mount->calls;
        owner.reset();
    }
    ~BoundPlan() {
        finish();
    }
};
void release_plan(PyObject* capsule) noexcept {
    std::unique_ptr<BoundPlan> reclaim(
        static_cast<BoundPlan*>(PyCapsule_GetPointer(capsule, plan_tag)));
}
PyObject* step_plan(PyObject* capsule, PyObject* arg) noexcept {
    auto* bound = static_cast<BoundPlan*>(PyCapsule_GetPointer(capsule, plan_tag));
    if (!bound)
        return nullptr;
    if (arg == Py_None) {
        bound->finish();
        return ::portal::image::none().release();
    }
    if (!bound->plan) {
        PyErr_SetString(PyExc_RuntimeError, "Dreaming plan retired");
        return nullptr;
    }
    Py_ssize_t size{};
    auto* text = PyUnicode_AsUTF8AndSize(arg, &size);
    if (!text)
        return nullptr;
    // Pure receipt reduction. No I/O, callbacks or GIL handoff.
    auto* mount = static_cast<Mount*>(PyCapsule_GetPointer(bound->owner.get(), tag));
    if (!mount)
        return nullptr;
    auto result = mount->contract->resume(bound->plan.get(),
                                          std::string(text, static_cast<std::size_t>(size)));
    if (result.status != Status::ok) {
        PyErr_SetString(result.status == Status::invalid ? PyExc_ValueError : PyExc_RuntimeError,
                        result.text.c_str());
        return nullptr;
    }
    return reply_text(result.text);
}
PyObject* open_plan(PyObject* owner) noexcept {
    auto* mount = static_cast<Mount*>(PyCapsule_GetPointer(owner, tag));
    auto plan = mount->contract->plan();
    if (!plan)
        return PyErr_NoMemory();
    ++mount->calls;
    auto bound = ::pal::native_v1::storage::try_owner<BoundPlan>(portal::image::retain(owner),
                                                                 transfer::move(plan));
    if (!bound) {
        --mount->calls;
        return PyErr_NoMemory();
    }
    static constexpr PyMethodDef method{"resume", step_plan, METH_O, nullptr};
    return ::portal::image::bind<&method>(transfer::move(bound), plan_tag, release_plan).release();
}
constexpr auto pin_tag = "pal.dreaming.pin.v5";
struct BoundPin {
    Object owner;
    ReaderOwner pin;
    Receipt close() noexcept {
        if (!pin)
            return {Status::ok, {}};
        auto* mount = static_cast<Mount*>(PyCapsule_GetPointer(owner.get(), tag));
        auto result = mount->contract->close(pin.get());
        pin.reset();
        --mount->calls;
        owner.reset();
        return result;
    }
    ~BoundPin() {
        auto result = close();
        if (result.status != Status::ok) {
            PyErr_SetString(PyExc_RuntimeError, result.text.c_str());
            PyErr_WriteUnraisable(nullptr);
        }
    }
};
void release_pin(PyObject* capsule) noexcept {
    std::unique_ptr<BoundPin> reclaim(
        static_cast<BoundPin*>(PyCapsule_GetPointer(capsule, pin_tag)));
}
PyObject* close_pin(PyObject* capsule, PyObject*) noexcept {
    auto* bound = static_cast<BoundPin*>(PyCapsule_GetPointer(capsule, pin_tag));
    if (!bound)
        return nullptr;
    auto result = bound->close();
    if (result.status == Status::ok)
        return ::portal::image::none().release();
    PyErr_SetString(PyExc_RuntimeError, result.text.c_str());
    return nullptr;
}
PyObject* open_pin(PyObject* owner, std::string request) noexcept {
    auto* mount = static_cast<Mount*>(PyCapsule_GetPointer(owner, tag));
    ++mount->calls;
    auto* thread = PyEval_SaveThread();
    auto result = mount->contract->pin(transfer::move(request));
    PyEval_RestoreThread(thread);
    if (auto* failure = std::get_if<Receipt>(&result)) {
        --mount->calls;
        PyErr_SetString(failure->status == Status::invalid ? PyExc_ValueError : PyExc_RuntimeError,
                        failure->text.c_str());
        return nullptr;
    }
    auto bound = ::pal::native_v1::storage::try_owner<BoundPin>(
        portal::image::retain(owner), std::get<0>(transfer::move(result)));
    if (!bound) {
        --mount->calls;
        return PyErr_NoMemory();
    }
    static constexpr PyMethodDef method{"close", close_pin, METH_NOARGS, nullptr};
    return ::portal::image::bind<&method>(transfer::move(bound), pin_tag, release_pin).release();
}
PyObject* dispatch(PyObject* capsule, PyObject* args) noexcept {
    auto* mount = static_cast<Mount*>(PyCapsule_GetPointer(capsule, tag));
    if (!mount)
        return nullptr;
    namespace args_api = ::portal::image::arguments;
    if (!args_api::arity(args, 2))
        return nullptr;
    auto selected = args_api::integer(PyTuple_GetItem(args, 0));
    if (!selected)
        return nullptr;
    int action = *selected;
    auto* raw = PyTuple_GetItem(args, 1);
    auto body = args_api::text_or_bytes(raw);
    if (!body)
        return nullptr;
    if (action == 0) {
        if (mount->calls) {
            PyErr_SetString(PyExc_RuntimeError, "Dreaming generation busy");
            return nullptr;
        }
        if (!mount->close()) {
            PyErr_SetString(PyExc_RuntimeError, "Dreaming unload failed");
            return nullptr;
        }
        return ::portal::image::none().release();
    }
    if (!mount->handle) {
        PyErr_SetString(PyExc_RuntimeError, "Dreaming generation retired");
        return nullptr;
    }
    if (action == static_cast<int>(Action::plan))
        return open_plan(capsule);
    auto request = *transfer::move(body);
    if (action == static_cast<int>(Action::pin_candidate))
        return open_pin(capsule, transfer::move(request));
    auto invoke = mount->contract->invoke;
    ++mount->calls;
    auto* thread = PyEval_SaveThread();
    auto result = invoke(static_cast<Action>(action), transfer::move(request));
    PyEval_RestoreThread(thread);
    --mount->calls;
    if (result.status == Status::constraint) {
        auto* module = PyImport_ImportModule("sqlite3");
        if (!module)
            return nullptr;
        auto* type = PyObject_GetAttrString(module, "IntegrityError");
        Py_DECREF(module);
        if (type) {
            PyErr_SetString(type, result.text.c_str());
            Py_DECREF(type);
        }
        return nullptr;
    }
    if (result.status != Status::ok) {
        PyErr_SetString(result.status == Status::invalid ? PyExc_ValueError : PyExc_RuntimeError,
                        result.text.c_str());
        return nullptr;
    }
    return reply_text(result.text);
}
PyObject* open_image(PyObject*, PyObject*) noexcept {
    Dl_info source{};
    if (!dladdr(&tag, &source) || !source.dli_fname) {
        PyErr_SetString(PyExc_ImportError, "Missing Dreaming bundle");
        return nullptr;
    }
    std::string path = source.dli_fname;
    path.resize(path.rfind('/') + 1);
    path += "dreaming.so";
    struct stat info{};

    if (path.front() != '/' || lstat(path.c_str(), &info) || !S_ISREG(info.st_mode)) {
        PyErr_SetString(PyExc_ImportError, "Missing Dreaming image");
        return nullptr;
    }
    auto owner = ::pal::native_v1::storage::try_owner<Mount>(path);
    if (!owner)
        return PyErr_NoMemory();
    if (!owner->handle) {
        PyErr_SetString(PyExc_ImportError, "Missing Dreaming image");
        return nullptr;
    }
    Dl_info loaded{};
    auto entry = owner->handle.entry<Entry>("pal_dreaming_v5");
    auto* table = entry && pal::native_v1::interop::image_location(entry, &loaded) &&
                          loaded.dli_fname && path == loaded.dli_fname
                      ? entry()
                      : nullptr;
    if (!table || table->version != contract_version || table->size != sizeof(Contract) ||
        !table->invoke || !table->plan || !table->pin || !table->resume || !table->close) {
        PyErr_SetString(PyExc_ImportError, "Incompatible Dreaming image");
        return nullptr;
    }
    owner->contract.emplace(*table);
    static constexpr PyMethodDef invoke{"invoke", dispatch, METH_VARARGS, nullptr};
    return ::portal::image::bind<&invoke>(transfer::move(owner), tag, release).release();
}
constexpr std::array<PyMethodDef, 2> methods = {
    {{"open_image", open_image, METH_NOARGS, nullptr}, {nullptr, nullptr, 0, nullptr}}};
const portal::image::Module module{"_pal_dreaming", portal::image::abi::methods<&methods>()};
}
PyMODINIT_FUNC PyInit__pal_dreaming() {
    return portal::image::instantiate<&module>().release();
}
