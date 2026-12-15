#include "facet_read_window.hpp"

namespace portal::pal_live {
namespace logical = ::pal::native_v1::execution::logical;
using Turn = logical::Turn;
using Line = logical::Line;
using ContextResult = logical::Receipt<logical::Context>;
using GrantResult = logical::Receipt<std::optional<logical::Grant>>;
using SnapshotResult = logical::Receipt<std::optional<logical::Snapshot>>;
using Evidence = std::optional<logical::Delivery>;
using ClaimReceipt = logical::Receipt<mutation::Claimed>;
using EffectReceipt = logical::Receipt<exec::file_commit::Result>;
using Visible = std::optional<std::set<std::string, std::less<>>>;

// One instance per facet lifetime, serialized by its interpreter. No
// callbacks, I/O, global registry or worker handoff during a store operation.
class FileAuthority {
    std::string scope_;
    logical::Store store_;
    FilePort port_{lease::access::make_rw(store_)};
    lease::access::shared_access<FilePort> route_{lease::access::make_ro(port_)};
    std::map<unsigned, std::unique_ptr<FileJob<ReadReceipt>>> reads_;
    std::map<unsigned, std::unique_ptr<FileJob<MutationReceipt>>> changes_;
    mutation::Intents intents_;
    std::map<unsigned, exec::file_cancellation::Control> helpers_;
    // Reserved before dispatch. Conversion of the much larger plan can
    // fail after replacement. Keep independent physical facts until ACK.
    std::map<unsigned, exec::file_commit::Result> effects_;
    std::unique_ptr<FacetReadWindow> window_;
    unsigned serial_ = 0;
    auto pending() const noexcept {
        return reads_.size() + effects_.size() + (window_ && window_->ticket);
    }
    template <class Jobs, class Input>
    FileTicket submit(Jobs& jobs, Input input, std::optional<SourceReceipt> joined = {}) noexcept {
        if (pending() >= 32)
            return {logical::Code::full};
        if (serial_ == std::numeric_limits<unsigned>::max())
            return {logical::Code::overflow};
        using Job = typename Jobs::mapped_type::element_type;
        auto job = std::unique_ptr<Job>(new (std::nothrow) Job);
        if (!job)
            return {logical::Code::allocation_failed};
        auto ticket = job->start(++serial_, std::move(input), route_, std::move(joined));
        if (ticket.id)
            jobs.emplace(ticket.id, std::move(job));
        return ticket;
    }

