#include "edge_owner.hpp"
#include "../demo/demo_input.hpp"
#include "../detail/effect_wire.hpp"

#include <array>
#include <atomic>
#include <initializer_list>
#include <limits>
#include <memory>
#include <string_view>
#include <type_traits>
#include <utility>

#include "portal/backends/python_api.h"

namespace pal::native_v1::edge {
struct SessionRelease {
    void operator()(PyObject* value) const noexcept {
        Py_DECREF(value);
    }
};
using SessionHandle = std::unique_ptr<PyObject, SessionRelease>;
struct GenerationId {
    std::uint64_t value;
};
}

#define PORTAL_IMPORT_DEF "pal_native_edge_import.def"
#define PORTAL_EXPORT_DEF "pal_native_gate_export.def"
#include "portal/portal.h"
#include "portal/backends/python.h"

// The pinned backend has no bool converter. Gate decisions must be Python bools.
// Keep native generation IDs at full width.
namespace portal {
template <> struct py_backend::converter<pal::native_v1::edge::SessionHandle> {
    static optional<pal::native_v1::edge::SessionHandle> from(context_t&, PyObject* value) {
        if (!value || value == Py_None)
            return {};
        return optional<pal::native_v1::edge::SessionHandle>(
            pal::native_v1::edge::SessionHandle(Py_NewRef(value)));
    }
};
template <> struct py_backend::converter<bool> {
    static PyObject* to(context_t&, bool accepted) noexcept {
        return PyBool_FromLong(accepted);
    }
};
template <> struct py_backend::converter<pal::native_v1::edge::GenerationId> {
    static PyObject* to(context_t&, pal::native_v1::edge::GenerationId generation) {
        auto* value = PyLong_FromUnsignedLongLong(generation.value);
        if (!value)
            throw py_backend::python_error("cannot convert native generation");
        return value;
    }
};
} // namespace portal

