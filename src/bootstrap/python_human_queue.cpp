#include "../include/pal_native/interop/posix/symbol.hpp"
#include "../include/pal_native/transfer.hpp"
#include "tool_declarations.hpp"
#include "python_human_queue.hpp"
#include "tool_failure.hpp"
#include "review_image.hpp"
#include "../prompt/layout.hpp"
#include "text_exchange.hpp"
#include "portal/backends/python_api.h"
#include <limits>
#include <algorithm>
#include <array>
#include <span>
#include "../include/pal_native/storage/owner.hpp"
#include <cctype>
#include <cstdio>
#include "pal_native/thread_affinity.hpp"
#include <dlfcn.h>
#include "../execution/admission.hpp"
namespace pal::native_v1::bootstrap {
struct AdmittedInvocation {
    ToolFacetInvokeRequest request;
    execution::admission::Rule rule;
};
}
#include "python_import.hpp"
#include "../live/embedding_facet_converters.hpp"
namespace portal {
template <> struct CheckedPython::converter<migration::Request> {
    static PyObject* to(context_t, migration::Request value) {
        return image::Codec<migration::Request>::to(transfer::move(value)).release();
    }
};
template <> struct CheckedPython::converter<migration::Reply> {
    static std::optional<migration::Reply> from(context_t, PyObject* row) {
        auto reply = image::Codec<migration::Reply>::from(row);
        if (!reply)
            return {};
        return std::exchange(*reply, {});
    }
};
}

