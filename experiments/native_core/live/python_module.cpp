#include "live_session.hpp"

// Portal's generated native class namespace is nested in portal. Keep that
// adapter detail out of the actual transport and resident contracts.
namespace portal::pal_live {
class LiveSession {
public:
    LiveSession(unsigned users, unsigned events, bool owner_work, bool persistence_required)
        : session_(users, events, owner_work, persistence_required) {}
    int wake_fd() const { return session_.wake_fd(); }
    std::string post_user(std::string const& id, std::string const& text, std::string const& binding) {
        return session_.post_user(id, text, binding);
    }
    std::string offer_background(std::string const& turn, std::string const& ref) { return session_.offer_background(turn, ref); }
    std::string interrupt(std::string const& turn, std::string const& kind, std::string const& generation) {
        return session_.interrupt(turn, kind, generation);
    }
    std::string barrier(std::string const& name, bool enabled) { return session_.barrier(name, enabled); }
    std::string set_serving(bool enabled) { return session_.set_serving(enabled); }
    std::string schedule_timer(std::string const& ref, std::string const& delay) { return session_.schedule_timer(ref, delay); }
    bool cancel_timer(std::string const& ref) { return session_.cancel_timer(ref); }
    bool ack_timer(std::string const& ref) { return session_.ack_timer(ref); }
    bool notify_sources() { return session_.notify_sources(); }
    std::string post_owner_event(std::string const& ref, std::string const& kind) { return session_.post_owner_event(ref, kind); }
    bool complete_owner_work(std::string const& attempt, std::string const& result) { return session_.complete_owner_work(attempt, result); }
    std::string claim_control(std::string const& ref, std::string const& kind, std::string const& origin) { return session_.claim_control(ref, kind, origin); }
    std::string release_control(std::string const& ref, std::string const& kind) { return session_.release_control(ref, kind); }
    bool withdraw_control_claim(std::string const& ref) { return session_.withdraw_control_claim(ref); }
    std::string release_reset(std::string const& ref, bool committed) { return session_.release_reset(ref, committed); }
    std::string snapshot_json() const { return session_.snapshot_json(); }
    std::string drain_json() { return session_.drain_json(); }
    bool complete(std::string const& attempt, std::string const& result) { return session_.complete(attempt, result); }
    void request_stop() { session_.request_stop(); }
    std::string join_json() { return session_.join_json(); }
private:
    ::pal::native_v1::live::LiveSession session_;
};
}

#define PORTAL_EXPORT_DEF "live_export.def"
#include "portal/portal.h"
#include "portal/backends/python.h"

#include <exception>
#include <utility>

namespace {
struct ModuleState { portal::py_backend::export_context_t* context; };
int traverse(PyObject* module, visitproc visit, void* arg) {
    auto* state = static_cast<ModuleState*>(PyModule_GetState(module));
    return state && state->context ? state->context->traverse(visit, arg) : 0;
}
void free_module(void* raw) {
    auto* state = static_cast<ModuleState*>(PyModule_GetState(static_cast<PyObject*>(raw)));
    if (state) delete std::exchange(state->context, nullptr);
}
PyModuleDef definition = {PyModuleDef_HEAD_INIT, "_pal_native_resident", nullptr,
    sizeof(ModuleState), nullptr, nullptr, traverse, nullptr, free_module};
} // namespace

PyMODINIT_FUNC PyInit__pal_native_resident() {
    auto* object = PyModule_Create(&definition);
    if (!object) return nullptr;
    auto* state = static_cast<ModuleState*>(PyModule_GetState(object));
    if (!state) { Py_DECREF(object); PyErr_SetString(PyExc_RuntimeError, "native module state unavailable"); return nullptr; }
    try {
        portal::py_backend::module_t module(object, portal::py_backend::ref_policy::borrowed);
        state->context = new portal::py_backend::export_context_t(module);
        portal::exports::LiveSession::register_all(*state->context, module);
        if (PyModule_AddIntConstant(object, "CONTRACT_VERSION", 1) != 0) {
            Py_DECREF(object); return nullptr;
        }
        return object;
    } catch (portal::py_backend::python_error const& error) {
        Py_DECREF(object); error.restore(); return nullptr;
    } catch (std::exception const& error) {
        Py_DECREF(object); PyErr_SetString(PyExc_RuntimeError, error.what()); return nullptr;
    } catch (...) {
        Py_DECREF(object); PyErr_SetString(PyExc_RuntimeError, "native resident export failed"); return nullptr;
    }
}