  public:
    explicit FileAuthority(std::string scope) noexcept : scope_(std::move(scope)) {}
    ContextResult begin(std::string input, Turn retention) noexcept {
        if (port_->retired())
            return {logical::Code::closed};
        if (window_ && window_->ticket)
            return {logical::Code::full};
        return port_->begin({scope_, std::move(input), retention});
    }
    ContextResult record(Evidence delivery) noexcept {
        if (port_->retired())
            return {logical::Code::closed};
        return port_->record({scope_, std::move(delivery)});
    }
    GrantResult grant(std::string file, std::string digest, Visible visible) noexcept {
        if (port_->retired())
            return {logical::Code::closed};
        return port_->file_grant(
            {{scope_, std::move(file), std::move(digest)}, std::move(visible)});
    }
    SnapshotResult snapshot(std::string file, std::string digest) noexcept {
        if (port_->retired())
            return {logical::Code::closed};
        return port_->file_snapshot({scope_, std::move(file), std::move(digest)});
    }
    unsigned set_snapshot(std::string file, std::string digest, Line lines, bool complete,
                          bool mutation) noexcept {
        if (port_->retired())
            return static_cast<unsigned>(logical::Code::closed);
        auto source =
            mutation ? logical::SnapshotSource::mutation : logical::SnapshotSource::delivery;
        return static_cast<unsigned>(
            port_
                ->set_snapshot(
                    {{scope_, std::move(file), std::move(digest)}, lines, complete, source})
                .code);
    }
    unsigned invalidate(std::string file) noexcept {
        if (port_->retired())
            return static_cast<unsigned>(logical::Code::closed);
        return static_cast<unsigned>(port_->invalidate({scope_, std::move(file)}).code);
    }
    SourceTicket start_sources(std::string batch, unsigned index, SourceRequests inputs) noexcept {
        if (port_->retired())
            return {logical::Code::closed};
        if (pending())
            return {logical::Code::full};
        if (batch.empty() || inputs.empty() || inputs.size() > 4)
            return {logical::Code::invalid};
        std::array<rw::Candidate, 4> candidates{};
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            auto const& input = inputs[i];
            if (input.session != scope_ || input.store.value != 1 ||
                input.path.value != input.file_key || !input.defer)
                return {logical::Code::invalid};
            if (auto code = port_.check(input); code != logical::Code::ok)
                return {code};
            candidates[i] = {exec::EffectKind::local_read, rw::Isolation::detached};
        }
        if (window_ && window_->matches(batch, index, inputs.front()))
            return {logical::Code::ok, 0, -1, true};
        window_.reset();
        if (inputs.size() == 1)
            return {logical::Code::ok};
        if (serial_ == std::numeric_limits<unsigned>::max())
            return {logical::Code::overflow};
        auto plan = rw::Window::plan(candidates);
        if (!plan || plan->size() != inputs.size())
            return {logical::Code::invalid};
        window_.reset(new (std::nothrow) FacetReadWindow(*plan, std::move(batch), index));
        if (!window_)
            return {logical::Code::allocation_failed};
        auto result = window_->start(std::move(inputs), ++serial_);
        if (!result.id)
            window_.reset();
        return {result.code, result.id, result.fd, result.id != 0};
    }
    SourcePoll poll_sources(unsigned id, bool cancel) noexcept {
        if (!id || !window_ || window_->ticket != id)
            return static_cast<unsigned>(logical::Code::missing);
        auto result = window_->poll(cancel);
        if (result && *result != 0)
            window_.reset();
        return result;
    }
    FileTicket claim_read(std::string batch, unsigned index, ReadRequest input) noexcept {
        if (!window_)
            return {logical::Code::missing};
        if (pending())
            return {logical::Code::full};
        if (port_->retired())
            return {logical::Code::closed};
        if (!input.defer || input.store.value != 1 || input.path.value != input.file_key ||
            !window_->matches(batch, index, input))
            return {logical::Code::stale};
        auto result = window_->take();
        if (window_->done() || result.code != logical::Code::ok)
            window_.reset();
        if (result.code != logical::Code::ok)
            return {result.code};
        if (result.value.deferred_to_invoke)
            return submit(reads_, std::move(input));
        return submit(reads_, std::move(input), std::move(result));
    }
    FileTicket start_read(ReadRequest input) noexcept {
        if (window_ && window_->ticket)
            return {logical::Code::full};
        window_.reset();
        if (port_->retired())
            return {logical::Code::closed};
        if (input.session != scope_ || input.store.value != 1 || input.path.value != input.file_key)
            return {logical::Code::invalid};
        return submit(reads_, std::move(input));
    }
    FileTicket start_change(Change input) noexcept {
        if (window_ && window_->ticket)
            return {logical::Code::full};
        window_.reset();
        if (port_->retired())
            return {logical::Code::closed};
        if (input.scope != scope_ || input.bucket >= 256 || input.edit == input.edits.empty() ||
            (input.edit && !input.content.value.empty()))
            return {logical::Code::invalid};
        auto ticket = submit(changes_, std::move(input));
        if (ticket.id)
            effects_.try_emplace(ticket.id);
        return ticket;
    }
    MutationPoll poll_change(unsigned id, bool cancel) noexcept {
        auto it = changes_.find(id);
        if (it == changes_.end())
            return {MutationReceipt{logical::Code::missing}};
        auto poll = it->second->drive(cancel);
        if (!poll.result)
            return {};
        auto job = std::move(it->second);
        changes_.erase(it);
        if (!job->helper || poll.result->code != logical::Code::ok) {
            if (poll.result->value.context)
                effects_.find(id)->second = poll.result->value.context->effect;
            return {std::move(poll.result)};
        }
        auto control = job->control();
        auto held = intents_.hold(std::move(poll.result->value), control);
        if (held.code != logical::Code::ok)
            return {MutationReceipt{held.code}};
        if (held.value.refusal)
            return {MutationReceipt{logical::Code::ok, std::move(*held.value.refusal)}};
        helpers_.emplace(id, std::move(control));
        return {{}, std::move(held.value)};
    }
    ClaimReceipt claim_change(unsigned id, Turn intent) noexcept {
        auto it = helpers_.find(id);
        if (it == helpers_.end())
            return {logical::Code::missing};
        auto claim =
            intents_.claim(intent, it->second, [this](auto& value) { return port_.admit(value); });
        if (claim.code == logical::Code::ok && !claim.value.accepted)
            helpers_.erase(it);
        return claim;
    }
    MutationReceipt finish_change(unsigned id, Turn intent, Turn kind, bool synced) noexcept {
        auto it = helpers_.find(id);
        if (it == helpers_.end())
            return {logical::Code::missing};
        auto result = intents_.finish({intent, kind, synced}, it->second);
        if (result.code == logical::Code::ok) {
            helpers_.erase(it);
            effects_.find(id)->second = result.value.context->effect;
            mutation::finalize(result.value, [this](auto& value) { return port_.publish(value); });
        }
        return result;
    }
    EffectReceipt take_change_effect(unsigned id) noexcept {
        if (changes_.contains(id))
            return {logical::Code::full};
        auto effect = effects_.find(id);
        if (effect == effects_.end())
            return {logical::Code::missing};
        if (auto helper = helpers_.find(id); helper != helpers_.end()) {
            // Lost host completion. A claimed intent remains uncertain.
            intents_.release(helper->second,
                             [&](auto const& context) { effect->second = context.effect; });
            helpers_.erase(helper);
        }
        auto result = effect->second;
        effects_.erase(effect);
        return {logical::Code::ok, result};
    }
    ReadPoll poll_read(unsigned id, bool cancel) noexcept {
        auto it = reads_.find(id);
        if (it == reads_.end())
            return {ReadReceipt{logical::Code::missing}};
        auto poll = it->second->drive(cancel);
        if (poll.result)
            reads_.erase(it);
        return poll;
    }
    unsigned close() noexcept {
        if (pending())
            return static_cast<unsigned>(logical::Code::full);
        window_.reset();
        return static_cast<unsigned>(port_->close());
    }
};
}
#define PORTAL_EXPORT_DEF "execution_logical_export.def"
#include "portal/portal.h"
#include "portal_image.hpp"
namespace portal::image {
namespace files = ::portal::pal_live::logical;
template <> struct Codec<bool> {
    static optional<bool> from(PyObject* value) noexcept {
        if (!PyBool_Check(value))
            return {};
        return value == Py_True;
    }
    static Object to(bool value) noexcept {
        return Object(PyBool_FromLong(value));
    }
};
template <class T> struct Counter {
    static optional<T> from(PyObject* value) noexcept {
        if (!PyLong_CheckExact(value))
            return {};
        T n;
        if constexpr (std::is_signed_v<T>)
            n = PyLong_AsLongLong(value);
        else
            n = PyLong_AsUnsignedLongLong(value);
        if (PyErr_Occurred())
            return {};
        return n;
    }
    static Object to(T n) noexcept {
        if constexpr (std::is_signed_v<T>)
            return Object(PyLong_FromLongLong(n));
        else
            return Object(PyLong_FromUnsignedLongLong(n));
    }
};
template <> struct Codec<files::Turn> : Counter<files::Turn> {};
template <> struct Codec<files::Line> : Counter<files::Line> {};

template <class T> struct Codec<std::vector<T>> {
    static optional<std::vector<T>> from(PyObject* row) noexcept {
        if (!PyTuple_CheckExact(row))
            return {};
        std::vector<T> values;
        values.reserve(PyTuple_GET_SIZE(row));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(row); ++i) {
            auto item = Codec<T>::from(PyTuple_GET_ITEM(row, i));
            if (!item)
                return {};
            values.push_back(std::move(*item));
        }
        return values;
    }
    static Object to(std::vector<T> values) noexcept {
        return sequence(values.size(),
                        [&](std::size_t i) { return Codec<T>::to(std::move(values[i])); });
    }
};
template <class T, class... Fields> struct Record {
    static optional<T> from(PyObject* row) noexcept {
        if (!PyTuple_CheckExact(row))
            return {};
        optional<T> result;
        if (!unpack<Fields...>(row, false,
                               [&](Fields... fields) { result = T{std::move(fields)...}; }))
            return {};
        return result;
    }
};
using L = files::Line;
template <> struct Codec<files::Span> : Record<files::Span, L, L, L, L, L> {};
template <> struct Codec<files::Range> : Record<files::Range, L, L> {
    static Object to(files::Range range) noexcept {
        return receipt(range.first, range.second);
    }
};
template <> struct Codec<files::Fragment> {
    static Object to(files::Fragment span) noexcept {
        return std::apply([](auto... fields) { return receipt(fields...); }, span);
    }
};
template <> struct Codec<pal_live::Evidence> {
    static optional<pal_live::Evidence> from(PyObject* row) noexcept {
        if (row == Py_None)
            return pal_live::Evidence{};
        using S = std::string;
        auto value = Record<files::Delivery, S, S, S, L, std::vector<files::Span>, bool, bool, S, S,
                            files::Ranges, std::vector<S>>::from(row);
        if (!value)
            return {};
        return pal_live::Evidence{std::move(*value)};
    }
};
template <> struct Codec<pal_live::Visible> {
    static optional<pal_live::Visible> from(PyObject* row) noexcept {
        if (row == Py_None)
            return pal_live::Visible{};
        auto ids = Codec<std::vector<std::string>>::from(row);
        if (!ids)
            return {};
        return pal_live::Visible{std::in_place, ids->begin(), ids->end()};
    }
};
template <> struct Codec<files::Context> {
    static Object to(files::Context value) noexcept {
        return receipt(std::move(value.session), std::move(value.input), value.turn,
                       value.retention);
    }
};
template <> struct Codec<files::Grant> {
    static Object to(files::Grant value) noexcept {
        return receipt(std::move(value.file_key), std::move(value.digest), value.total_lines,
                       std::move(value.covered), value.empty_file, std::move(value.fragments),
                       std::move(value.result_ids));
    }
};
template <> struct Codec<files::Snapshot> {
    static Object to(files::Snapshot value) noexcept {
        return receipt(std::move(value.file_key), std::move(value.digest), value.total_lines,
                       value.complete, value.created, value.expires,
                       value.source == files::SnapshotSource::mutation);
    }
};
template <class T> struct Codec<std::optional<T>> {
    static Object to(std::optional<T> value) noexcept {
        return value ? Codec<T>::to(std::move(*value)) : Object(Py_NewRef(Py_None));
    }
};
template <class T> struct Codec<files::Receipt<T>> {
    static Object to(files::Receipt<T> result) noexcept {
        if (result.code != files::Code::ok)
            return receipt(static_cast<unsigned>(result.code), Object(Py_NewRef(Py_None)));
        return receipt(0u, std::move(result.value));
    }
};
}
#include "facet_read_codec.hpp"
#include "facet_mutation_codec.hpp"
namespace {
PyModuleDef definition = {PyModuleDef_HEAD_INIT,
                          "_pal_execution_logical",
                          nullptr,
                          0,
                          nullptr,
                          nullptr,
                          nullptr,
                          nullptr,
                          nullptr};
}
PyMODINIT_FUNC PyInit__pal_execution_logical() {
    return portal::image::create<portal::exports::FileAuthority>(&definition, [](PyObject* module) {
        return PyModule_AddIntConstant(module, "EXECUTION_LOGICAL_VERSION", 4) == 0;
    });
}