namespace b = pal::native_v1::bootstrap;
namespace c = pal::native_v1::channel;
namespace h = pal::native_v1::history;
namespace mutation = pal::native_v1::memory::mutation;
namespace recall = pal::native_v1::memory::recall;
namespace review = pal::native_v1::memory::review_coordinator;
namespace portal {
namespace {
using Backend = CheckedPython;
using Ref = image::Object;
PyObject* string_tuple(Backend::context_t, std::span<const std::string> values) {
    return image::sequence(
               values.size(),
               [values](std::size_t i) { return image::Codec<std::string>::to(values[i]); })
        .release();
}
std::optional<std::string> string_value(Backend::context_t ctx, PyObject* item) {
    return Backend::converter<std::string>::from(ctx, item);
}
std::optional<std::uint64_t> unsigned_value(PyObject* item) {
    if (!PyLong_CheckExact(item))
        return {};
    auto number = PyLong_AsUnsignedLongLong(item);
    if (PyErr_Occurred()) {
        PyErr_Clear();
        return {};
    }
    return number;
}
PyObject* frame_value(Backend::context_t ctx, c::HumanFrame frame) {
    return std::visit(
        [ctx](auto value) -> PyObject* {
            using T = decltype(value);
            if constexpr (std::is_same_v<T, c::TextDelta>)
                return Py_BuildValue("(sN)", "text",
                                     Backend::converter<std::string>::to(ctx, value.text));
            else if constexpr (std::is_same_v<T, c::ControlText>)
                return Py_BuildValue("(sN)", "text",
                                     Backend::converter<std::string>::to(ctx, value.human));
            else if constexpr (std::is_same_v<T, c::Completed>)
                return Py_BuildValue(
                    "(sss)", "complete",
                    value.kind == c::CompletionKind::generation ? "generation" : "control",
                    value.reason == c::FinishReason::stop ? "stop" : "interrupted");
            else if constexpr (std::is_same_v<T, c::PresentationFailure>)
                return Py_BuildValue(
                    "(ssN)", "failure",
                    value.kind == c::FailureKind::terminal ? "terminal" : "generation",
                    Backend::converter<std::string>::to(ctx, value.human.empty() ? value.diagnostic
                                                                                 : value.human));
            else if constexpr (std::is_same_v<T, c::InteractiveCard>) {
                auto mode = value.mode == c::InteractionMode::open     ? "open"
                            : value.mode == c::InteractionMode::update ? "update"
                                                                       : "resolve";
                return Py_BuildValue("(ssN)", "interaction", mode,
                                     Backend::converter<std::string>::to(ctx, value.projection));
            } else
                return Py_BuildValue("(s)", "message_end");
        },
        transfer::move(frame));
}
}
template <> struct CheckedPython::converter<b::PluginTextRead> {
    static std::optional<b::PluginTextRead> from(context_t ctx, PyObject* row) {
        if (!PyTuple_CheckExact(row) || PyTuple_Size(row) != 2)
            return {};
        auto ticket = string_value(ctx, PyTuple_GetItem(row, 0));
        if (!ticket || ticket->size() != 32 ||
            ticket->find_first_not_of("0123456789abcdef") != std::string::npos)
            return {};
        b::PluginTextRead read{transfer::move(ticket).value()};
        auto* fields = PyTuple_GetItem(row, 1);
        if (!PyTuple_CheckExact(fields) || PyTuple_Size(fields) != 9)
            return read;
        auto at = [fields](int i) { return PyTuple_GetItem(fields, i); };
        std::array<std::string, 6> parts;
        for (int i = 0; i < 6; ++i) {
            if (!PyUnicode_CheckExact(at(i)))
                return read;
            auto item = string_value(ctx, at(i));
            if (!item || item->empty())
                return read;
            parts[static_cast<std::size_t>(i)].assign(transfer::move(item).value());
        }
        if (parts[0] != "measure" && parts[0] != "generate")
            return read;
        auto output = unsigned_value(at(6)), timeout = unsigned_value(at(8));
        if (!output || !*output || !timeout || !*timeout || *timeout > UINT32_MAX)
            return read;
        std::optional<pal::native_v1::ir::Thinking> effort;
        if (at(7) != Py_None) {
            if (!PyUnicode_CheckExact(at(7)))
                return read;
            auto name = string_value(ctx, at(7));
            if (!name)
                return read;
            auto level = pal::native_v1::model::policy::level_index(*name);
            if (!level)
                return read;
            effort.emplace(*level);
        }
        read.request.emplace(b::PluginTextRequest{
            parts[0] == "measure" ? b::TextOperation::measure : b::TextOperation::generate,
            std::exchange(parts[1], {}), std::exchange(parts[2], {}), std::exchange(parts[3], {}),
            std::exchange(parts[4], {}), std::exchange(parts[5], {}), *output, effort,
            static_cast<std::uint32_t>(*timeout)});
        return read;
    }
};
template <> struct CheckedPython::converter<b::TextRunResult> {
    static PyObject* to(context_t ctx, b::TextRunResult value) {
        namespace n = pal::native_v1;
        auto text = [ctx](std::string_view part) { return converter<std::string>::to(ctx, part); };
        if (auto* measured = std::get_if<b::TextMeasurement>(&value))
            return Py_BuildValue("(sNK)", "measurement", PyBool_FromLong(measured->ready),
                                 static_cast<unsigned long long>(measured->estimated_input_tokens));
        if (auto* completed = std::get_if<b::TextCompletion>(&value)) {
            if (completed->finish != n::ir::Finish::stop &&
                completed->finish != n::ir::Finish::length)
                return nullptr;
            return Py_BuildValue("(sNsLLd)", "completion", text(completed->text),
                                 completed->finish == n::ir::Finish::stop ? "stop" : "length",
                                 static_cast<long long>(completed->input_tokens),
                                 static_cast<long long>(completed->output_tokens), completed->cost);
        }
        if (auto* fault = std::get_if<n::Fault>(&value)) {
            auto name = [](n::FaultKind kind) {
                using enum n::FaultKind;
                switch (kind) {
                case schema:
                    return "schema";
                case stale:
                    return "stale";
                case unavailable:
                    return "unavailable";
                case revoked:
                    return "revoked";
                case cancelled:
                    return "cancelled";
                case outbox_rejected:
                    return "outbox_rejected";
                case closure_pending:
                    return "closure_pending";
                case transport:
                    return "transport";
                case unsupported:
                    return "unsupported";
                }
                return "unknown";
            };
            return Py_BuildValue("(sssN)", "failure",
                                 fault->extent == n::Extent::not_applied ? "not_submitted"
                                                                         : "unknown",
                                 name(fault->kind), text(fault->diagnostic));
        }
        auto error = std::get<b::TextFailure>(transfer::move(value));
        using Extent = n::model::Extent;
        auto extent = error.submission == Extent::submitted       ? "submitted"
                      : error.submission == Extent::not_submitted ? "not_submitted"
                                                                  : "unknown";
        auto kind = error.cancelled    ? "cancelled"
                    : error.cleanup    ? "cleanup"
                    : error.accounting ? "accounting"
                                       : "model";
        std::string detail;
        if (error.primary) {
            detail.assign(std::exchange(error.primary->diagnostic, {}));
            if (error.primary->http_status)
                detail += " HTTP " + std::to_string(*error.primary->http_status);
            if (error.primary->model_kind) {
                using enum n::model::FailureKind;
                switch (*error.primary->model_kind) {
                case invalid_request:
                    kind = "invalid_request";
                    break;
                case unsupported:
                    kind = "unsupported";
                    break;
                case unavailable:
                    kind = "unavailable";
                    break;
                case closed:
                    kind = "closed";
                    break;
                case transport:
                    kind = "transport";
                    break;
                case provider:
                    kind = "provider";
                    break;
                case protocol:
                    kind = "protocol";
                    break;
                }
            }
        }
        if (error.catalogue)
            detail += " catalogue=" + std::to_string(int(*error.catalogue));
        if (error.policy)
            detail += " policy=" + std::to_string(int(*error.policy));
        if (error.budget)
            detail += " budget=" + std::to_string(int(*error.budget));
        if (error.cleanup)
            detail += " cleanup=" + error.cleanup->diagnostic;
        if (error.persistence)
            detail += " persistence=" + error.persistence->diagnostic;
        if (error.accounting)
            detail += " accounting=" + std::to_string(int(*error.accounting));
        if (error.outstanding)
            detail += " stream outstanding";
        return Py_BuildValue("(sssN)", "failure", extent, kind, text(detail));
    }
};
template <> struct CheckedPython::converter<b::TaskSelection> {
    static PyObject* to(context_t ctx, b::TaskSelection value) {
        auto text = [ctx](std::string_view part) { return converter<std::string>::to(ctx, part); };
        return Py_BuildValue("(NNNNNN)", text(value.id), text(value.token),
                             value.input ? text(*value.input) : image::none().release(),
                             text(value.route.endpoint), text(value.route.channel),
                             text(value.route.scope));
    }
};
template <> struct CheckedPython::converter<b::TaskEventBinding> {
    static std::optional<b::TaskEventBinding> from(context_t ctx, PyObject* row) {
        if (!PyTuple_CheckExact(row) || PyTuple_Size(row) != 2)
            return {};
        auto* fd = PyTuple_GetItem(row, 0);
        auto* token = PyTuple_GetItem(row, 1);
        if (!PyLong_CheckExact(fd) || !PyUnicode_CheckExact(token))
            return {};
        auto number = PyLong_AsLong(fd);
        if (PyErr_Occurred()) {
            PyErr_Clear();
            return {};
        }
        auto id = string_value(ctx, token);
        if (!id || number < -1 || number > std::numeric_limits<int>::max())
            return {};
        if (number == -1 ? !id->empty()
                         : (id->size() != 32 ||
                            id->find_first_not_of("0123456789abcdef") != std::string::npos))
            return {};
        return b::TaskEventBinding{static_cast<int>(number), transfer::move(id).value()};
    }
};
template <> struct CheckedPython::converter<b::TaskRead> {
    static std::optional<b::TaskRead> from(context_t ctx, PyObject* row) {
        if (PyLong_CheckExact(row)) {
            auto code = unsigned_value(row);
            if (!code || *code > static_cast<unsigned>(b::TaskPoll::retained))
                return {};
            return b::TaskRead{static_cast<b::TaskPoll>(*code)};
        }
        if (!PyTuple_CheckExact(row) || PyTuple_Size(row) != 7)
            return {};
        auto field = [ctx](PyObject* item) -> std::optional<std::string> {
            if (!PyUnicode_CheckExact(item))
                return {};
            auto value = string_value(ctx, item);
            if (!value || value->size() > 16 * 1024 * 1024 || value->find('\0') != value->npos)
                return {};
            return value;
        };
        decltype(b::TaskNotice::content) content;
        std::array<std::string, 7> fields;
        for (Py_ssize_t i = 0; i < 7; ++i) {
            auto* item = PyTuple_GetItem(row, i);
            if (i == 2 && PyTuple_CheckExact(item)) {
                if (PyTuple_Size(item) == 3) {
                    auto batch = field(PyTuple_GetItem(item, 0));
                    auto candidates = field(PyTuple_GetItem(item, 1));
                    auto source = field(PyTuple_GetItem(item, 2));
                    if (!batch || !candidates || !source || !batch->starts_with("bunshin:"))
                        return {};
                    content.emplace<b::TaskProposal>(b::TaskProposal{
                        transfer::move(batch).value(), transfer::move(candidates).value(),
                        transfer::move(source).value()});
                    continue;
                }
                if (PyTuple_Size(item) == 2) {
                    auto mode = field(PyTuple_GetItem(item, 0));
                    auto projection = field(PyTuple_GetItem(item, 1));
                    if (!mode || (*mode != "open" && *mode != "resolve") || !projection)
                        return {};
                    content.emplace<b::TaskContent>(b::TaskCard{
                        *mode == "resolve" ? b::TaskCardMode::resolve : b::TaskCardMode::open,
                        transfer::move(projection).value()});
                    continue;
                }
                if (PyTuple_Size(item) != 5)
                    return {};
                std::array<std::string, 5> parts;
                for (Py_ssize_t k = 0; k < 5; ++k) {
                    auto part = field(PyTuple_GetItem(item, k));
                    if (!part)
                        return {};
                    parts[static_cast<std::size_t>(k)].assign(transfer::move(part).value());
                }
                content.emplace<b::TaskContent>(
                    b::TaskAttachment{std::exchange(parts[0], {}), std::exchange(parts[1], {}),
                                      std::exchange(parts[2], {}), std::exchange(parts[3], {}),
                                      std::exchange(parts[4], {})});
                continue;
            }
            auto text = field(item);
            if (!text || text->empty())
                return {};
            if (i == 2)
                content.emplace<b::TaskContent>(transfer::move(text).value());
            else
                fields[static_cast<std::size_t>(i)].assign(transfer::move(text).value());
        }
        return b::TaskRead{b::TaskNotice{std::exchange(fields[0], {}),
                                         std::exchange(fields[1], {}),
                                         transfer::move(content),
                                         {std::exchange(fields[3], {}),
                                          std::exchange(fields[4], {}),
                                          std::exchange(fields[5], {}),
                                          std::exchange(fields[6], {}),
                                          {}}}};
    }
};
template <> struct CheckedPython::converter<mutation::Request> {
    static PyObject* to(context_t ctx, mutation::Request request) {
        return Py_BuildValue("(INN)", static_cast<unsigned>(request.action),
                             converter<std::string>::to(ctx, request.provider),
                             converter<std::string>::to(ctx, request.payload));
    }
};
template <> struct CheckedPython::converter<mutation::Reply> {
    static std::optional<mutation::Reply> from(context_t ctx, PyObject* row) {
        if (!PyTuple_CheckExact(row) || PyTuple_Size(row) != 6)
            return {};
        auto code = unsigned_value(PyTuple_GetItem(row, 0));
        if (!code || *code > static_cast<unsigned>(mutation::Evidence::applied))
            return {};
        std::array<std::string, 5> fields;
        for (std::size_t i = 0; i < fields.size(); ++i) {
            auto* field = PyTuple_GetItem(row, static_cast<Py_ssize_t>(i + 1));
            if (!PyUnicode_CheckExact(field))
                return {};
            auto text = string_value(ctx, field);
            if (!text)
                return {};
            fields[i].assign(transfer::move(text).value());
        }
        return mutation::Reply{
            static_cast<mutation::Evidence>(*code), std::exchange(fields[0], {}),
            std::exchange(fields[1], {}),           std::exchange(fields[2], {}),
            std::exchange(fields[3], {}),           std::exchange(fields[4], {})};
    }
};
template <> struct CheckedPython::converter<recall::Query> {
    static PyObject* to(context_t ctx, recall::Query value) {
        auto text = [ctx](std::string_view field) {
            return converter<std::string>::to(ctx, field);
        };
        auto strings = [ctx](std::span<const std::string> values) {
            return string_tuple(ctx, values);
        };
        return Py_BuildValue("(NNNNNNNNNi)", text(value.provider), text(value.mem_ref),
                             text(value.level), text(value.task_id), text(value.view),
                             text(value.scope), strings(value.queries), strings(value.topic_scope),
                             value.kind ? text(*value.kind) : image::none().release(), value.limit);
    }
};
template <> struct CheckedPython::converter<recall::FacetReply> {
    static std::optional<recall::FacetReply> from(context_t ctx, PyObject* row) {
        if (!PyTuple_CheckExact(row) || PyTuple_Size(row) != 5 ||
            !PyBool_Check(PyTuple_GetItem(row, 0)))
            return {};
        std::array<std::string, 4> fields;
        for (std::size_t i = 0; i < fields.size(); ++i) {
            auto* field = PyTuple_GetItem(row, static_cast<Py_ssize_t>(i + 1));
            if (!PyUnicode_CheckExact(field))
                return {};
            auto text = string_value(ctx, field);
            if (!text)
                return {};
            fields[i].assign(transfer::move(text).value());
        }
        return recall::FacetReply{PyObject_IsTrue(PyTuple_GetItem(row, 0)) == 1,
                                  std::exchange(fields[0], {}), std::exchange(fields[1], {}),
                                  std::exchange(fields[2], {}), std::exchange(fields[3], {})};
    }
};
template <> struct CheckedPython::converter<b::ReviewEmbeddingConfiguration> {
    static PyObject* to(context_t ctx, b::ReviewEmbeddingConfiguration value) {
        Ref urls(string_tuple(ctx, value.remote_urls));
        if (!urls)
            return nullptr;
        return Py_BuildValue("(NNNNNNddd)", Backend::converter<std::string>::to(ctx, value.model),
                             Backend::converter<std::string>::to(ctx, value.revision),
                             Backend::converter<std::string>::to(ctx, value.processing),
                             Backend::converter<std::string>::to(ctx, value.keep_alive),
                             Backend::converter<std::string>::to(ctx, value.local_url),
                             urls.release(), value.local_timeout, value.remote_timeout,
                             value.cooldown);
    }
};
template <> struct CheckedPython::converter<b::ReviewBindingProof> {
    static std::optional<b::ReviewBindingProof> from(context_t ctx, PyObject* row) {
        if (!PyTuple_CheckExact(row) || PyTuple_Size(row) != 6)
            return {};
        auto code = unsigned_value(PyTuple_GetItem(row, 0));
        if (!code || *code > static_cast<unsigned>(b::ReviewBindingCode::unconfirmed) ||
            !PyBool_Check(PyTuple_GetItem(row, 4)))
            return {};
        auto provider = string_value(ctx, PyTuple_GetItem(row, 1)),
             generation = string_value(ctx, PyTuple_GetItem(row, 2)),
             repository = string_value(ctx, PyTuple_GetItem(row, 3)),
             diagnostic = string_value(ctx, PyTuple_GetItem(row, 5));
        if (!provider || !generation || !repository || !diagnostic)
            return {};
        return b::ReviewBindingProof{static_cast<b::ReviewBindingCode>(*code),
                                     transfer::move(provider).value(),
                                     transfer::move(generation).value(),
                                     transfer::move(repository).value(),
                                     PyObject_IsTrue(PyTuple_GetItem(row, 4)) == 1,
                                     transfer::move(diagnostic).value()};
    }
};
template <> struct CheckedPython::converter<b::ReviewSourceReceipt> {
    static std::optional<b::ReviewSourceReceipt> from(context_t ctx, PyObject* row) {
        if (!PyTuple_CheckExact(row) || PyTuple_Size(row) != 2)
            return {};
        auto code = unsigned_value(PyTuple_GetItem(row, 0));
        auto diagnostic = string_value(ctx, PyTuple_GetItem(row, 1));
        if (!code || !diagnostic || (*code != 0 && *code != 2 && *code != 3))
            return {};
        return b::ReviewSourceReceipt{static_cast<review::FacetCode>(*code),
                                      transfer::move(diagnostic).value()};
    }
};
template <> struct CheckedPython::converter<review::FacetRequest> {
    static PyObject* to(context_t ctx, review::FacetRequest value) {
        Ref refs(string_tuple(ctx, value.refs));
        if (!refs)
            return nullptr;
        return Py_BuildValue("(INNNNN)", static_cast<unsigned>(value.kind),
                             Backend::converter<std::string>::to(ctx, value.provider),
                             Backend::converter<std::string>::to(ctx, value.batch),
                             Backend::converter<std::string>::to(ctx, value.source),
                             Backend::converter<std::string>::to(ctx, value.requests),
                             refs.release());
    }
};
template <> struct CheckedPython::converter<review::FacetReply> {
    static std::optional<review::FacetReply> from(context_t ctx, PyObject* row) {
        if (!PyTuple_CheckExact(row) || PyTuple_Size(row) != 6)
            return {};
        auto code = unsigned_value(PyTuple_GetItem(row, 0));
        if (!code || *code > static_cast<unsigned>(review::FacetCode::unavailable))
            return {};
        std::array<std::string, 5> fields;
        for (std::size_t i = 0; i < fields.size(); ++i) {
            auto value = string_value(ctx, PyTuple_GetItem(row, static_cast<Py_ssize_t>(i + 1)));
            if (!value || value->size() > 16 * 1024 * 1024 || value->find('\0') != value->npos)
                return {};
            fields[i].assign(transfer::move(value).value());
        }
        return review::FacetReply{
            static_cast<review::FacetCode>(*code), std::exchange(fields[0], {}),
            std::exchange(fields[1], {}),          std::exchange(fields[2], {}),
            std::exchange(fields[3], {}),          std::exchange(fields[4], {})};
    }
};
namespace refresh = ::pal::native_v1::memory::index_refresh;
template <> struct CheckedPython::converter<refresh::Request> {
    static PyObject* to(context_t ctx, refresh::Request value) {
        auto* name = value.provider ? Backend::converter<std::string>::to(ctx, *value.provider)
                                    : image::none().release();
        return Py_BuildValue("(NIN)", name, value.limit, PyBool_FromLong(value.retry_failed));
    }
};
template <> struct CheckedPython::converter<refresh::Receipt> {
    static std::optional<refresh::Receipt> from(context_t ctx, PyObject* row) {
        if (!PyTuple_CheckExact(row) || PyTuple_Size(row) != 4)
            return {};
        auto code = unsigned_value(PyTuple_GetItem(row, 0));
        if (!code || *code > static_cast<unsigned>(refresh::Code::unconfirmed))
            return {};
        std::array<std::string, 3> fields;
        for (std::size_t i = 0; i < fields.size(); ++i) {
            auto value = string_value(ctx, PyTuple_GetItem(row, static_cast<Py_ssize_t>(i + 1)));
            if (!value || value->size() > 16 * 1024 * 1024 || value->find('\0') != value->npos)
                return {};
            fields[i].assign(transfer::move(value).value());
        }
        return refresh::Receipt{static_cast<refresh::Code>(*code), std::exchange(fields[0], {}),
                                std::exchange(fields[1], {}), std::exchange(fields[2], {})};
    }
};
namespace gf = ::pal::native_v1::memory::swap_facet;
template <> struct CheckedPython::converter<gf::Request> {
    static PyObject* to(context_t ctx, gf::Request value) {
        return Py_BuildValue("(INN)", static_cast<unsigned>(value.kind),
                             Backend::converter<std::string>::to(ctx, value.candidate),
                             Backend::converter<std::string>::to(ctx, value.payload));
    }
};
template <> struct CheckedPython::converter<gf::Reply> {
    static std::optional<gf::Reply> from(context_t ctx, PyObject* row) {
        if (!PyTuple_CheckExact(row) || PyTuple_Size(row) != 6)
            return {};
        auto code = unsigned_value(PyTuple_GetItem(row, 0));
        if (!code || *code > static_cast<unsigned>(gf::Code::unconfirmed))
            return {};
        std::array<std::string, 5> fields;
        for (std::size_t i = 0; i < fields.size(); ++i) {
            auto value = string_value(ctx, PyTuple_GetItem(row, static_cast<Py_ssize_t>(i + 1)));
            if (!value || value->size() > 16 * 1024 * 1024 || value->find('\0') != value->npos)
                return {};
            fields[i].assign(transfer::move(value).value());
        }
        return gf::Reply{static_cast<gf::Code>(*code), std::exchange(fields[0], {}),
                         std::exchange(fields[1], {}), std::exchange(fields[2], {}),
                         std::exchange(fields[3], {}), std::exchange(fields[4], {})};
    }
};
template <> struct CheckedPython::converter<b::ToolBindingChange> {
    static PyObject* to(context_t ctx, b::ToolBindingChange change) {
        if (change.discovered) {
            auto facts = std::exchange(*change.discovered, {});
            return Py_BuildValue("(KKNNNN(NNN))", static_cast<unsigned long long>(change.base),
                                 static_cast<unsigned long long>(change.generation),
                                 Backend::converter<std::string>::to(ctx, change.provider),
                                 PyBool_FromLong(change.attach), PyBool_FromLong(change.enabling),
                                 PyBool_FromLong(change.refresh),
                                 Backend::converter<std::string>::to(ctx, facts.version),
                                 string_tuple(ctx, facts.dependencies),
                                 PyBool_FromLong(facts.controls));
        }
        return Py_BuildValue("(KKNNNN)", static_cast<unsigned long long>(change.base),
                             static_cast<unsigned long long>(change.generation),
                             Backend::converter<std::string>::to(ctx, change.provider),
                             PyBool_FromLong(change.attach), PyBool_FromLong(change.enabling),
                             PyBool_FromLong(change.refresh));
    }
};
template <> struct CheckedPython::converter<b::ToolGeneration> {
    static PyObject* to(context_t, b::ToolGeneration id) {
        return PyLong_FromUnsignedLongLong(id.value);
    }
};
template <> struct CheckedPython::converter<b::ToolFacetInvokeRequest> {
    static PyObject* to(context_t ctx, b::ToolFacetInvokeRequest value) {
        if (value.transform)
            return Py_BuildValue("(NNNNNNKKK(NN))",
                                 Backend::converter<std::string>::to(ctx, value.turn_id),
                                 Backend::converter<std::string>::to(ctx, value.call_id),
                                 Backend::converter<std::string>::to(ctx, value.alias),
                                 Backend::converter<std::string>::to(ctx, value.canonical),
                                 Backend::converter<std::string>::to(ctx, value.arguments_json),
                                 Backend::converter<std::string>::to(ctx, value.mode),
                                 static_cast<unsigned long long>(value.round_index),
                                 static_cast<unsigned long long>(value.call_index),
                                 static_cast<unsigned long long>(value.batch_size),
                                 PyBool_FromLong(value.transform->completed),
                                 Backend::converter<std::string>::to(ctx, value.transform->text));
        if (!value.source_hints.empty())
            return Py_BuildValue("(NNNNNNKKKN)",
                                 Backend::converter<std::string>::to(ctx, value.turn_id),
                                 Backend::converter<std::string>::to(ctx, value.call_id),
                                 Backend::converter<std::string>::to(ctx, value.alias),
                                 Backend::converter<std::string>::to(ctx, value.canonical),
                                 Backend::converter<std::string>::to(ctx, value.arguments_json),
                                 Backend::converter<std::string>::to(ctx, value.mode),
                                 static_cast<unsigned long long>(value.round_index),
                                 static_cast<unsigned long long>(value.call_index),
                                 static_cast<unsigned long long>(value.batch_size),
                                 Backend::converter<std::string>::to(ctx, value.source_hints));
        return Py_BuildValue("(NNNNNNKKK)", Backend::converter<std::string>::to(ctx, value.turn_id),
                             Backend::converter<std::string>::to(ctx, value.call_id),
                             Backend::converter<std::string>::to(ctx, value.alias),
                             Backend::converter<std::string>::to(ctx, value.canonical),
                             Backend::converter<std::string>::to(ctx, value.arguments_json),
                             Backend::converter<std::string>::to(ctx, value.mode),
                             static_cast<unsigned long long>(value.round_index),
                             static_cast<unsigned long long>(value.call_index),
                             static_cast<unsigned long long>(value.batch_size));
    }
};
template <> struct CheckedPython::converter<b::AdmittedInvocation> {
    using Rule = pal::native_v1::execution::admission::Rule;
    static constexpr auto tag = "pal.execution.admission";
    static PyObject* decide(PyObject* capsule, PyObject* args) noexcept {
        using enum pal::native_v1::execution::admission::Decision;
        auto* rule = static_cast<Rule*>(PyCapsule_GetPointer(capsule, tag));
        if (!rule)
            return nullptr;
        PyObject *required{}, *granted{};
        const char* mode{};
        if (!PyArg_ParseTuple(args, "OsO", &required, &mode, &granted))
            return nullptr;
        if (!PyBool_Check(required) || !PyBool_Check(granted))
            return image::none().release();
        switch (rule->decide(PyObject_IsTrue(required) == 1, mode, PyObject_IsTrue(granted) == 1)) {
        case dispatch:
            return PyUnicode_FromString("none");
        case prompt:
            return PyUnicode_FromString("required");
        case delegate:
            return PyUnicode_FromString("on_request");
        case deny:
            return image::none().release();
        }
        return image::none().release();
    }
    static PyObject* to(context_t ctx, b::AdmittedInvocation value) {
        Ref request(Backend::converter<b::ToolFacetInvokeRequest>::to(
            ctx, std::exchange(value.request, {})));
        if (!request)
            return nullptr;
        static image::Callback method{"decide", decide, METH_VARARGS};
        auto gate =
            method.bind(pal::native_v1::storage::try_owner<Rule>(transfer::move(value).rule), tag,
                        [](PyObject* capsule) {
                            std::unique_ptr<Rule> retired(
                                static_cast<Rule*>(PyCapsule_GetPointer(capsule, tag)));
                        });
        if (!gate)
            return nullptr;
        return image::receipt(transfer::move(request), transfer::move(gate)).release();
    }
};
template <> struct CheckedPython::converter<b::ToolFacetInvokeReply> {
    static std::optional<b::ToolFacetInvokeReply> from(context_t ctx, PyObject* row) {
        if (!PyTuple_CheckExact(row))
            return {};
        auto const size = PyTuple_Size(row);
        if (size == 3) {
            for (Py_ssize_t i = 0; i < 3; ++i)
                if (!PyUnicode_CheckExact(PyTuple_GetItem(row, i)))
                    return {};
            auto code = string_value(ctx, PyTuple_GetItem(row, 0));
            auto provider = string_value(ctx, PyTuple_GetItem(row, 1));
            auto detail = string_value(ctx, PyTuple_GetItem(row, 2));
            if (!code || !provider || !detail)
                return {};
            auto failure = b::invocation_failure(transfer::move(code).value(),
                                                 transfer::move(provider).value(),
                                                 transfer::move(detail).value());
            if (!failure)
                return {};
            return transfer::move(failure).value();
        }
        if (size == 2) {
            auto instruction = string_value(ctx, PyTuple_GetItem(row, 0));
            auto source = string_value(ctx, PyTuple_GetItem(row, 1));
            if (!instruction || !source || instruction->empty() || source->empty())
                return {};
            b::ToolFacetInvokeReply request;
            request.transport_ok = true;
            request.transform.emplace(b::ToolTransform{transfer::move(instruction).value(),
                                                       transfer::move(source).value()});
            return request;
        }
        // The twelfth position was the reply's end until tools could declare context; a reply without it is whole.
        if (size != 12 && size != 13 && size != 14 && size != 15)
            return {};
        auto* t_ok = PyTuple_GetItem(row, 0);
        auto* ok = PyTuple_GetItem(row, 1);
        auto* stop_after = PyTuple_GetItem(row, 7);
        auto* final_req = PyTuple_GetItem(row, 8);
        if (!PyBool_Check(t_ok) || !PyBool_Check(ok) || !PyBool_Check(stop_after) ||
            !PyBool_Check(final_req))
            return {};
        auto status = string_value(ctx, PyTuple_GetItem(row, 2));
        auto content = string_value(ctx, PyTuple_GetItem(row, 3));
        auto structured = string_value(ctx, PyTuple_GetItem(row, 4));
        auto provider_id = string_value(ctx, PyTuple_GetItem(row, 5));
        auto* presentation = PyTuple_GetItem(row, 6);
        std::string diagnostic, model_metadata;
        if (PyTuple_CheckExact(presentation)) {
            if (PyObject_IsTrue(t_ok) != 1 || PyTuple_Size(presentation) != 1)
                return {};
            auto value = string_value(ctx, PyTuple_GetItem(presentation, 0));
            if (!value || value->empty() || value->size() > 16 * 1024 * 1024)
                return {};
            model_metadata.assign(transfer::move(value).value());
        } else {
            auto value = string_value(ctx, presentation);
            if (!value)
                return {};
            diagnostic.assign(transfer::move(value).value());
        }
        if (!status || !content || !structured || !provider_id)
            return {};
        if (content->size() > 16 * 1024 * 1024 || structured->size() > 16 * 1024 * 1024)
            return {};
        auto opt_str = [row, ctx](Py_ssize_t idx) -> std::optional<std::optional<std::string>> {
            auto* item = PyTuple_GetItem(row, idx);
            if (item == Py_None)
                return std::optional<std::string>{};
            auto s = string_value(ctx, item);
            if (!s || s->size() > 16 * 1024 * 1024)
                return std::nullopt;
            return std::optional<std::string>{transfer::move(s).value()};
        };
        auto stag_struct = opt_str(9), stag_text = opt_str(10), token = opt_str(11);
        if (!stag_struct || !stag_text || !token)
            return {};
        b::ToolFacetInvokeReply out{.transport_ok = PyObject_IsTrue(t_ok) == 1,
                                    .ok = PyObject_IsTrue(ok) == 1,
                                    .status = transfer::move(status).value(),
                                    .content = transfer::move(content).value(),
                                    .structured_json = transfer::move(structured).value(),
                                    .provider_id = transfer::move(provider_id).value(),
                                    .diagnostic = transfer::move(diagnostic),
                                    .stop_after_batch = PyObject_IsTrue(stop_after) == 1,
                                    .finalization_required = PyObject_IsTrue(final_req) == 1,
                                    .stagnation_structured_json =
                                        transfer::move(stag_struct).value(),
                                    .stagnation_text = transfer::move(stag_text).value(),
                                    .delivery_token = transfer::move(token).value(),
                                    .model_metadata_json = transfer::move(model_metadata)};
        if (size >= 14 && PyTuple_GetItem(row, 13) != Py_None) {
            auto* facts = PyTuple_GetItem(row, 13);
            if (!PyTuple_CheckExact(facts) || PyTuple_Size(facts) != 3)
                return {};
            using Effect = pal::native_v1::ir::Effect;
            using Retry = pal::native_v1::execution::Retry;
            auto kind = string_value(ctx, PyTuple_GetItem(facts, 0));
            auto effect = string_value(ctx, PyTuple_GetItem(facts, 1));
            if (!kind || !effect)
                return {};
            b::InvocationReceipt receipt{};
            if (*kind == "complete")
                receipt.kind = b::InvocationKind::complete;
            else if (*kind == "rejected")
                receipt.kind = b::InvocationKind::rejected;
            else if (*kind == "failed")
                receipt.kind = b::InvocationKind::failed;
            else
                return {};
            if (*effect == "none")
                receipt.effect = Effect::none;
            else if (*effect == "applied")
                receipt.effect = Effect::applied;
            else if (*effect == "not_applied")
                receipt.effect = Effect::not_applied;
            else if (*effect == "not_started")
                receipt.effect = Effect::not_started;
            else if (*effect == "unknown")
                receipt.effect = Effect::unknown;
            else
                return {};
            if (PyTuple_GetItem(facts, 2) != Py_None) {
                auto retry = string_value(ctx, PyTuple_GetItem(facts, 2));
                if (!retry)
                    return {};
                if (*retry == "safe")
                    receipt.retry.emplace(Retry::safe);
                else if (*retry == "correct_input")
                    receipt.retry.emplace(Retry::correct_input);
                else if (*retry == "reconcile_first")
                    receipt.retry.emplace(Retry::reconcile_first);
                else if (*retry == "do_not_retry")
                    receipt.retry.emplace(Retry::do_not_retry);
                else
                    return {};
            }
            if (!receipt.valid(out.ok))
                return {};
            out.receipt.emplace(receipt);
        }
        if (size == 15 && PyUnicode_CheckExact(PyTuple_GetItem(row, 14))) {
            auto owner = string_value(ctx, PyTuple_GetItem(row, 14));
            if (!owner || owner->empty() || owner->size() > 256 || !out.transport_ok ||
                !out.receipt || out.delivery_token)
                return {};
            out.refresh_provider.assign(transfer::move(owner).value());
        } else if (size == 15) {
            auto* rows = PyTuple_GetItem(row, 14);
            if (!out.receipt || !out.delivery_token || out.delivery_token->empty() ||
                !PyTuple_CheckExact(rows) || PyTuple_Size(rows) < 1 || PyTuple_Size(rows) > 64)
                return {};
            for (Py_ssize_t i = 0; i < PyTuple_Size(rows); ++i) {
                auto* item = PyTuple_GetItem(rows, i);
                if (!PyTuple_CheckExact(item) || PyTuple_Size(item) != 4)
                    return {};
                auto id = string_value(ctx, PyTuple_GetItem(item, 0));
                auto digest = string_value(ctx, PyTuple_GetItem(item, 1));
                auto bytes = unsigned_value(PyTuple_GetItem(item, 2));
                auto coverage = string_value(ctx, PyTuple_GetItem(item, 3));
                if (!id || !digest || !bytes || !coverage || coverage->size() > 4096)
                    return {};
                out.captures.push_back({transfer::move(id).value(), transfer::move(digest).value(),
                                        *bytes, transfer::move(coverage).value()});
            }
        }
        if (size >= 13) {
            // Each body is (content, semantic_kind, metadata_json, artifact_ids): a user-side message, never a role.
            auto* declared = PyTuple_GetItem(row, 12);
            if (!PyTuple_CheckExact(declared))
                return {};
            for (Py_ssize_t i = 0; i < PyTuple_Size(declared); ++i) {
                auto* body = PyTuple_GetItem(declared, i);
                if (!PyTuple_CheckExact(body) ||
                    (PyTuple_Size(body) != 4 && PyTuple_Size(body) != 5))
                    return {};
                std::string background_id;
                if (PyTuple_Size(body) == 5) {
                    auto id = string_value(ctx, PyTuple_GetItem(body, 4));
                    if (!out.ok || !id || id->empty() || id->find('\0') != id->npos)
                        return {};
                    background_id.assign(transfer::move(id).value());
                }
                auto content = string_value(ctx, PyTuple_GetItem(body, 0));
                auto kind = string_value(ctx, PyTuple_GetItem(body, 1));
                auto metadata = string_value(ctx, PyTuple_GetItem(body, 2));
                auto* artifacts = PyTuple_GetItem(body, 3);
                if (!content || !kind || !metadata || content->empty() || kind->empty() ||
                    content->size() > 16 * 1024 * 1024 || metadata->size() > 16 * 1024 * 1024 ||
                    !PyTuple_CheckExact(artifacts))
                    return {};
                std::vector<std::string> ids;
                for (Py_ssize_t a = 0; a < PyTuple_Size(artifacts); ++a) {
                    auto id = string_value(ctx, PyTuple_GetItem(artifacts, a));
                    if (!id || id->empty() || id->size() > 4096)
                        return {};
                    ids.push_back(transfer::move(id).value());
                }
                out.contexts.push_back({transfer::move(content).value(),
                                        transfer::move(kind).value(),
                                        transfer::move(metadata).value(), transfer::move(ids),
                                        transfer::move(background_id)});
            }
        }
        return out;
    }
};
// The capsule owns only a one-shot response capability. The GIL protects
// consumption. A retained Python callable cannot address another operation.
template <class Result> struct CheckedPython::converter<b::FacetReplyOwner<Result>> {
    static constexpr const char* name = "pal.tool.reply.v2";
    static PyObject* finish(PyObject* capsule, PyObject* row) noexcept {
        auto* slot = static_cast<b::FacetReplyOwner<Result>*>(PyCapsule_GetPointer(capsule, name));
        if (!slot)
            return nullptr;
        if (!*slot)
            return PyBool_FromLong(0);
        auto port = std::exchange(*slot, {});
        context_t ctx{};
        auto value = CheckedPython::converter<Result>::from(ctx, row);
        if (!value || PyErr_Occurred()) {
            PyErr_Clear();
            return PyBool_FromLong(0);
        }
        port->finish(transfer::move(value).value());
        return PyBool_FromLong(1);
    }
    static PyObject* to(context_t, b::FacetReplyOwner<Result> owner) noexcept {
        static image::Callback method{"complete_tool", finish, METH_O};
        using Reply = b::FacetReplyOwner<Result>;
        return method
            .bind(pal::native_v1::storage::try_owner<Reply>(transfer::move(owner)), name,
                  [](PyObject* capsule) {
                      std::unique_ptr<Reply> retired(
                          static_cast<Reply*>(PyCapsule_GetPointer(capsule, name)));
                  })
            .release();
    }
};
template <> struct CheckedPython::converter<c::CommandMenu> {
    static PyObject* to(context_t, c::CommandMenu menu) {
        auto count = menu.entries.size();
        return image::sequence(count,
                               [rows = transfer::move(menu).entries](std::size_t i) mutable {
                                   auto* row = &rows[i];
                                   return image::receipt(std::exchange(row->name, {}),
                                                         std::exchange(row->description, {}));
                               })
            .release();
    }
};
template <> struct CheckedPython::converter<b::QueueOpenReceipt> {
    static std::optional<b::QueueOpenReceipt> from(context_t ctx, PyObject* row) {
        std::optional<b::HumanRouteFacts> destination;
        bool interactive = false, sleep_notice = false, model_confirmation = false,
             cache_notice = false, cache_hot_result = false, reset_confirmation = false,
             model_menu = false, control_panel = false, task_notice = false;
        if (PyTuple_CheckExact(row)) {
            auto n = PyTuple_Size(row);
            if ((n < 2 || n > 11) || !PyBool_Check(PyTuple_GetItem(row, 1)))
                return {};
            if (n >= 3) {
                if (!PyBool_Check(PyTuple_GetItem(row, 2)))
                    return {};
                sleep_notice = PyObject_IsTrue(PyTuple_GetItem(row, 2)) == 1;
            }
            interactive = PyObject_IsTrue(PyTuple_GetItem(row, 1)) == 1;
            if (n >= 4) {
                if (!PyBool_Check(PyTuple_GetItem(row, 3)))
                    return {};
                model_confirmation = PyObject_IsTrue(PyTuple_GetItem(row, 3)) == 1;
                if (model_confirmation && !interactive)
                    return {};
            }
            if (n >= 5) {
                if (!PyBool_Check(PyTuple_GetItem(row, 4)))
                    return {};
                cache_notice = PyObject_IsTrue(PyTuple_GetItem(row, 4)) == 1;
                if (cache_notice && !interactive)
                    return {};
            }
            if (n >= 6) {
                if (!PyBool_Check(PyTuple_GetItem(row, 5)))
                    return {};
                cache_hot_result = PyObject_IsTrue(PyTuple_GetItem(row, 5)) == 1;
                if (cache_hot_result && !cache_notice)
                    return {};
            }
            if (n >= 7) {
                if (!PyBool_Check(PyTuple_GetItem(row, 6)))
                    return {};
                reset_confirmation = PyObject_IsTrue(PyTuple_GetItem(row, 6)) == 1;
                if (reset_confirmation && !interactive)
                    return {};
            }
            if (n >= 8) {
                if (!PyBool_Check(PyTuple_GetItem(row, 7)))
                    return {};
                model_menu = PyObject_IsTrue(PyTuple_GetItem(row, 7)) == 1;
                if (model_menu && !interactive)
                    return {};
            }
            if (n >= 9) {
                if (!PyBool_Check(PyTuple_GetItem(row, 8)))
                    return {};
                control_panel = PyObject_IsTrue(PyTuple_GetItem(row, 8)) == 1;
                if (control_panel && !interactive)
                    return {};
            }
            if (n >= 10) {
                if (!PyBool_Check(PyTuple_GetItem(row, 9)))
                    return {};
                task_notice = PyObject_IsTrue(PyTuple_GetItem(row, 9)) == 1;
            }
            if (n == 11) {
                auto* pair = PyTuple_GetItem(row, 10);
                if (!task_notice || !PyTuple_CheckExact(pair) || PyTuple_Size(pair) != 2)
                    return {};
                auto scope = string_value(ctx, PyTuple_GetItem(pair, 0));
                auto target = string_value(ctx, PyTuple_GetItem(pair, 1));
                if (!scope || !target || scope->empty() || target->empty() ||
                    scope->size() > 65536 || target->size() > 65536 ||
                    scope->find('\0') != scope->npos || target->find('\0') != target->npos)
                    return {};
                destination.emplace(b::HumanRouteFacts{transfer::move(target).value(),
                                                       transfer::move(scope).value()});
            }
            row = PyTuple_GetItem(row, 0);
        }
        if (!PyLong_CheckExact(row))
            return {};
        auto fd = PyLong_AsLong(row);
        if (PyErr_Occurred() || fd < -1 || fd > std::numeric_limits<int>::max()) {
            PyErr_Clear();
            return {};
        }
        if (fd < 0 && (interactive || sleep_notice || model_confirmation || cache_notice ||
                       reset_confirmation || model_menu || control_panel || task_notice))
            return {};
        return b::QueueOpenReceipt{static_cast<int>(fd),
                                   interactive,
                                   sleep_notice,
                                   model_confirmation,
                                   cache_notice,
                                   cache_hot_result,
                                   reset_confirmation,
                                   model_menu,
                                   control_panel,
                                   task_notice,
                                   transfer::move(destination)};
    }
};
template <> struct CheckedPython::converter<b::QueuedHumanIngress> {
    static std::optional<b::QueuedHumanIngress> from(context_t ctx, PyObject* row) {
        if (row == Py_None)
            return b::QueuedHumanIngress{b::QueueRead::empty};
        if (!PyTuple_CheckExact(row) || PyTuple_Size(row) != 4)
            return {};
        auto actor = string_value(ctx, PyTuple_GetItem(row, 0));
        auto request = string_value(ctx, PyTuple_GetItem(row, 1));
        auto route_token = unsigned_value(PyTuple_GetItem(row, 2));
        if (!actor || !request || !route_token || !*route_token)
            return {};
        auto body = PyTuple_GetItem(row, 3);
        if (PyTuple_CheckExact(body) && PyTuple_Size(body) == 4 &&
            PyUnicode_CheckExact(PyTuple_GetItem(body, 0))) {
            auto tag = string_value(ctx, PyTuple_GetItem(body, 0));
            auto id = string_value(ctx, PyTuple_GetItem(body, 1)),
                 token = string_value(ctx, PyTuple_GetItem(body, 2));
            if (!tag ||
                (*tag != "interaction" && *tag != "model_confirmation" && *tag != "cache_notice" &&
                 *tag != "reset_confirmation" && *tag != "model_menu" && *tag != "control_panel") ||
                !id || !token)
                return {};
            auto kind = *tag == "control_panel"        ? b::HumanInteractionKind::control_panel
                        : *tag == "model_menu"         ? b::HumanInteractionKind::model_menu
                        : *tag == "reset_confirmation" ? b::HumanInteractionKind::reset_confirmation
                        : *tag == "model_confirmation" ? b::HumanInteractionKind::model_confirmation
                        : *tag == "cache_notice"       ? b::HumanInteractionKind::cache_notice
                                                       : b::HumanInteractionKind::memory_review;
            std::optional<std::string> value;
            if (auto* field = PyTuple_GetItem(body, 3); field != Py_None) {
                auto parsed = string_value(ctx, field);
                if (!parsed)
                    return {};
                value.emplace(transfer::move(parsed).value());
            }
            if (kind != b::HumanInteractionKind::memory_review && value)
                return {};
            return b::QueuedHumanIngress{
                b::QueuedHumanInput{transfer::move(actor).value(), transfer::move(request).value(),
                                    *route_token, std::string{},
                                    b::HumanInteractionSelection{transfer::move(id).value(),
                                                                 transfer::move(token).value(),
                                                                 transfer::move(value), kind}}};
        }
        std::variant<std::string, h::HumanBody> input;
        if (PyUnicode_CheckExact(body)) {
            auto text = string_value(ctx, body);
            if (!text)
                return {};
            input.emplace<std::string>(transfer::move(text).value());
        } else {
            if (!PyTuple_CheckExact(body) ||
                PyTuple_Size(body) > static_cast<Py_ssize_t>(h::human_part_limit))
                return {};
            h::HumanBody rich;
            rich.parts.reserve(static_cast<std::size_t>(PyTuple_Size(body)));
            for (Py_ssize_t i = 0; i < PyTuple_Size(body); ++i) {
                auto* part = PyTuple_GetItem(body, i);
                if (!PyTuple_CheckExact(part) || PyTuple_Size(part) < 2)
                    return {};
                auto kind = string_value(ctx, PyTuple_GetItem(part, 0));
                auto value = string_value(ctx, PyTuple_GetItem(part, 1));
                if (!kind || !value)
                    return {};
                if (*kind == "text" && PyTuple_Size(part) == 2)
                    rich.parts.emplace_back(h::HumanText{transfer::move(value).value()});
                else if (*kind == "image" && PyTuple_Size(part) == 3) {
                    auto media = string_value(ctx, PyTuple_GetItem(part, 2));
                    if (!media)
                        return {};
                    // Only the normalized detached value crosses this ABI. The
                    // existing HumanBody owner checks framing before L1 publication.
                    rich.parts.emplace_back(h::HumanInlineImage{transfer::move(value).value(),
                                                                transfer::move(media).value()});
                } else
                    return {}; // no raw attachment/path/URL operation
            }
            input.emplace<h::HumanBody>(transfer::move(rich));
        }
        return b::QueuedHumanIngress{b::QueuedHumanInput{transfer::move(actor).value(),
                                                         transfer::move(request).value(),
                                                         *route_token, transfer::move(input)}};
    }
};
template <> struct CheckedPython::converter<b::QueuedHumanDelivery> {
    static std::optional<b::QueuedHumanDelivery> from(context_t, PyObject* row) {
        if (row == Py_None)
            return b::QueuedHumanDelivery{b::QueueRead::empty};
        if (!PyTuple_CheckExact(row) || PyTuple_Size(row) != 3)
            return {};
        auto ticket = unsigned_value(PyTuple_GetItem(row, 0));
        auto code = unsigned_value(PyTuple_GetItem(row, 1));
        auto written = unsigned_value(PyTuple_GetItem(row, 2));
        if (!ticket || !code || !written || *code > 2 ||
            *written > std::numeric_limits<std::size_t>::max())
            return {};
        return b::QueuedHumanDelivery{b::QueuedHumanReceipt{*ticket,
                                                            *code == 0 ? b::LocalDeliveryCode::ok
                                                            : *code == 2
                                                                ? b::LocalDeliveryCode::cleanup
                                                                : b::LocalDeliveryCode::io,
                                                            static_cast<std::size_t>(*written)}};
    }
};
template <> struct CheckedPython::converter<b::QueuedTaskNotice> {
    static PyObject* to(context_t ctx, b::QueuedTaskNotice value) {
        auto text = [ctx](std::string_view part) {
            return Backend::converter<std::string>::to(ctx, part);
        };
        auto body = std::visit(
            [text](auto item) -> PyObject* {
                if constexpr (std::is_same_v<decltype(item), std::string>)
                    return text(item);
                else if constexpr (std::is_same_v<decltype(item), b::TaskCard>)
                    return Py_BuildValue("(sN)",
                                         item.mode == b::TaskCardMode::memory    ? "memory"
                                         : item.mode == b::TaskCardMode::resolve ? "resolve"
                                                                                 : "open",
                                         text(item.projection));
                else
                    return Py_BuildValue("(NNNNN)", text(item.path), text(item.name),
                                         text(item.mime), text(item.caption), text(item.sha256));
            },
            std::exchange(value.content, {}));
        return Py_BuildValue("(KNNNN)", static_cast<unsigned long long>(value.ticket),
                             text(value.scope), text(value.reply_target), text(value.delivery_id),
                             body);
    }
};
template <> struct CheckedPython::converter<b::QueuedSleepNotice> {
    static PyObject* to(context_t ctx, b::QueuedSleepNotice value) {
        return Py_BuildValue("(KNN)", static_cast<unsigned long long>(value.ticket),
                             Backend::converter<std::string>::to(ctx, value.request),
                             Backend::converter<std::string>::to(ctx, value.reply_target));
    }
};
template <> struct CheckedPython::converter<b::QueuedCacheNotice> {
    static PyObject* to(context_t ctx, b::QueuedCacheNotice value) {
        auto projection = std::visit(
            [ctx](auto item) -> PyObject* {
                using T = decltype(item);
                if constexpr (std::is_same_v<T, b::CacheNoticeCard>) {
                    return Py_BuildValue("(sNNNNKKs)", "show",
                                         Backend::converter<std::string>::to(ctx, item.identity),
                                         Backend::converter<std::string>::to(ctx, item.compact),
                                         Backend::converter<std::string>::to(ctx, item.dismiss),
                                         Backend::converter<std::string>::to(ctx, item.disable),
                                         static_cast<unsigned long long>(item.context_tokens),
                                         static_cast<unsigned long long>(item.remaining_seconds),
                                         b::cache_notice_reason(item.fallback).data());
                } else if constexpr (std::is_same_v<T, b::CacheHotResult>) {
                    auto* proposal = item.proposal
                                         ? Backend::converter<std::string>::to(ctx, *item.proposal)
                                         : image::none().release();
                    if (!proposal)
                        return nullptr;
                    return Py_BuildValue("(sNsNN)", "result",
                                         Backend::converter<std::string>::to(ctx, item.identity),
                                         b::cache_hot_outcome(item.outcome).data(), proposal,
                                         PyBool_FromLong(item.proposal_unconfirmed));
                } else
                    return Py_BuildValue("(sN)", "withdraw",
                                         Backend::converter<std::string>::to(ctx, item.identity));
            },
            std::exchange(value.projection, {}));
        if (!projection)
            return nullptr;
        return Py_BuildValue("(KNNN)", static_cast<unsigned long long>(value.ticket),
                             Backend::converter<std::string>::to(ctx, value.request),
                             Backend::converter<std::string>::to(ctx, value.reply_target),
                             projection);
    }
};
template <> struct CheckedPython::converter<b::QueueRouteKey> {
    static PyObject* to(context_t ctx, b::QueueRouteKey value) {
        if (value.remember)
            return Py_BuildValue("(NKN)", Backend::converter<std::string>::to(ctx, value.request),
                                 static_cast<unsigned long long>(value.token), PyBool_FromLong(1));
        return Py_BuildValue("(NK)", Backend::converter<std::string>::to(ctx, value.request),
                             static_cast<unsigned long long>(value.token));
    }
};
template <> struct CheckedPython::converter<b::ToolServiceProviders> {
    static PyObject* to(context_t ctx, b::ToolServiceProviders services) {
        auto count = services.candidates.size();
        return image::sequence(
                   count,
                   [rows = transfer::move(services).candidates, ctx](std::size_t i) mutable {
                       auto* item = &rows[i];
                       Ref dependencies(string_tuple(ctx, item->dependencies));
                       if (!dependencies)
                           return Ref{};
                       auto enabled = Ref(PyBool_FromLong(item->enabled)),
                            controls = Ref(PyBool_FromLong(item->controls)),
                            observer = Ref(PyBool_FromLong(item->community_observer));
                       if (item->execution_extension)
                           return image::receipt(
                               std::exchange(item->id, {}), std::exchange(item->version, {}),
                               transfer::move(enabled), transfer::move(dependencies),
                               transfer::move(controls), transfer::move(observer),
                               Ref(PyBool_FromLong(1)));
                       return image::receipt(std::exchange(item->id, {}),
                                             std::exchange(item->version, {}),
                                             transfer::move(enabled), transfer::move(dependencies),
                                             transfer::move(controls), transfer::move(observer));
                   })
            .release();
    }
};
template <> struct CheckedPython::converter<c::TaskDestinations> {
    static PyObject* to(context_t, c::TaskDestinations value) {
        auto count = value.routes.size();
        return image::sequence(count,
                               [rows = transfer::move(value).routes](std::size_t i) mutable {
                                   auto* route = &rows[i];
                                   return Ref(Py_BuildValue(
                                       "(ssss)", route->endpoint.c_str(), route->channel.c_str(),
                                       route->reply_target.c_str(), route->scope.c_str()));
                               })
            .release();
    }
};
template <> struct CheckedPython::converter<b::QueueRouteSnapshot> {
    static std::optional<b::QueueRouteSnapshot> from(context_t ctx, PyObject* value) {
        if (value == Py_None)
            return b::QueueRouteSnapshot{};
        if (!PyUnicode_CheckExact(value))
            return {};
        auto target = string_value(ctx, value);
        if (!target || target->empty() || target->size() > 64 * 1024 ||
            target->find('\0') != target->npos)
            return {};
        return b::QueueRouteSnapshot{transfer::move(target).value()};
    }
};
template <> struct CheckedPython::converter<b::QueuedHumanPresentation> {
    static PyObject* to(context_t ctx, b::QueuedHumanPresentation value) {
        auto count = value.frames.size();
        auto frames = image::sequence(
            count, [ctx, rows = std::exchange(value.frames, {})](std::size_t i) mutable {
                return Ref(frame_value(ctx, std::exchange(rows[i], {})));
            });
        if (!frames)
            return nullptr;
        return Py_BuildValue("(KNKNKs)", static_cast<unsigned long long>(value.ticket),
                             Backend::converter<std::string>::to(ctx, value.request),
                             static_cast<unsigned long long>(value.route_token), frames.release(),
                             static_cast<unsigned long long>(value.extent),
                             value.kind == b::LocalDeliveryKind::terminal ? "terminal" : "preview");
    }
};
}
namespace pal::native_v1::bootstrap {
namespace {
using Backend = portal::CheckedPython;
class Gil {
    PyGILState_STATE state_ = PyGILState_Ensure();