namespace pal::native_v1::edge {
namespace {

using Backend = portal::py_backend;
using Session = portal::Session<Backend::context_t>;
using wire::quote;
using wire::join;
using wire::tag;
using wire::close_point;
using namespace std::string_view_literals;

std::string launch_config(OwnerConfig const& c) {
    return join('{', '}',
                {
                    "\"script\":" + quote(demo::script_name(c.corpus.selection.script)),
                    "\"wire\":" + quote(demo::wire_name(c.corpus.selection.wire)),
                    "\"corpus_file\":" + quote(c.corpus.file.string()),
                    "\"corpus_sha256\":" + quote(c.corpus.sha256),
                    "\"recovery_root\":" + quote(c.recovery_root.string()),
                    "\"evidence_dir\":" + quote(c.evidence_dir.string()),
                    "\"capacity\":" + std::to_string(c.capacity),
                    c.resume ? "\"resume\":true" : "\"resume\":false",
                });
}

// CPython calls here are strictly for runtime bootstrap and diagnostic translation.
// Session and callback traffic use the declarations in the two Portal .def files.
std::string python_diagnostic(std::string message) {
    PyObject *type = nullptr, *value = nullptr, *traceback = nullptr;
    PyErr_Fetch(&type, &value, &traceback);
    if (type) {
        PyErr_NormalizeException(&type, &value, &traceback);
        Backend::object_ref type_ref(type, Backend::ref_policy::owned);
        Backend::object_ref value_ref(value, Backend::ref_policy::owned);
        Backend::object_ref traceback_ref(traceback, Backend::ref_policy::owned);
        Backend::object_ref detail(value ? PyObject_Str(value) : nullptr,
                                   Backend::ref_policy::owned);
        if (detail) {
            if (auto const* utf8 = PyUnicode_AsUTF8(detail.get()))
                message += ": " + std::string(utf8);
        }
        PyErr_Clear();
    }
    return message;
}

template <class Call> decltype(auto) portal_call(Call call) {
    try {
        return std::move(call)();
    } catch (Backend::python_error const& error) {
        error.restore();
        // Do not let a Portal exception retaining PyObject references escape the
        // owner thread or outlive interpreter finalization.
        throw std::runtime_error(python_diagnostic(error.what()));
    } catch (std::exception const& error) {
        if (PyErr_Occurred())
            throw std::runtime_error(python_diagnostic(error.what()));
        throw;
    }
}

void initialize_python() {
    PyConfig config;
    PyConfig_InitPythonConfig(&config);
    config.use_environment = 0;
    config.safe_path = 1;
    config.install_signal_handlers = 0;
    config.write_bytecode = 0;
    auto status =
        PyConfig_SetBytesString(&config, &config.program_name, PAL_NATIVE_PYTHON_EXECUTABLE);
    if (!PyStatus_Exception(status))
        status = Py_InitializeFromConfig(&config);
    PyConfig_Clear(&config);
    if (PyStatus_Exception(status)) {
        throw std::runtime_error(
            std::string("cannot initialize embedded Python: ") +
            (status.err_msg ? status.err_msg : "unknown initialization error"));
    }
}

void add_session_paths() {
    auto* path = PySys_GetObject("path"); // borrowed
    for (auto const* dir : {PAL_NATIVE_SOURCE_DIR "/evidence", PAL_NATIVE_SOURCE_DIR "/corpus",
                            PAL_NATIVE_SOURCE_DIR "/edge"}) {
        Backend::object_ref item(PyUnicode_DecodeFSDefault(dir), Backend::ref_policy::owned);
        if (!path || !item || PyList_Insert(path, 0, item.get()) < 0) {
            throw std::runtime_error(python_diagnostic("cannot configure native session imports"));
        }
    }
}

// Portal's static Python callable type is process-scoped. A restart therefore
// opens a new interpreter in a new process, not a second one after finalization.
std::atomic_flag interpreter_claimed;

enum class Method : std::size_t {
    call_json,
    cancel,
    observe,
    seal_cut,
    checkpoint,
    finish,
    abort,
    shutdown,
    count
};

using SessionSymbols = portal::import_symbols::Session;

template <class Symbol> Backend::context_t import_method(PyObject* type) {
    auto context = portal::import_from<Symbol, Backend::context_t>(type);
    if (!PyCallable_Check(context.callable())) {
        throw std::runtime_error(std::string("Portal Session member is not callable: ") +
                                 Symbol::symbol_name());
    }
    return context;
}

class PortalOwner final : public Owner {
  public:
    explicit PortalOwner(OwnerConfig config) : config_(std::move(config)) {}

    void boot(GatePort& gates) override {
        if (interpreter_claimed.test_and_set()) {
            throw std::runtime_error("this process has already claimed a Portal interpreter");
        }
        if (Py_IsInitialized())
            throw std::runtime_error("refusing an existing Python runtime");
        initialize_python();
        initialized_ = true;
        add_session_paths();
        portal_call([&] {
            auto type = portal::import_from<SessionSymbols, Backend::context_t>("pal_native_edge");
            auto* cls = type.callable();
            // The Portal Python backend invokes a class's unbound function with
            // the delegate's receiver as its first argument. Resolve once at boot.
            methods_ = {
                import_method<SessionSymbols::call_json>(cls),
                import_method<SessionSymbols::cancel_generation>(cls),
                import_method<SessionSymbols::observe_resident>(cls),
                import_method<SessionSymbols::seal_restart_cut>(cls),
                import_method<SessionSymbols::checkpoint_json>(cls),
                import_method<SessionSymbols::finish>(cls),
                import_method<SessionSymbols::abort>(cls),
                import_method<SessionSymbols::shutdown>(cls),
            };
            auto factory = portal::import_from<portal::import_symbols::open_session,
                                               Backend::import_context_t>("pal_native_edge");
            auto arrive = [&gates](std::string name) -> bool {
                using enum Gate;
                return gates.arrive(tag<Gate>(name, {{"model_stream_open", model_stream_open},
                                                     {"first_tool_in_flight", first_tool_in_flight},
                                                     {"accepted_round_saved", accepted_round_saved},
                                                     {"delivery_pending", delivery_pending}}));
            };
            auto handle = portal::call_open_session(factory, launch_config(config_), arrive);
            session_.emplace(context_,
                             Session::object_t(handle.release(), Backend::ref_policy::owned));
        });
    }