  public:
    ~Gil() {
        PyGILState_Release(state_);
    }
};
// The selected lane supplies the typed failure, including unconfirmed
// extent for calls that may already have reached the Python owner.
template <class T, class Operation, class... Args>
T checked(T failure, Operation operation, Args... args) noexcept {
    Gil gil;
    auto result = operation(transfer::move(args)...);
    if (!PyErr_Occurred()) {
        if constexpr (std::is_same_v<decltype(result), std::optional<T>>) {
            if (result)
                return transfer::move(result).value();
        } else
            return result;
    }
    PyErr_Clear();
    std::fputs("Native physical queue: Portal language operation refused\n", stderr);
    return failure;
}
class PythonTextPort final : public PluginTextPort {
    std::string token_;

  public:
    explicit PythonTextPort(std::string token) : token_(transfer::move(token)) {}
    PluginTextRead take() noexcept override {
        return checked(PluginTextRead{}, [this] {
            auto port = Backend::bind<portal::import_symbols::take_text_request>(
                "pal.plugins.native_text_mailbox");
            return port(token_);
        });
    }
    bool settle(std::string ticket, TextRunResult result) noexcept override {
        return checked(
            false,
            [this](auto ticket, auto result) {
                auto port = Backend::bind<portal::import_symbols::settle_text_request>(
                    "pal.plugins.native_text_mailbox");
                return port(token_, transfer::move(ticket), transfer::move(result)) == 1;
            },
            transfer::move(ticket), transfer::move(result));
    }
};
inline constexpr std::string_view installed_channel_adapter =
    "pal.channel.native_installed_provider";
class PythonPort final : public HumanQueuePort {
    ChannelGeneration generation_;
    bool activity_ = false;
    int echo_fd_ = -1;
    channel::CommandMenu menu_;
    std::string module_, ticket_;
    struct Hooks {
        Backend::Binding<portal::import_symbols::open_channel_generation> installed_open;
        Backend::Binding<portal::import_symbols::open_queue> open;
        Backend::Binding<portal::import_symbols::take_input> input;
        Backend::Binding<portal::import_symbols::route_snapshot> snapshot;
        Backend::Binding<portal::import_symbols::submit> submit;
        Backend::Binding<portal::import_symbols::submit_sleep_notice> notice;
        Backend::Binding<portal::import_symbols::submit_task_notice> task;
        Backend::Binding<portal::import_symbols::submit_cache_notice> cache;
        Backend::Binding<portal::import_symbols::take_receipt> receipt;
        Backend::Binding<portal::import_symbols::close_queue> close;
    };
    std::optional<Hooks> hooks_;
    int fd_ = -1;
    bool attempted_ = false, interactive_ = false, sleep_notice_ = false,
         model_confirmation_ = false, cache_notice_ = false, cache_hot_result_ = false,
         reset_confirmation_ = false, model_menu_ = false, control_panel_ = false,
         task_notice_ = false;
    std::optional<HumanRouteFacts> task_default_;

  public:
    explicit PythonPort(std::string module, std::string ticket, channel::CommandMenu menu,
                        ChannelGeneration generation)
        : generation_(transfer::move(generation)), menu_(transfer::move(menu)),
          module_(transfer::move(module)), ticket_(transfer::move(ticket)) {}
    ~PythonPort() override {
        if (attempted_ || hooks_)
            (void)close();
    }
    bool open(std::string root, channel::ExternalChannelDeclaration value) noexcept override {
        return checked(
            false,
            [this](auto root, auto value) {
                hooks_.emplace();
                auto module = module_.c_str();
                bool installed = module_ == installed_channel_adapter;
                if (installed && generation_.first_ticket.empty())
                    return false;
                if (installed)
                    hooks_->installed_open.load(module);
                else
                    hooks_->open.load(module);
                hooks_->input.load(module);
                hooks_->snapshot.load(module);
                hooks_->submit.load(module);
                hooks_->receipt.load(module);
                hooks_->close.load(module);
                if (PyErr_Occurred())
                    return false;
                attempted_ = true;
                auto opened =
                    installed
                        ? hooks_->installed_open(
                              transfer::move(root), std::exchange(value.endpoint, {}),
                              std::exchange(value.kind, {}), std::exchange(value.provider, {}),
                              std::exchange(value.version, {}), ticket_, std::exchange(menu_, {}),
                              generation_.first_ticket)
                        : hooks_->open(
                              transfer::move(root), std::exchange(value.endpoint, {}),
                              std::exchange(value.kind, {}), std::exchange(value.provider, {}),
                              std::exchange(value.version, {}), ticket_, std::exchange(menu_, {}));
                if (!opened)
                    return false;
                auto receipt = transfer::move(opened).value();
                fd_ = receipt.fd;
                if (installed && fd_ >= 0) {
                    auto echo = Backend::bind<portal::import_symbols::channel_echo_fd>(module);
                    if (PyErr_Occurred())
                        return false;
                    auto descriptor = echo(ticket_);
                    if (!descriptor || *descriptor < -1)
                        return false;
                    if (*descriptor >= 0) {
                        auto activity =
                            Backend::bind<portal::import_symbols::channel_tool_activity>(module);
                        if (PyErr_Occurred())
                            return false;
                        auto enabled = activity(ticket_);
                        if (!enabled || (*enabled != 0 && *enabled != 1))
                            return false;
                        activity_ = *enabled == 1;
                    }
                    echo_fd_ = *descriptor;
                }
                interactive_ = receipt.interactive;
                sleep_notice_ = receipt.sleep_notice;
                model_confirmation_ = receipt.model_confirmation;
                cache_notice_ = receipt.cache_notice;
                cache_hot_result_ = receipt.cache_hot_result;
                reset_confirmation_ = receipt.reset_confirmation;
                model_menu_ = receipt.model_menu;
                control_panel_ = receipt.control_panel;
                if (cache_notice_)
                    hooks_->cache.load(module);
                task_notice_ = receipt.task_notice;
                if (receipt.task_default)
                    task_default_.emplace(transfer::move(receipt).task_default.value());
                else
                    task_default_.reset();
                if (task_notice_)
                    hooks_->task.load(module);
                if (sleep_notice_)
                    hooks_->notice.load(module);
                return fd_ >= 0;
            },
            transfer::move(root), transfer::move(value));
    }
    bool tool_activity() const noexcept override {
        return activity_;
    }
    int echo_fd() const noexcept override {
        return echo_fd_;
    }
    bool interaction_capable() const noexcept override {
        return interactive_;
    }
    bool model_confirmation_capable() const noexcept override {
        return model_confirmation_;
    }
    bool reset_confirmation_capable() const noexcept override {
        return reset_confirmation_;
    }
    bool model_menu_capable() const noexcept override {
        return model_menu_;
    }
    bool control_panel_capable() const noexcept override {
        return control_panel_;
    }
    bool sleep_notice_capable() const noexcept override {
        return sleep_notice_;
    }
    bool cache_notice_capable() const noexcept override {
        return cache_notice_;
    }
    bool cache_hot_result_capable() const noexcept override {
        return cache_hot_result_;
    }
    LocalDeliveryCode submit_cache_notice(QueuedCacheNotice value) noexcept override {
        if (!cache_notice_)
            return LocalDeliveryCode::wrong_route;
        auto result = checked(
            -2, [this](auto value) { return hooks_->cache(ticket_, transfer::move(value)); },
            transfer::move(value));
        return result == 0    ? LocalDeliveryCode::ok
               : result == 1  ? LocalDeliveryCode::busy
               : result == -1 ? LocalDeliveryCode::wrong_route
                              : LocalDeliveryCode::io;
    }
    LocalDeliveryCode submit_task_notice(QueuedTaskNotice value) noexcept override {
        if (!task_notice_)
            return LocalDeliveryCode::wrong_route;
        auto result = checked(
            -2, [this](auto value) { return hooks_->task(ticket_, transfer::move(value)); },
            transfer::move(value));
        return result == 0    ? LocalDeliveryCode::ok
               : result == 1  ? LocalDeliveryCode::busy
               : result == -1 ? LocalDeliveryCode::wrong_route
                              : LocalDeliveryCode::cleanup;
    }
    LocalDeliveryCode submit_sleep_notice(QueuedSleepNotice value) noexcept override {
        if (!sleep_notice_)
            return LocalDeliveryCode::wrong_route;
        auto result = checked(
            -1, [this](auto value) { return hooks_->notice(ticket_, transfer::move(value)); },
            transfer::move(value));
        return result == 0   ? LocalDeliveryCode::ok
               : result == 1 ? LocalDeliveryCode::busy
                             : LocalDeliveryCode::io;
    }
    std::string auth_fields() noexcept override {
        if (module_ != installed_channel_adapter)
            return {};
        return checked(std::string{}, [this] {
            auto name = module_.c_str();
            auto port = Backend::bind<portal::import_symbols::channel_auth_fields>(name);
            return port(ticket_);
        });
    }
    IngressFence fence(bool pause) noexcept override {
        if (module_ != installed_channel_adapter)
            return IngressFence::unsupported;
        return checked(IngressFence::failed, [this, pause] {
            auto name = module_.c_str();
            auto port = Backend::bind<portal::import_symbols::fence_channel_queue>(name);
            auto code = port(ticket_, pause ? 1 : 0);
            return code == 0   ? IngressFence::ready
                   : code == 1 ? IngressFence::busy
                               : IngressFence::failed;
        });
    }
    int wake_fd() noexcept override {
        return fd_;
    }
    QueuedHumanIngress take_input() noexcept override {
        if (!hooks_)
            return QueueRead::failed;
        return checked(QueuedHumanIngress{QueueRead::failed},
                       [this] { return hooks_->input(ticket_); });
    }
    std::optional<HumanRouteFacts> task_default() const noexcept override {
        if (fd_ < 0 || !task_notice_)
            return {};
        return task_default_;
    }
    QueueRouteSnapshot route_snapshot(QueueRouteKey key) noexcept override {
        if (!hooks_)
            return {};
        return checked(
            QueueRouteSnapshot{},
            [this](auto key) { return hooks_->snapshot(ticket_, transfer::move(key)); },
            transfer::move(key));
    }
    LocalDeliveryCode submit(QueuedHumanPresentation value) noexcept override {
        if (!hooks_)
            return LocalDeliveryCode::io;
        auto result = checked(
            -1, [this](auto value) { return hooks_->submit(ticket_, transfer::move(value)); },
            transfer::move(value));
        return result == 0   ? LocalDeliveryCode::ok
               : result == 1 ? LocalDeliveryCode::busy
                             : LocalDeliveryCode::io;
    }
    QueuedHumanDelivery take_receipt() noexcept override {
        if (!hooks_)
            return QueueRead::failed;
        return checked(QueuedHumanDelivery{QueueRead::failed},
                       [this] { return hooks_->receipt(ticket_); });
    }
    bool close() noexcept override {
        interactive_ = false;
        sleep_notice_ = false;
        task_notice_ = false;
        task_default_.reset();
        model_confirmation_ = false;
        cache_notice_ = false;
        cache_hot_result_ = false;
        reset_confirmation_ = false;
        model_menu_ = false;
        control_panel_ = false;
        bool clean = true;
        if (attempted_) {
            attempted_ = false;
            clean = checked(false, [this] { return hooks_->close(ticket_) == 0; });
        }
        if (hooks_) {
            Gil gil;
            hooks_.reset(); // all Python references retire before interpreter finalization
        }
        return clean;
    }
};
class PythonReviewBinding final : public ReviewBindingOperation {
    std::string module_;
    ReviewProviderSelection selection_;