    Point open(Open const& op, Ticket const& t) override {
        round_ = 1;
        return call_effect(op, t);
    }
    Point open_background(OpenBackground const& op, Ticket const& t) override {
        round_ = 1;
        return call_effect(op, t);
    }
    Preflight::Result preflight(Preflight const& op, Ticket const& t) override {
        return call_effect(op, t);
    }
    Merged interject(Interject const& op, Ticket const& t) override {
        return call_effect(op, t);
    }
    Generate::Result generate(Generate const& op, Ticket const& t) override {
        return call_effect(op, t);
    }
    Accept::Result accept(Accept const& op, Ticket const& t) override {
        return call_effect(op, t);
    }
    RecordedResult invoke(Invoke const& op, Ticket const& t) override {
        return call_effect(op, t);
    }
    Point seal_round(SealRound const& op, Ticket const& t) override {
        auto result = call_effect(op, t);
        // Wire ordinal only; the resident decides the next operation.
        if (std::holds_alternative<BatchRef>(op.round)) {
            if (round_ == std::numeric_limits<std::uint64_t>::max())
                throw OwnerFault({FaultKind::schema, Extent::uncertain, "round overflow"});
            ++round_;
        }
        return result;
    }
    UpdatePresented present_update(PresentUpdate const& op, Ticket const& t) override {
        return call_effect(op, t);
    }
    Reply::Result reply(Reply const& op, Ticket const& t) override {
        return call_effect(op, t);
    }
    CloseReceipt close_turn(CloseTurn const& op, Ticket const& t) override {
        return call_effect(op, t);
    }

    void cancel_generation(Lease const& lease) override {
        session_call(Method::cancel,
                     [&] { session_->cancel_generation(GenerationId{lease.generation}); });
    }
    void observe_resident(std::string const& fields) override {
        session_call(Method::observe, [&] { session_->observe_resident(fields); });
    }
    void seal_restart_cut() override {
        session_call(Method::seal_cut, [&] { session_->seal_restart_cut(); });
    }
    ClosePoint checkpoint(std::string const& reason) override {
        return close_point(
            session_call(Method::checkpoint, [&] { return session_->checkpoint_json(reason); }));
    }
    void finish_evidence() override {
        session_call(Method::finish, [&] { session_->finish(); });
    }
    void abort_evidence(std::string const& reason) noexcept override {
        best_effort(Method::abort, [&] { session_->abort(reason); });
    }
    void shutdown() noexcept override {
        best_effort(Method::shutdown, [&] { session_->shutdown(); });
        if (initialized_) {
            session_.reset();
            context_.set_callable(nullptr);
            for (auto& method : methods_)
                method.set_callable(nullptr);
            Py_FinalizeEx();
            initialized_ = false;
        }
    }

  private:
    template <class Call>
    auto session_call(Method method, Call call) -> std::invoke_result_t<Call> {
        context_.set_callable(methods_[static_cast<std::size_t>(method)].callable());
        return portal_call(std::move(call));
    }
    template <class Op> typename Op::Result call_effect(Op const& op, Ticket const& ticket) {
        try {
            auto encoded = wire::encode(op, ticket, round_, wire::EffectWireContract::legacy_edge);
            auto terminal = session_call(Method::call_json, [&] {
                return session_->call_json(std::string(encoded.operation), encoded.arguments);
            });
            return wire::decode_result(
                op, wire::parse_terminal(terminal, std::is_same_v<Op, CloseTurn> ? "close" : "ok"));
        } catch (wire::WireFault const& error) {
            throw OwnerFault(error.fault);
        }
    }

    template <class Call> void best_effort(Method method, Call call) noexcept {
        if (!session_)
            return;
        try {
            session_call(method, std::move(call));
        } catch (...) {
        }
    }

    OwnerConfig config_;
    Backend::context_t context_;
    std::array<Backend::context_t, static_cast<std::size_t>(Method::count)> methods_;
    std::optional<Session> session_;
    std::uint64_t round_ = 1;
    bool initialized_ = false;
};

} // namespace

std::unique_ptr<Owner> open_pinned_portal_owner(OwnerConfig config) {
    return std::make_unique<PortalOwner>(std::move(config));
}

} // namespace pal::native_v1::edge