  public:
    PythonReviewBinding(std::string module, ReviewProviderSelection selection)
        : module_(transfer::move(module)), selection_(transfer::move(selection)) {}
    ReviewBindingProof invoke() noexcept override {
        return checked(ReviewBindingProof{ReviewBindingCode::unconfirmed,
                                          {},
                                          {},
                                          {},
                                          false,
                                          "Physical Memory binding observation unavailable"},
                       [this] {
                           auto module = module_.c_str();
                           auto port =
                               Backend::bind<portal::import_symbols::review_binding_facet>(module);
                           return port(selection_.root, selection_.provider, selection_.generation);
                       });
    }
};
class PythonReviewSource final : public ReviewSourceOperation {
    std::string root_;

  public:
    explicit PythonReviewSource(std::string root) : root_(transfer::move(root)) {}
    ReviewSourceReceipt invoke(std::string source) noexcept override {
        return checked(
            ReviewSourceReceipt{review::FacetCode::unavailable,
                                "Memory proposal producer verification unavailable."},
            [this](auto source) {
                auto port = Backend::bind<portal::import_symbols::review_source_facet>(
                    "pal.bunshin.native_memory_source_facade");
                return port(root_, transfer::move(source));
            },
            transfer::move(source));
    }
};
class PythonMutationOperation final : public mutation::Operation {
    std::string module_;
    ReviewProviderSelection selection_;

  public:
    PythonMutationOperation(std::string module, ReviewProviderSelection selection)
        : module_(transfer::move(module)), selection_(transfer::move(selection)) {}
    mutation::Reply invoke(mutation::Request request) noexcept override {
        if (request.provider != selection_.provider || selection_.generation.empty())
            return {mutation::Evidence::not_started, selection_.provider, {}, {}, {}, {}};
        return checked(
            mutation::Reply{},
            [this](auto request) {
                auto module = module_.c_str();
                auto port = Backend::bind<portal::import_symbols::mutation_facet>(module);
                return port(selection_.root, selection_.generation, transfer::move(request),
                            selection_.embedding);
            },
            transfer::move(request));
    }
};
class PythonRecallOperation final : public recall::Operation {
    std::string module_;
    ReviewProviderSelection selection_;

  public:
    PythonRecallOperation(std::string module, ReviewProviderSelection selection)
        : module_(transfer::move(module)), selection_(transfer::move(selection)) {}
    void start(uv_loop_s*, recall::Query request,
               std::unique_ptr<recall::Reply> reply) noexcept override {
        recall::FacetReply unavailable{
            false, selection_.provider, {}, {}, "Memory recall provider unavailable."};
        if (request.provider != selection_.provider || selection_.generation.empty())
            return reply->finish(transfer::move(unavailable));
        reply->finish(checked(
            transfer::move(unavailable),
            [this](auto request) {
                auto module = module_.c_str();
                auto port = Backend::bind<portal::import_symbols::recall_facet>(module);
                return port(selection_.root, selection_.generation, transfer::move(request),
                            selection_.embedding);
            },
            transfer::move(request)));
    }
};
class PythonReviewOperation final : public ReviewProviderOperation {
    std::string module_;
    ReviewProviderSelection selection_;

  public:
    PythonReviewOperation(std::string module, ReviewProviderSelection selection)
        : module_(transfer::move(module)), selection_(transfer::move(selection)) {}
    review::FacetReply invoke(review::FacetRequest request) noexcept override {
        review::FacetReply unavailable{
            review::FacetCode::unavailable,
            {},
            {},
            {},
            {},
            "Memory review provider operation unavailable or unconfirmed."};
        if (request.provider != selection_.provider)
            return unavailable;
        return checked(
            transfer::move(unavailable),
            [this](auto request) {
                auto module = module_.c_str();
                auto port = Backend::bind<portal::import_symbols::review_facet>(module);
                return port(selection_.root, selection_.generation, transfer::move(request),
                            selection_.embedding);
            },
            transfer::move(request));
    }
};
class PythonRefreshOperation final : public memory::index_refresh::Operation {
    std::string module_;
    ReviewProviderSelection selection_;
    const bool swap_;

  public:
    PythonRefreshOperation(std::string module, ReviewProviderSelection selection, bool swap = false)
        : module_(transfer::move(module)), selection_(transfer::move(selection)), swap_(swap) {}
    memory::index_refresh::Binding binding() const noexcept override {
        return {selection_.root, selection_.provider, selection_.generation};
    }
    memory::index_refresh::Receipt
    invoke(memory::index_refresh::Request request) noexcept override {
        using memory::index_refresh::Receipt;
        if (request.provider && *request.provider != selection_.provider)
            return {memory::index_refresh::Code::refused, {}, {}, "Unknown memory provider"};
        request.provider.emplace(selection_.provider);
        return checked(
            Receipt{memory::index_refresh::Code::unconfirmed,
                    {},
                    {},
                    "Memory index refresh outcome unavailable or unconfirmed."},
            [this](auto request) {
                auto module = module_.c_str();
                if (swap_) {
                    auto port = Backend::bind<portal::import_symbols::swap_index_facet>(module);
                    return port(selection_.root, selection_.generation, transfer::move(request),
                                selection_.embedding);
                }
                auto port = Backend::bind<portal::import_symbols::refresh_facet>(module);
                return port(selection_.root, selection_.generation, transfer::move(request),
                            selection_.embedding);
            },
            transfer::move(request));
    }
};
class PythonSwapGeneration final : public memory::swap_facet::Operation {
    std::string module_;
    ReviewProviderSelection selection_;
    memory::swap_facet::Source source_;

  public:
    PythonSwapGeneration(std::string module, ReviewProviderSelection selection,
                         memory::swap_facet::Source source)
        : module_(transfer::move(module)), selection_(transfer::move(selection)),
          source_(transfer::move(source)) {}
    memory::swap_facet::Binding binding() const noexcept override {
        return {source_, selection_.provider};
    }
    memory::swap_facet::Reply invoke(memory::swap_facet::Request request) noexcept override {
        return checked(
            memory::swap_facet::Reply{memory::swap_facet::Code::unconfirmed,
                                      {},
                                      {},
                                      {},
                                      {},
                                      "Memory provider generation effect unconfirmed."},
            [this](auto request) {
                auto name = module_.c_str();
                auto port = Backend::bind<portal::import_symbols::swap_generation_facet>(name);
                return port(source_.root, selection_.provider, source_.provider, source_.generation,
                            transfer::move(request), selection_.embedding);
            },
            transfer::move(request));
    }
};
ArchiveTokenizer archive_terms_port() noexcept {
    return [](std::string input) {
        return checked(
            std::string{},
            [](auto input) {
                auto name = "pal.shared.text_search";
                auto port = Backend::bind<portal::import_symbols::archive_terms_facet>(name);
                return port(transfer::move(input));
            },
            transfer::move(input));
    };
}
class PythonReviewFactory final : public ReviewProviderFactory {
    std::string module_;
    ReviewProviderSelection selection_;
    const bool refresh_;
    std::optional<bool> recall_available_, mutation_available_;

  public:
    PythonReviewFactory(std::string module, ReviewProviderSelection selection, bool refresh)
        : module_(transfer::move(module)), selection_(transfer::move(selection)),
          refresh_(refresh) {}
    ArchiveTokenizer archive_tokenizer() noexcept override {
        return archive_terms_port();
    }
    std::unique_ptr<mutation::Operation> make_mutation() noexcept override {
        if (selection_.generation.empty())
            return {};
        if (!mutation_available_)
            mutation_available_.emplace(checked(false, [this] {
                auto name = module_.c_str();
                auto port = Backend::bind<portal::import_symbols::mutation_facet>(name);
                return true;
            }));
        if (!*mutation_available_)
            return {};
        return storage::try_owner<PythonMutationOperation>(module_, selection_);
    }
    std::unique_ptr<recall::Operation> make_recall() noexcept override {
        // Optional for review-only providers. Probe once per mounted factory
        // when the resident actually declares the tool.
        if (selection_.generation.empty())
            return {};
        if (!recall_available_)
            recall_available_.emplace(checked(false, [this] {
                auto name = module_.c_str();
                auto port = Backend::bind<portal::import_symbols::recall_facet>(name);
                return true;
            }));
        if (!*recall_available_)
            return {};
        return storage::try_owner<PythonRecallOperation>(module_, selection_);
    }
    std::unique_ptr<ReviewBindingOperation> make_binding() noexcept override {
        return storage::try_owner<PythonReviewBinding>(module_, selection_);
    }
    std::unique_ptr<ReviewProviderOperation> make() noexcept override {
        if (selection_.generation.empty())
            return {};
        return storage::try_owner<PythonReviewOperation>(module_, selection_);
    }
    std::unique_ptr<memory::index_refresh::Operation> make_refresh() noexcept override {
        if (!refresh_ || selection_.generation.empty())
            return {};
        return storage::try_owner<PythonRefreshOperation>(module_, selection_);
    }
    std::unique_ptr<memory::swap_facet::Operation>
    make_swap_generation(memory::swap_facet::Source source) noexcept override {
        if (!refresh_ || source.root != selection_.root || source.provider.empty() ||
            source.generation.empty() ||
            (!selection_.generation.empty() && (source.provider != selection_.provider ||
                                                source.generation != selection_.generation)))
            return {};
        if (!checked(false, [this] {
                auto name = module_.c_str();
                auto port = Backend::bind<portal::import_symbols::swap_generation_facet>(name);
                auto index = Backend::bind<portal::import_symbols::swap_index_facet>(name);
                return true;
            }))
            return {};
        return storage::try_owner<PythonSwapGeneration>(module_, selection_,
                                                        transfer::move(source));
    }
    std::unique_ptr<memory::index_refresh::Operation> make_swap_index() noexcept override {
        if (!refresh_ || selection_.generation.empty())
            return {};
        if (!checked(false, [this] {
                auto module = module_.c_str();
                auto port = Backend::bind<portal::import_symbols::swap_index_facet>(module);
                return true;
            }))
            return {};
        return storage::try_owner<PythonRefreshOperation>(module_, selection_, true);
    }
};
constexpr char tool_facet_module[] = "pal.execution.native_tool_facet";
class PythonTaskEvents final : public TaskEventSource {
    std::string root_;
    const TaskEventBinding binding_;

  public:
    PythonTaskEvents(std::string root, TaskEventBinding binding)
        : root_(transfer::move(root)), binding_(transfer::move(binding)) {}
    int descriptor() const noexcept override {
        return binding_.descriptor;
    }
    TaskDecision select(TaskSelection selection) noexcept override {
        auto code = checked(
            -1,
            [this](auto selection) {
                const char* module = tool_facet_module;
                auto port = Backend::bind<portal::import_symbols::select_task_action>(module);
                return port(root_, binding_.registration, transfer::move(selection));
            },
            transfer::move(selection));
        return code == 1   ? TaskDecision::accepted
               : code == 2 ? TaskDecision::refused
                           : TaskDecision::uncertain;
    }
    TaskRead take() noexcept override {
        return checked(TaskRead{TaskPoll::failed}, [this] {
            const char* module = tool_facet_module;
            auto port = Backend::bind<portal::import_symbols::take_task_event>(module);
            return port(root_, binding_.registration);
        });
    }
    TaskRead settle(std::string claim, TaskDisposition code) noexcept override {
        return checked(
            TaskRead{TaskPoll::failed},
            [this, code](auto claim) {
                const char* module = tool_facet_module;
                auto port = Backend::bind<portal::import_symbols::settle_task_event>(module);
                return port(root_, binding_.registration, transfer::move(claim),
                            static_cast<unsigned>(code));
            },
            transfer::move(claim));
    }
};
TaskEventBinding resolve_task_events(std::string root, std::uint64_t generation) noexcept {
    return checked(
        TaskEventBinding{},
        [generation](auto root) {
            auto port =
                Backend::bind<portal::import_symbols::task_event_binding>(tool_facet_module);
            return port(transfer::move(root), ToolGeneration{generation});
        },
        transfer::move(root));
}
class PythonToolFacet final : public ToolFacet {
    const std::string root_;
    const std::string producer_;
    bool turn_destinations_ = false;
    // Initial binding precedes publication. Stage, start and release share the
    // facet worker. A suspended transform continues against its pinned table.
    std::map<std::uint64_t, execution::admission::Table> rules_;

  public:
    PythonToolFacet(std::string root, std::string producer)
        : root_(transfer::move(root)), producer_(transfer::move(producer)) {}
    std::variant<ToolFacetManifest, std::string> describe() noexcept override {
        auto raw = checked(std::string{}, [this] {
            const char* module = tool_facet_module;
            auto port = Backend::bind<portal::import_symbols::describe_tool_facet>(module);
            return port(root_);
        });
        if (raw.empty())
            return std::string("tool facet describe transport failed");
        auto parsed = parse_tool_facet_manifest(transfer::move(raw));
        if (std::holds_alternative<std::string>(parsed))
            return std::get<std::string>(transfer::move(parsed));
        auto declared = std::get<DeclaredTools>(transfer::move(parsed));
        turn_destinations_ = declared.manifest.turn_destinations;
        rules_.insert_or_assign(declared.manifest.generation, std::exchange(declared.rules, {}));
        return transfer::move(declared).manifest;
    }
    struct Probed final : FacetReplyPort<int> {
        FacetReplyOwner<ToolBindingOutcome> reply;
        std::uint64_t generation;
        explicit Probed(std::uint64_t id) : generation(id) {}
        void finish(int code) noexcept override {
            if (code != 0 && code != 1)
                return reply->finish(std::string("provider idle proof unavailable"));
            reply->finish(ToolBindingIdle{generation, code == 0});
        }
    };
    struct Released final : FacetReplyPort<int> {
        FacetReplyOwner<ToolBindingOutcome> reply;
        std::uint64_t generation;
        std::string error;
        Released(std::uint64_t id, std::string detail)
            : generation(id), error(transfer::move(detail)) {}
        void finish(int code) noexcept override {
            if (code) {
                if (error.empty())
                    error.assign("tool generation cleanup failed");
                else
                    error.append("; rollback failed");
            }
            if (error.empty())
                reply->finish(ToolBindingReleased{generation});
            else
                reply->finish(std::exchange(error, {}));
        }
    };
    void start_bindings(ToolBindingWork work,
                        FacetReplyOwner<ToolBindingOutcome> reply) noexcept override {
        auto release = [this](std::uint64_t id, std::string diagnostic,
                              FacetReplyOwner<ToolBindingOutcome> reply) {
            rules_.erase(id);
            auto done = storage::try_owner<Released>(id, transfer::move(diagnostic));
            if (!done)
                return reply->finish(std::string("tool generation retirement allocation failed"));
            done->reply.reset(reply.release());
            int code = checked(
                -1,
                [this, id](FacetReplyOwner<int> done) {
                    auto port =
                        Backend::bind<portal::import_symbols::start_release_tool_generation>(
                            tool_facet_module);
                    return port(root_, ToolGeneration{id}, transfer::move(done));
                },
                transfer::move(done));
            if (code != 0)
                std::fputs("Tool generation retirement submission refused\n", stderr);
        };
        if (auto* probe = std::get_if<ToolBindingProbe>(&work)) {
            auto done = storage::try_owner<Probed>(probe->generation);
            if (!done)
                return reply->finish(std::string("idle proof allocation failed"));
            done->reply.reset(reply.release());
            int code = checked(
                -1,
                [this, generation = probe->generation](auto provider, FacetReplyOwner<int> done) {
                    auto port = Backend::bind<portal::import_symbols::start_probe_tool_idle>(
                        tool_facet_module);
                    return port(root_, ToolGeneration{generation}, transfer::move(provider),
                                transfer::move(done));
                },
                std::exchange(probe->provider, {}), transfer::move(done));
            if (code)
                std::fputs("Tool idle probe submission refused\n", stderr);
            return;
        }
        if (auto* request = std::get_if<ToolBindingRelease>(&work))
            return release(request->generation, {}, transfer::move(reply));
        auto change = std::get<ToolBindingChange>(transfer::move(work));
        auto generation = change.generation;
        bool changes_source = !producer_.empty() && change.provider == producer_;
        bool attach = change.attach;
        auto raw = checked(
            std::string{},
            [this](auto change) {
                auto port =
                    Backend::bind<portal::import_symbols::stage_tool_binding>(tool_facet_module);
                return port(root_, transfer::move(change));
            },
            transfer::move(change));
        if (raw.empty())
            return reply->finish(std::string("tool generation staging transport failed"));
        auto parsed = parse_tool_facet_manifest(raw);
        if (auto* declared = std::get_if<DeclaredTools>(&parsed);
            declared && declared->manifest.generation == generation) {
            auto ready = std::exchange(declared->manifest, {});
            if (!rules_.emplace(generation, std::exchange(declared->rules, {})).second)
                return reply->finish(std::string("duplicate authorization generation"));
            if (!changes_source)
                return reply->finish(transfer::move(ready));
            auto binding = resolve_task_events(root_, generation);
            if (!attach && binding.descriptor == -1)
                return reply->finish(TaskBinding{transfer::move(ready), {}});
            if (attach && binding.descriptor >= 0) {
                auto source = storage::try_owner<PythonTaskEvents>(root_, transfer::move(binding));
                if (source)
                    return reply->finish(
                        TaskBinding{transfer::move(ready), transfer::move(source)});
            }
            return release(generation, "task event staging failed", transfer::move(reply));
        }
        auto envelope = ir::Json::parse(raw, nullptr, false);
        auto diagnostic = std::holds_alternative<std::string>(parsed)
                              ? std::get<std::string>(transfer::move(parsed))
                              : std::string("staged tool generation mismatch");
        if (envelope.is_object() &&
            ((envelope.contains("ok") && envelope["ok"] == true) ||
             (envelope.contains("rollback") && envelope["rollback"] == true)))
            return release(generation, transfer::move(diagnostic), transfer::move(reply));
        reply->finish(transfer::move(diagnostic));
    }
    void start_deadline(std::uint64_t generation, channel::TaskDestinations routes,
                        DeadlineReplyOwner reply) noexcept override {
        auto code = checked(
            -1,
            [this, generation](auto routes, auto reply) {
                auto port = Backend::bind<portal::import_symbols::start_service_deadline>(
                    tool_facet_module);
                return port(root_, ToolGeneration{generation}, transfer::move(routes),
                            transfer::move(reply));
            },
            transfer::move(routes), transfer::move(reply));
        if (code != 0)
            std::fputs("Native service deadline submission refused\n", stderr);
    }
    void start_control(std::uint64_t generation, std::string wire,
                       ControlReplyOwner reply) noexcept override {
        auto code = checked(
            -1,
            [this, generation](auto wire, auto reply) {
                auto port = Backend::bind<portal::import_symbols::start_control_generation>(
                    tool_facet_module);
                return port(root_, ToolGeneration{generation}, transfer::move(wire),
                            transfer::move(reply));
            },
            transfer::move(wire), transfer::move(reply));
        if (code != 0)
            std::fputs("Native control submission refused\n", stderr);
    }
    void start(ToolFacetInvokeRequest request, ToolReplyOwner reply) noexcept override {
        auto table = rules_.find(request.generation);
        if (table == rules_.end())
            return reply->finish({});
        auto rule = table->second.find(request.alias);
        if (rule == table->second.end() || rule->second.canonical != request.canonical ||
            rule->second.visibility != request.mode)
            return reply->finish({});
        auto generation = request.generation;
        auto code = checked(
            -1,
            [this, generation, rule = rule->second](auto request, auto reply) {
                auto port = Backend::bind<portal::import_symbols::start_tool_invocation_v2>(
                    tool_facet_module);
                return port(root_, ToolGeneration{generation},
                            AdmittedInvocation{transfer::move(request), rule},
                            transfer::move(reply));
            },
            transfer::move(request), transfer::move(reply));
        if (code != 0)
            std::fputs("Native tool submission refused\n", stderr);
    }
    bool lifecycle(ToolFacetLifecycleKind kind, std::string turn_id,
                   std::optional<channel::UserRoute> origin,
                   channel::TaskDestinations destinations) noexcept override {
        return checked(
            false,
            [this, kind](auto turn_id, auto origin, auto destinations) {
                const char* module = tool_facet_module;
                auto port = Backend::bind<portal::import_symbols::lifecycle_tool_facet>(module);
                const bool authorized =
                    (!producer_.empty() || turn_destinations_) && origin.has_value();
                auto route = authorized ? transfer::move(origin).value() : channel::UserRoute{};
                if (!authorized) {
                    route.reply_target.clear();
                    destinations.routes.clear();
                } else if (!turn_destinations_) {
                    auto omitted = std::ranges::remove_if(
                        destinations.routes, [](std::string_view scope) { return scope.empty(); },
                        &channel::UserRoute::scope);
                    destinations.routes.erase(omitted.begin(), omitted.end());
                }
                return port(root_, static_cast<unsigned>(kind), transfer::move(turn_id),
                            std::exchange(route.endpoint, {}), std::exchange(route.channel, {}),
                            std::exchange(route.reply_target, {}), std::exchange(route.scope, {}),
                            transfer::move(destinations)) == 0;
            },
            transfer::move(turn_id), transfer::move(origin), transfer::move(destinations));
    }
    bool asynchronous_delivery() const noexcept override {
        return true;
    }
    void start_delivery(std::string token, ToolFacetDeliveryAction action,
                        FacetReplyOwner<int> reply) noexcept override {
        auto submitted = checked(
            -1,
            [this, action](auto token, auto reply) {
                auto port =
                    Backend::bind<portal::import_symbols::start_tool_delivery>(tool_facet_module);
                return port(root_, transfer::move(token), static_cast<unsigned>(action),
                            transfer::move(reply));
            },
            transfer::move(token), transfer::move(reply));
        if (submitted != 0)
            std::fputs("Native tool delivery submission refused\n", stderr);
    }
};
class PythonToolRetirement final : public ToolFacetRetirement {
    const std::string root_;

  public:
    explicit PythonToolRetirement(std::string root) : root_(transfer::move(root)) {}
    bool close() noexcept override {
        return checked(false, [this] {
            const char* module = tool_facet_module;
            auto port = Backend::bind<portal::import_symbols::close_tool_facet>(module);
            return port(root_) == 0;
        });
    }
};
// Lazy image-owned interpreter. The native physical owner lane invokes
// both creation and retirement. The injected test host may instead borrow
// its explicitly initialized interpreter.
// The loader already authenticated this image. Sibling Portal modules
// belong to its bundle even when the Python launcher lives elsewhere.
bool publish_image_location() noexcept {
    Dl_info image{};
    if (!interop::image_location(&publish_image_location, &image) || !image.dli_fname ||
        image.dli_fname[0] != '/')
        return false;
    portal::image::Object value(PyUnicode_DecodeFSDefault(image.dli_fname));
    return value && PySys_SetObject("_pal_language_image", value.get()) == 0;
}
class PythonLanguagePorts final : public LanguagePortFactory {
    std::optional<LanguageRuntimeOptions> options_;
    PyThreadState* saved_ = nullptr; // CPython ABI token, restored exactly once
    std::optional<ThreadAffinity> owner_;
    bool attempted_ = false, cleanup_ok_ = true;
    bool initialize() noexcept {
        if (!options_)
            return Py_IsInitialized();
        if (saved_)
            return owner_ && owner_->here();
        if (attempted_ || Py_IsInitialized())
            return false;
        attempted_ = true;
        owner_.emplace();
        PyConfig config;
        PyConfig_InitPythonConfig(&config);
        config.use_environment = 0;
        config.safe_path = 1;
        config.install_signal_handlers = 0;
        config.write_bytecode = 0;
        auto status = PyConfig_SetBytesString(&config, &config.program_name,
                                              options_->python_executable.c_str());
        const bool failed =
            PyStatus_Exception(status) || PyStatus_Exception(Py_InitializeFromConfig(&config));
        PyConfig_Clear(&config);
        if (failed) {
            std::fputs("Native physical language: interpreter initialization refused\n", stderr);
            cleanup_ok_ = false;
            return false;
        }
        auto* paths = PySys_GetObject("path"); // local borrowed CPython ABI value
        bool valid = paths && PyList_Check(paths) && publish_image_location();
        for (auto it = options_->search_paths.rbegin();
             valid && it != options_->search_paths.rend(); ++it) {
            portal::image::Object value(PyUnicode_DecodeFSDefault(it->c_str()));
            valid = value && PyList_Insert(paths, 0, value.get()) == 0;
        }
        if (!valid) {
            PyErr_Clear();
            cleanup_ok_ = Py_FinalizeEx() == 0;
            std::fputs("Native physical language: explicit import roots refused\n", stderr);
            return false;
        }
        saved_ = PyEval_SaveThread();
        return true;
    }

  public:
    explicit PythonLanguagePorts(std::optional<LanguageRuntimeOptions> options)
        : options_(transfer::move(options)) {}
    std::unique_ptr<HumanQueuePort> create(std::string module, std::string ticket,
                                           channel::CommandMenu menu,
                                           ChannelGeneration generation) noexcept override {
        if (!initialize())
            return {};
        return storage::try_owner<PythonPort>(transfer::move(module), transfer::move(ticket),
                                              transfer::move(menu), transfer::move(generation));
    }
    bool refresh_channel_menu(ChannelGeneration generation,
                              channel::CommandMenu menu) noexcept override {
        if (generation.first_ticket.empty() || !Py_IsInitialized())
            return false;
        return checked(
            false,
            [](auto generation, auto menu) {
                auto module = installed_channel_adapter.data();
                auto port = Backend::bind<portal::import_symbols::refresh_channel_menu>(module);
                return port(std::exchange(generation.first_ticket, {}), transfer::move(menu)) == 0;
            },
            transfer::move(generation), transfer::move(menu));
    }
    ChannelRelease release_channel(std::string module,
                                   ChannelGeneration generation) noexcept override {
        if (module != installed_channel_adapter)
            return ChannelRelease::unsupported;
        if (generation.first_ticket.empty() || !Py_IsInitialized())
            return ChannelRelease::failed;
        return checked(
            ChannelRelease::failed,
            [name = module.c_str()](auto generation) {
                auto port = Backend::bind<portal::import_symbols::release_channel_generation>(name);
                auto code = port(std::exchange(generation.first_ticket, {}));
                return code == 0   ? ChannelRelease::released
                       : code == 1 ? ChannelRelease::busy
                                   : ChannelRelease::failed;
            },
            transfer::move(generation));
    }
    std::function<bool(std::string)> observation_port(std::string root) noexcept override {
        if (!initialize())
            return {};
        return [root = transfer::move(root)](std::string frame) {
            return checked(
                       -1,
                       [root](auto frame) {
                           auto port = Backend::bind<portal::import_symbols::post_core_observation>(
                               "pal.shared.native_observations");
                           return port(std::string(root), transfer::move(frame));
                       },
                       transfer::move(frame)) == 1;
        };
    }
    ArchiveTokenizer archive_tokenizer() noexcept override {
        if (!initialize())
            return {};
        return archive_terms_port();
    }
    std::unique_ptr<ReviewProviderFactory> create_review(std::string module,
                                                         ReviewProviderSelection selection,
                                                         bool index_refresh) noexcept override {
        if (has_native_review_image(module, selection.provider) || !initialize())
            return {};
        if (!checked(false, [name = module.c_str(), index_refresh] {
                {
                    auto port = Backend::bind<portal::import_symbols::review_facet>(name);
                    auto binding =
                        Backend::bind<portal::import_symbols::review_binding_facet>(name);
                }
                if (index_refresh) {
                    auto refresh = Backend::bind<portal::import_symbols::refresh_facet>(name);
                }
                return true;
            }))
            return {};
        return storage::try_owner<PythonReviewFactory>(transfer::move(module),
                                                       transfer::move(selection), index_refresh);
    }
    std::unique_ptr<ReviewSourceOperation>
    create_bunshin_review_source(std::string root) noexcept override {
        if (!initialize())
            return {};
        return storage::try_owner<PythonReviewSource>(transfer::move(root));
    }
    ToolFacetScope create_tool_facet(std::string root, ToolFacetMount mount) noexcept override {
        if (!initialize())
            return {};
        auto facet = storage::try_owner<PythonToolFacet>(root, mount.owned_provider);
        auto retirement = storage::try_owner<PythonToolRetirement>(root);
        if (!facet || !retirement)
            return {};
        bool opened = checked(
            false,
            [root, provider = mount.owned_provider](auto services) {
                const char* module = tool_facet_module;
                auto open =
                    Backend::bind<portal::import_symbols::open_installed_tool_facet>(module);
                auto describe = Backend::bind<portal::import_symbols::describe_tool_facet>(module);
                auto stage = Backend::bind<portal::import_symbols::stage_tool_binding>(module);
                auto release =
                    Backend::bind<portal::import_symbols::start_release_tool_generation>(module);
                (void)stage;
                (void)release;
                auto invoke =
                    Backend::bind<portal::import_symbols::start_tool_invocation_v2>(module);
                auto lifecycle =
                    Backend::bind<portal::import_symbols::lifecycle_tool_facet>(module);
                auto settle = Backend::bind<portal::import_symbols::start_tool_delivery>(module);
                auto close = Backend::bind<portal::import_symbols::close_tool_facet>(module);
                (void)describe;
                (void)invoke;
                (void)lifecycle;
                (void)settle;
                (void)close;
                return open(root, provider, transfer::move(services)) == 0;
            },
            std::exchange(mount.services, {}));
        if (!opened) {
            cleanup_ok_ = false;
            return {};
        }
        std::unique_ptr<TaskEventSource> events, observations;
        auto observation = checked(TaskEventBinding{}, [root] {
            auto port =
                Backend::bind<portal::import_symbols::tool_observation_binding>(tool_facet_module);
            return port(root);
        });
        if (observation.descriptor != -1) {
            if (observation.descriptor >= 0)
                observations.reset(
                    storage::try_owner<PythonTaskEvents>(root, transfer::move(observation))
                        .release());
            if (!observations) {
                if (!retirement->close())
                    cleanup_ok_ = false;
                return {};
            }
        }
        if (!mount.owned_provider.empty()) {
            auto binding = resolve_task_events(root, 1);
            if (binding.descriptor != -1) {
                if (binding.descriptor >= 0)
                    events.reset(storage::try_owner<PythonTaskEvents>(transfer::move(root),
                                                                      transfer::move(binding))
                                     .release());
                if (!events) {
                    if (!retirement->close())
                        cleanup_ok_ = false;
                    return {};
                }
            }
        }
        return {transfer::move(facet), transfer::move(retirement), transfer::move(events),
                transfer::move(observations)};
    }
    std::unique_ptr<PluginTextPort> create_text(std::string token) noexcept override {
        if (!Py_IsInitialized() || token.size() != 32 ||
            token.find_first_not_of("0123456789abcdef") != std::string::npos)
            return {};
        return storage::try_owner<PythonTextPort>(transfer::move(token));
    }
    bool retire(bool all_joined) noexcept override {
        if (!options_)
            return all_joined;
        if (!all_joined || !cleanup_ok_)
            return false;
        if (!saved_)
            return true;
        if (!owner_ || !owner_->here())
            return false;
        PyEval_RestoreThread(std::exchange(saved_, nullptr));
        cleanup_ok_ = Py_FinalizeEx() == 0;
        return cleanup_ok_;
    }
    // An unresolved physical receipt forbids finalization. The host retains
    // the loaded image through process exit instead of unloading live code.
    ~PythonLanguagePorts() override = default;
};
}
std::unique_ptr<LanguagePortFactory>
make_python_language_ports(std::optional<LanguageRuntimeOptions> options) noexcept {
    return storage::try_owner<PythonLanguagePorts>(transfer::move(options));
}
}
