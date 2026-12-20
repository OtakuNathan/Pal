#include "python_human_queue.hpp"
#include "tool_failure.hpp"
#include "review_image.hpp"
#include "../prompt/layout.hpp"
#include "text_exchange.hpp"
#include "portal/backends/python_api.h"
#include <limits>
#include <array>
#include <cctype>
#include <cstdio>
#include <thread>
#include <dlfcn.h>
#include "../execution/admission.hpp"
namespace pal::native_v1::bootstrap {
struct AdmittedInvocation {
    ToolFacetInvokeRequest request;
    execution::admission::Rule rule;
};
}
#define PORTAL_IMPORT_DEF "human_queue_import.def"
#include "portal/portal.h"
#include "python_import.hpp"
namespace portal {
using EmbeddingBackend = CheckedPython;
}
#include "../live/embedding_facet_converters.hpp"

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
PyObject* string_tuple(Backend::context_t& ctx, std::vector<std::string> values) {
    Ref items(PyTuple_New(static_cast<Py_ssize_t>(values.size())));
    if (!items)
        return nullptr;
    for (std::size_t i = 0; i < values.size(); ++i) {
        auto* item = Backend::converter<std::string>::to(ctx, std::move(values[i]));
        if (!item)
            return nullptr;
        PyTuple_SET_ITEM(items.get(), static_cast<Py_ssize_t>(i), item);
    }
    return items.release();
}
std::optional<std::string> string_value(Backend::context_t& ctx, PyObject* item) {
    auto result = Backend::converter<std::string>::from(ctx, item);
    if (!result)
        return {};
    return std::move(*result);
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
PyObject* frame_value(Backend::context_t& ctx, c::HumanFrame frame) {
    return std::visit(
        [&ctx](auto value) -> PyObject* {
            using T = decltype(value);
            if constexpr (std::is_same_v<T, c::TextDelta>)
                return Py_BuildValue(
                    "(sN)", "text",
                    Backend::converter<std::string>::to(ctx, std::move(value.text)));
            else if constexpr (std::is_same_v<T, c::ControlText>)
                return Py_BuildValue(
                    "(sN)", "text",
                    Backend::converter<std::string>::to(ctx, std::move(value.human)));
            else if constexpr (std::is_same_v<T, c::Completed>)
                return Py_BuildValue(
                    "(sss)", "complete",
                    value.kind == c::CompletionKind::generation ? "generation" : "control",
                    value.reason == c::FinishReason::stop ? "stop" : "interrupted");
            else if constexpr (std::is_same_v<T, c::PresentationFailure>)
                return Py_BuildValue(
                    "(ssN)", "failure",
                    value.kind == c::FailureKind::terminal ? "terminal" : "generation",
                    Backend::converter<std::string>::to(ctx, value.human.empty()
                                                                 ? std::move(value.diagnostic)
                                                                 : std::move(value.human)));
            else if constexpr (std::is_same_v<T, c::InteractiveCard>) {
                auto mode = value.mode == c::InteractionMode::open     ? "open"
                            : value.mode == c::InteractionMode::update ? "update"
                                                                       : "resolve";
                return Py_BuildValue(
                    "(ssN)", "interaction", mode,
                    Backend::converter<std::string>::to(ctx, std::move(value.projection)));
            } else
                return Py_BuildValue("(s)", "message_end");
        },
        std::move(frame));
}
}
template <> struct CheckedPython::converter<b::PluginTextRead> {
    static optional<b::PluginTextRead> from(context_t& ctx, PyObject* row) {
        if (!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 2)
            return {};
        auto ticket = string_value(ctx, PyTuple_GET_ITEM(row, 0));
        if (!ticket || ticket->size() != 32 ||
            ticket->find_first_not_of("0123456789abcdef") != std::string::npos)
            return {};
        b::PluginTextRead read{std::move(*ticket)};
        auto* fields = PyTuple_GET_ITEM(row, 1);
        if (!PyTuple_CheckExact(fields) || PyTuple_GET_SIZE(fields) != 9)
            return read;
        auto at = [fields](int i) { return PyTuple_GET_ITEM(fields, i); };
        std::array<std::string, 6> parts;
        for (int i = 0; i < 6; ++i) {
            if (!PyUnicode_CheckExact(at(i)))
                return read;
            auto item = string_value(ctx, at(i));
            if (!item || item->empty())
                return read;
            parts[i] = std::move(*item);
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
            if (!name || !(effort = pal::native_v1::model::policy::level_index(*name)))
                return read;
        }
        read.request.emplace(b::PluginTextRequest{
            parts[0] == "measure" ? b::TextOperation::measure : b::TextOperation::generate,
            std::move(parts[1]), std::move(parts[2]), std::move(parts[3]), std::move(parts[4]),
            std::move(parts[5]), *output, effort, static_cast<std::uint32_t>(*timeout)});
        return read;
    }
};
template <> struct CheckedPython::converter<b::TextRunResult> {
    static PyObject* to(context_t& ctx, b::TextRunResult value) {
        namespace n = pal::native_v1;
        auto text = [&](std::string part) {
            return converter<std::string>::to(ctx, std::move(part));
        };
        if (auto* measured = std::get_if<b::TextMeasurement>(&value))
            return Py_BuildValue("(sOK)", "measurement", measured->ready ? Py_True : Py_False,
                                 static_cast<unsigned long long>(measured->estimated_input_tokens));
        if (auto* completed = std::get_if<b::TextCompletion>(&value)) {
            if (completed->finish != n::ir::Finish::stop &&
                completed->finish != n::ir::Finish::length)
                return nullptr;
            return Py_BuildValue("(sNsLLd)", "completion", text(std::move(completed->text)),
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
                                 name(fault->kind), text(std::move(fault->diagnostic)));
        }
        auto error = std::get<b::TextFailure>(std::move(value));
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
            detail = std::move(error.primary->diagnostic);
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
        return Py_BuildValue("(sssN)", "failure", extent, kind, text(std::move(detail)));
    }
};
template <> struct CheckedPython::converter<b::TaskSelection> {
    static PyObject* to(context_t& ctx, b::TaskSelection value) {
        auto text = [&](std::string part) {
            return converter<std::string>::to(ctx, std::move(part));
        };
        return Py_BuildValue("(NNNNNN)", text(std::move(value.id)), text(std::move(value.token)),
                             value.input ? text(std::move(*value.input)) : Py_NewRef(Py_None),
                             text(std::move(value.route.endpoint)),
                             text(std::move(value.route.channel)),
                             text(std::move(value.route.scope)));
    }
};
template <> struct CheckedPython::converter<b::TaskEventBinding> {
    static optional<b::TaskEventBinding> from(context_t& ctx, PyObject* row) {
        if (!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 2)
            return {};
        auto* fd = PyTuple_GET_ITEM(row, 0);
        auto* token = PyTuple_GET_ITEM(row, 1);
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
        return b::TaskEventBinding{static_cast<int>(number), std::move(*id)};
    }
};
template <> struct CheckedPython::converter<b::TaskRead> {
    static optional<b::TaskRead> from(context_t& ctx, PyObject* row) {
        if (PyLong_CheckExact(row)) {
            auto code = unsigned_value(row);
            if (!code || *code > static_cast<unsigned>(b::TaskPoll::retained))
                return {};
            return b::TaskRead{static_cast<b::TaskPoll>(*code)};
        }
        if (!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 7)
            return {};
        auto field = [&](PyObject* item) -> std::optional<std::string> {
            if (!PyUnicode_CheckExact(item))
                return {};
            auto value = string_value(ctx, item);
            if (!value || value->size() > 16 * 1024 * 1024 || value->find('\0') != value->npos)
                return {};
            return value;
        };
        std::variant<b::TaskContent, b::TaskProposal> content;
        std::array<std::string, 7> fields;
        for (Py_ssize_t i = 0; i < 7; ++i) {
            auto* item = PyTuple_GET_ITEM(row, i);
            if (i == 2 && PyTuple_CheckExact(item)) {
                if (PyTuple_GET_SIZE(item) == 3) {
                    auto batch = field(PyTuple_GET_ITEM(item, 0));
                    auto candidates = field(PyTuple_GET_ITEM(item, 1));
                    auto source = field(PyTuple_GET_ITEM(item, 2));
                    if (!batch || !candidates || !source || !batch->starts_with("bunshin:"))
                        return {};
                    content = b::TaskProposal{std::move(*batch), std::move(*candidates),
                                              std::move(*source)};
                    continue;
                }
                if (PyTuple_GET_SIZE(item) == 2) {
                    auto mode = field(PyTuple_GET_ITEM(item, 0));
                    auto projection = field(PyTuple_GET_ITEM(item, 1));
                    if (!mode || (*mode != "open" && *mode != "resolve") || !projection)
                        return {};
                    content = b::TaskCard{*mode == "resolve" ? b::TaskCardMode::resolve
                                                             : b::TaskCardMode::open,
                                          std::move(*projection)};
                    continue;
                }
                if (PyTuple_GET_SIZE(item) != 5)
                    return {};
                std::array<std::string, 5> parts;
                for (Py_ssize_t k = 0; k < 5; ++k) {
                    auto part = field(PyTuple_GET_ITEM(item, k));
                    if (!part)
                        return {};
                    parts[k] = std::move(*part);
                }
                content =
                    b::TaskAttachment{std::move(parts[0]), std::move(parts[1]), std::move(parts[2]),
                                      std::move(parts[3]), std::move(parts[4])};
                continue;
            }
            auto text = field(item);
            if (!text || text->empty())
                return {};
            if (i == 2)
                content = std::move(*text);
            else
                fields[i] = std::move(*text);
        }
        return b::TaskRead{b::TaskNotice{std::move(fields[0]),
                                         std::move(fields[1]),
                                         std::move(content),
                                         {std::move(fields[3]),
                                          std::move(fields[4]),
                                          std::move(fields[5]),
                                          std::move(fields[6]),
                                          {}}}};
    }
};
template <> struct CheckedPython::converter<mutation::Request> {
    static PyObject* to(context_t& ctx, mutation::Request request) {
        return Py_BuildValue("(INN)", static_cast<unsigned>(request.action),
                             converter<std::string>::to(ctx, std::move(request.provider)),
                             converter<std::string>::to(ctx, std::move(request.payload)));
    }
};
template <> struct CheckedPython::converter<mutation::Reply> {
    static optional<mutation::Reply> from(context_t& ctx, PyObject* row) {
        if (!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 6)
            return {};
        auto code = unsigned_value(PyTuple_GET_ITEM(row, 0));
        if (!code || *code > static_cast<unsigned>(mutation::Evidence::applied))
            return {};
        std::array<std::string, 5> fields;
        for (std::size_t i = 0; i < fields.size(); ++i) {
            auto* field = PyTuple_GET_ITEM(row, i + 1);
            if (!PyUnicode_CheckExact(field))
                return {};
            auto text = string_value(ctx, field);
            if (!text)
                return {};
            fields[i] = std::move(*text);
        }
        return mutation::Reply{static_cast<mutation::Evidence>(*code),
                               std::move(fields[0]),
                               std::move(fields[1]),
                               std::move(fields[2]),
                               std::move(fields[3]),
                               std::move(fields[4])};
    }
};
template <> struct CheckedPython::converter<recall::Query> {
    static PyObject* to(context_t& ctx, recall::Query value) {
        auto text = [&](std::string field) {
            return converter<std::string>::to(ctx, std::move(field));
        };
        auto strings = [&](std::vector<std::string> values) {
            return string_tuple(ctx, std::move(values));
        };
        return Py_BuildValue(
            "(NNNNNNNNNi)", text(std::move(value.provider)), text(std::move(value.mem_ref)),
            text(std::move(value.level)), text(std::move(value.task_id)),
            text(std::move(value.view)), text(std::move(value.scope)),
            strings(std::move(value.queries)), strings(std::move(value.topic_scope)),
            value.kind ? text(std::move(*value.kind)) : Py_NewRef(Py_None), value.limit);
    }
};
template <> struct CheckedPython::converter<recall::FacetReply> {
    static optional<recall::FacetReply> from(context_t& ctx, PyObject* row) {
        if (!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 5 ||
            !PyBool_Check(PyTuple_GET_ITEM(row, 0)))
            return {};
        std::array<std::string, 4> fields;
        for (std::size_t i = 0; i < fields.size(); ++i) {
            auto* field = PyTuple_GET_ITEM(row, i + 1);
            if (!PyUnicode_CheckExact(field))
                return {};
            auto text = string_value(ctx, field);
            if (!text)
                return {};
            fields[i] = std::move(*text);
        }
        return recall::FacetReply{PyTuple_GET_ITEM(row, 0) == Py_True, std::move(fields[0]),
                                  std::move(fields[1]), std::move(fields[2]), std::move(fields[3])};
    }
};
template <> struct CheckedPython::converter<b::ReviewEmbeddingConfiguration> {
    static PyObject* to(context_t& ctx, b::ReviewEmbeddingConfiguration value) {
        Ref urls(PyTuple_New(static_cast<Py_ssize_t>(value.remote_urls.size())));
        if (!urls)
            return nullptr;
        for (std::size_t i = 0; i < value.remote_urls.size(); ++i) {
            auto* url = Backend::converter<std::string>::to(ctx, std::move(value.remote_urls[i]));
            if (!url)
                return nullptr;
            PyTuple_SET_ITEM(urls.get(), static_cast<Py_ssize_t>(i), url);
        }
        return Py_BuildValue(
            "(NNNNNNddd)", Backend::converter<std::string>::to(ctx, std::move(value.model)),
            Backend::converter<std::string>::to(ctx, std::move(value.revision)),
            Backend::converter<std::string>::to(ctx, std::move(value.processing)),
            Backend::converter<std::string>::to(ctx, std::move(value.keep_alive)),
            Backend::converter<std::string>::to(ctx, std::move(value.local_url)), urls.release(),
            value.local_timeout, value.remote_timeout, value.cooldown);
    }
};
template <> struct CheckedPython::converter<b::ReviewBindingProof> {
    static optional<b::ReviewBindingProof> from(context_t& ctx, PyObject* row) {
        if (!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 6)
            return {};
        auto code = unsigned_value(PyTuple_GET_ITEM(row, 0));
        if (!code || *code > static_cast<unsigned>(b::ReviewBindingCode::unconfirmed) ||
            !PyBool_Check(PyTuple_GET_ITEM(row, 4)))
            return {};
        auto provider = string_value(ctx, PyTuple_GET_ITEM(row, 1)),
             generation = string_value(ctx, PyTuple_GET_ITEM(row, 2)),
             repository = string_value(ctx, PyTuple_GET_ITEM(row, 3)),
             diagnostic = string_value(ctx, PyTuple_GET_ITEM(row, 5));
        if (!provider || !generation || !repository || !diagnostic)
            return {};
        return b::ReviewBindingProof{static_cast<b::ReviewBindingCode>(*code),
                                     std::move(*provider),
                                     std::move(*generation),
                                     std::move(*repository),
                                     PyTuple_GET_ITEM(row, 4) == Py_True,
                                     std::move(*diagnostic)};
    }
};
template <> struct CheckedPython::converter<b::ReviewSourceReceipt> {
    static optional<b::ReviewSourceReceipt> from(context_t& ctx, PyObject* row) {
        if (!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 2)
            return {};
        auto code = unsigned_value(PyTuple_GET_ITEM(row, 0));
        auto diagnostic = string_value(ctx, PyTuple_GET_ITEM(row, 1));
        if (!code || !diagnostic || (*code != 0 && *code != 2 && *code != 3))
            return {};
        return b::ReviewSourceReceipt{static_cast<review::FacetCode>(*code),
                                      std::move(*diagnostic)};
    }
};
template <> struct CheckedPython::converter<review::FacetRequest> {
    static PyObject* to(context_t& ctx, review::FacetRequest value) {
        Ref refs(PyTuple_New(static_cast<Py_ssize_t>(value.refs.size())));
        if (!refs)
            return nullptr;
        for (std::size_t i = 0; i < value.refs.size(); ++i) {
            auto* ref = Backend::converter<std::string>::to(ctx, std::move(value.refs[i]));
            if (!ref)
                return nullptr;
            PyTuple_SET_ITEM(refs.get(), static_cast<Py_ssize_t>(i), ref);
        }
        return Py_BuildValue("(INNNNN)", static_cast<unsigned>(value.kind),
                             Backend::converter<std::string>::to(ctx, std::move(value.provider)),
                             Backend::converter<std::string>::to(ctx, std::move(value.batch)),
                             Backend::converter<std::string>::to(ctx, std::move(value.source)),
                             Backend::converter<std::string>::to(ctx, std::move(value.requests)),
                             refs.release());
    }
};
template <> struct CheckedPython::converter<review::FacetReply> {
    static optional<review::FacetReply> from(context_t& ctx, PyObject* row) {
        if (!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 6)
            return {};
        auto code = unsigned_value(PyTuple_GET_ITEM(row, 0));
        if (!code || *code > static_cast<unsigned>(review::FacetCode::unavailable))
            return {};
        std::array<std::string, 5> fields;
        for (std::size_t i = 0; i < fields.size(); ++i) {
            auto value = string_value(ctx, PyTuple_GET_ITEM(row, static_cast<Py_ssize_t>(i + 1)));
            if (!value || value->size() > 16 * 1024 * 1024 || value->find('\0') != value->npos)
                return {};
            fields[i] = std::move(*value);
        }
        return review::FacetReply{static_cast<review::FacetCode>(*code),
                                  std::move(fields[0]),
                                  std::move(fields[1]),
                                  std::move(fields[2]),
                                  std::move(fields[3]),
                                  std::move(fields[4])};
    }
};
namespace refresh = ::pal::native_v1::memory::index_refresh;
template <> struct CheckedPython::converter<refresh::Request> {
    static PyObject* to(context_t& ctx, refresh::Request value) {
        auto* name = value.provider
                         ? Backend::converter<std::string>::to(ctx, std::move(*value.provider))
                         : Py_NewRef(Py_None);
        return Py_BuildValue("(NIO)", name, value.limit, value.retry_failed ? Py_True : Py_False);
    }
};
template <> struct CheckedPython::converter<refresh::Receipt> {
    static optional<refresh::Receipt> from(context_t& ctx, PyObject* row) {
        if (!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 4)
            return {};
        auto code = unsigned_value(PyTuple_GET_ITEM(row, 0));
        if (!code || *code > static_cast<unsigned>(refresh::Code::unconfirmed))
            return {};
        std::array<std::string, 3> fields;
        for (std::size_t i = 0; i < fields.size(); ++i) {
            auto value = string_value(ctx, PyTuple_GET_ITEM(row, static_cast<Py_ssize_t>(i + 1)));
            if (!value || value->size() > 16 * 1024 * 1024 || value->find('\0') != value->npos)
                return {};
            fields[i] = std::move(*value);
        }
        return refresh::Receipt{static_cast<refresh::Code>(*code), std::move(fields[0]),
                                std::move(fields[1]), std::move(fields[2])};
    }
};
namespace gf = ::pal::native_v1::memory::swap_facet;
template <> struct CheckedPython::converter<gf::Request> {
    static PyObject* to(context_t& ctx, gf::Request value) {
        return Py_BuildValue("(INN)", static_cast<unsigned>(value.kind),
                             Backend::converter<std::string>::to(ctx, std::move(value.candidate)),
                             Backend::converter<std::string>::to(ctx, std::move(value.payload)));
    }
};
template <> struct CheckedPython::converter<gf::Reply> {
    static optional<gf::Reply> from(context_t& ctx, PyObject* row) {
        if (!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 6)
            return {};
        auto code = unsigned_value(PyTuple_GET_ITEM(row, 0));
        if (!code || *code > static_cast<unsigned>(gf::Code::unconfirmed))
            return {};
        std::array<std::string, 5> fields;
        for (std::size_t i = 0; i < fields.size(); ++i) {
            auto value = string_value(ctx, PyTuple_GET_ITEM(row, static_cast<Py_ssize_t>(i + 1)));
            if (!value || value->size() > 16 * 1024 * 1024 || value->find('\0') != value->npos)
                return {};
            fields[i] = std::move(*value);
        }
        return gf::Reply{static_cast<gf::Code>(*code), std::move(fields[0]), std::move(fields[1]),
                         std::move(fields[2]),         std::move(fields[3]), std::move(fields[4])};
    }
};
template <> struct CheckedPython::converter<b::ToolBindingChange> {
    static PyObject* to(context_t& ctx, b::ToolBindingChange change) {
        if (change.discovered) {
            auto facts = std::move(*change.discovered);
            return Py_BuildValue(
                "(KKNOOO(NNO))", static_cast<unsigned long long>(change.base),
                static_cast<unsigned long long>(change.generation),
                Backend::converter<std::string>::to(ctx, std::move(change.provider)),
                change.attach ? Py_True : Py_False, change.enabling ? Py_True : Py_False,
                change.refresh ? Py_True : Py_False,
                Backend::converter<std::string>::to(ctx, std::move(facts.version)),
                string_tuple(ctx, std::move(facts.dependencies)),
                facts.controls ? Py_True : Py_False);
        }
        return Py_BuildValue("(KKNOOO)", static_cast<unsigned long long>(change.base),
                             static_cast<unsigned long long>(change.generation),
                             Backend::converter<std::string>::to(ctx, std::move(change.provider)),
                             change.attach ? Py_True : Py_False,
                             change.enabling ? Py_True : Py_False,
                             change.refresh ? Py_True : Py_False);
    }
};
template <> struct CheckedPython::converter<b::ToolGeneration> {
    static PyObject* to(context_t&, b::ToolGeneration id) {
        return PyLong_FromUnsignedLongLong(id.value);
    }
};
template <> struct CheckedPython::converter<b::ToolFacetInvokeRequest> {
    static PyObject* to(context_t& ctx, b::ToolFacetInvokeRequest value) {
        if (value.transform)
            return Py_BuildValue(
                "(NNNNNNKKK(ON))",
                Backend::converter<std::string>::to(ctx, std::move(value.turn_id)),
                Backend::converter<std::string>::to(ctx, std::move(value.call_id)),
                Backend::converter<std::string>::to(ctx, std::move(value.alias)),
                Backend::converter<std::string>::to(ctx, std::move(value.canonical)),
                Backend::converter<std::string>::to(ctx, std::move(value.arguments_json)),
                Backend::converter<std::string>::to(ctx, std::move(value.mode)),
                static_cast<unsigned long long>(value.round_index),
                static_cast<unsigned long long>(value.call_index),
                static_cast<unsigned long long>(value.batch_size),
                value.transform->completed ? Py_True : Py_False,
                Backend::converter<std::string>::to(ctx, std::move(value.transform->text)));
        if (!value.source_hints.empty())
            return Py_BuildValue(
                "(NNNNNNKKKN)", Backend::converter<std::string>::to(ctx, std::move(value.turn_id)),
                Backend::converter<std::string>::to(ctx, std::move(value.call_id)),
                Backend::converter<std::string>::to(ctx, std::move(value.alias)),
                Backend::converter<std::string>::to(ctx, std::move(value.canonical)),
                Backend::converter<std::string>::to(ctx, std::move(value.arguments_json)),
                Backend::converter<std::string>::to(ctx, std::move(value.mode)),
                static_cast<unsigned long long>(value.round_index),
                static_cast<unsigned long long>(value.call_index),
                static_cast<unsigned long long>(value.batch_size),
                Backend::converter<std::string>::to(ctx, std::move(value.source_hints)));
        return Py_BuildValue(
            "(NNNNNNKKK)", Backend::converter<std::string>::to(ctx, std::move(value.turn_id)),
            Backend::converter<std::string>::to(ctx, std::move(value.call_id)),
            Backend::converter<std::string>::to(ctx, std::move(value.alias)),
            Backend::converter<std::string>::to(ctx, std::move(value.canonical)),
            Backend::converter<std::string>::to(ctx, std::move(value.arguments_json)),
            Backend::converter<std::string>::to(ctx, std::move(value.mode)),
            static_cast<unsigned long long>(value.round_index),
            static_cast<unsigned long long>(value.call_index),
            static_cast<unsigned long long>(value.batch_size));
    }
};
template <> struct CheckedPython::converter<b::AdmittedInvocation> {
    using Rule = pal::native_v1::execution::admission::Rule;
    static constexpr auto tag = "pal.execution.admission";
    static void release(PyObject* capsule) noexcept {
        delete static_cast<Rule*>(PyCapsule_GetPointer(capsule, tag));
    }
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
            Py_RETURN_NONE;
        switch (rule->decide(required == Py_True, mode, granted == Py_True)) {
        case dispatch:
            return PyUnicode_FromString("none");
        case prompt:
            return PyUnicode_FromString("required");
        case delegate:
            return PyUnicode_FromString("on_request");
        case deny:
            Py_RETURN_NONE;
        }
        Py_RETURN_NONE;
    }
    static PyObject* to(context_t& ctx, b::AdmittedInvocation value) {
        Ref request(
            Backend::converter<b::ToolFacetInvokeRequest>::to(ctx, std::move(value.request)));
        if (!request)
            return nullptr;
        auto rule = std::make_unique<Rule>(std::move(value.rule));
        Ref capsule(PyCapsule_New(rule.get(), tag, release));
        if (!capsule)
            return nullptr;
        rule.release();
        static PyMethodDef method{"decide", decide, METH_VARARGS, nullptr};
        Ref gate(PyCFunction_New(&method, capsule.get()));
        return gate ? PyTuple_Pack(2, request.get(), gate.get()) : nullptr;
    }
};
template <> struct CheckedPython::converter<b::ToolFacetInvokeReply> {
    static optional<b::ToolFacetInvokeReply> from(context_t& ctx, PyObject* row) {
        if (!PyTuple_CheckExact(row))
            return {};
        auto const size = PyTuple_GET_SIZE(row);
        if (size == 3) {
            for (Py_ssize_t i = 0; i < 3; ++i)
                if (!PyUnicode_CheckExact(PyTuple_GET_ITEM(row, i)))
                    return {};
            auto code = string_value(ctx, PyTuple_GET_ITEM(row, 0));
            auto provider = string_value(ctx, PyTuple_GET_ITEM(row, 1));
            auto detail = string_value(ctx, PyTuple_GET_ITEM(row, 2));
            if (!code || !provider || !detail)
                return {};
            auto failure =
                b::invocation_failure(std::move(*code), std::move(*provider), std::move(*detail));
            if (!failure)
                return {};
            return std::move(*failure);
        }
        if (size == 2) {
            auto instruction = string_value(ctx, PyTuple_GET_ITEM(row, 0));
            auto source = string_value(ctx, PyTuple_GET_ITEM(row, 1));
            if (!instruction || !source || instruction->empty() || source->empty())
                return {};
            b::ToolFacetInvokeReply request;
            request.transport_ok = true;
            request.transform = b::ToolTransform{std::move(*instruction), std::move(*source)};
            return request;
        }
        // The twelfth position was the reply's end until tools could declare context; a reply without it is whole.
        if (size != 12 && size != 13 && size != 14 && size != 15)
            return {};
        auto* t_ok = PyTuple_GET_ITEM(row, 0);
        auto* ok = PyTuple_GET_ITEM(row, 1);
        auto* stop_after = PyTuple_GET_ITEM(row, 7);
        auto* final_req = PyTuple_GET_ITEM(row, 8);
        if (!PyBool_Check(t_ok) || !PyBool_Check(ok) || !PyBool_Check(stop_after) ||
            !PyBool_Check(final_req))
            return {};
        auto status = string_value(ctx, PyTuple_GET_ITEM(row, 2));
        auto content = string_value(ctx, PyTuple_GET_ITEM(row, 3));
        auto structured = string_value(ctx, PyTuple_GET_ITEM(row, 4));
        auto provider_id = string_value(ctx, PyTuple_GET_ITEM(row, 5));
        auto* presentation = PyTuple_GET_ITEM(row, 6);
        std::string diagnostic, model_metadata;
        if (PyTuple_CheckExact(presentation)) {
            if (t_ok != Py_True || PyTuple_GET_SIZE(presentation) != 1)
                return {};
            auto value = string_value(ctx, PyTuple_GET_ITEM(presentation, 0));
            if (!value || value->empty() || value->size() > 16 * 1024 * 1024)
                return {};
            model_metadata = std::move(*value);
        } else {
            auto value = string_value(ctx, presentation);
            if (!value)
                return {};
            diagnostic = std::move(*value);
        }
        if (!status || !content || !structured || !provider_id)
            return {};
        if (content->size() > 16 * 1024 * 1024 || structured->size() > 16 * 1024 * 1024)
            return {};
        auto opt_str = [&](Py_ssize_t idx) -> std::optional<std::optional<std::string>> {
            auto* item = PyTuple_GET_ITEM(row, idx);
            if (item == Py_None)
                return std::optional<std::string>{};
            auto s = string_value(ctx, item);
            if (!s || s->size() > 16 * 1024 * 1024)
                return std::nullopt;
            return std::optional<std::string>{std::move(*s)};
        };
        auto stag_struct = opt_str(9), stag_text = opt_str(10), token = opt_str(11);
        if (!stag_struct || !stag_text || !token)
            return {};
        b::ToolFacetInvokeReply out;
        out.transport_ok = (t_ok == Py_True);
        out.ok = (ok == Py_True);
        out.status = std::move(*status);
        out.content = std::move(*content);
        out.structured_json = std::move(*structured);
        out.provider_id = std::move(*provider_id);
        out.diagnostic = std::move(diagnostic);
        out.model_metadata_json = std::move(model_metadata);
        out.stop_after_batch = (stop_after == Py_True);
        out.finalization_required = (final_req == Py_True);
        out.stagnation_structured_json = std::move(*stag_struct);
        out.stagnation_text = std::move(*stag_text);
        out.delivery_token = std::move(*token);
        if (size >= 14 && PyTuple_GET_ITEM(row, 13) != Py_None) {
            auto* facts = PyTuple_GET_ITEM(row, 13);
            if (!PyTuple_CheckExact(facts) || PyTuple_GET_SIZE(facts) != 3)
                return {};
            using Effect = pal::native_v1::ir::Effect;
            using Retry = pal::native_v1::execution::Retry;
            auto kind = string_value(ctx, PyTuple_GET_ITEM(facts, 0));
            auto effect = string_value(ctx, PyTuple_GET_ITEM(facts, 1));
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
            if (PyTuple_GET_ITEM(facts, 2) != Py_None) {
                auto retry = string_value(ctx, PyTuple_GET_ITEM(facts, 2));
                if (!retry)
                    return {};
                if (*retry == "safe")
                    receipt.retry = Retry::safe;
                else if (*retry == "correct_input")
                    receipt.retry = Retry::correct_input;
                else if (*retry == "reconcile_first")
                    receipt.retry = Retry::reconcile_first;
                else if (*retry == "do_not_retry")
                    receipt.retry = Retry::do_not_retry;
                else
                    return {};
            }
            if (!receipt.valid(out.ok))
                return {};
            out.receipt = receipt;
        }
        if (size == 15 && PyUnicode_CheckExact(PyTuple_GET_ITEM(row, 14))) {
            auto owner = string_value(ctx, PyTuple_GET_ITEM(row, 14));
            if (!owner || owner->empty() || owner->size() > 256 || !out.transport_ok ||
                !out.receipt || out.delivery_token)
                return {};
            out.refresh_provider = std::move(*owner);
        } else if (size == 15) {
            auto* rows = PyTuple_GET_ITEM(row, 14);
            if (!out.receipt || !out.delivery_token || out.delivery_token->empty() ||
                !PyTuple_CheckExact(rows) || PyTuple_GET_SIZE(rows) < 1 ||
                PyTuple_GET_SIZE(rows) > 64)
                return {};
            for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(rows); ++i) {
                auto* item = PyTuple_GET_ITEM(rows, i);
                if (!PyTuple_CheckExact(item) || PyTuple_GET_SIZE(item) != 4)
                    return {};
                auto id = string_value(ctx, PyTuple_GET_ITEM(item, 0));
                auto digest = string_value(ctx, PyTuple_GET_ITEM(item, 1));
                auto bytes = unsigned_value(PyTuple_GET_ITEM(item, 2));
                auto coverage = string_value(ctx, PyTuple_GET_ITEM(item, 3));
                if (!id || !digest || !bytes || !coverage || coverage->size() > 4096)
                    return {};
                out.captures.push_back(
                    {std::move(*id), std::move(*digest), *bytes, std::move(*coverage)});
            }
        }
        if (size >= 13) {
            // Each body is (content, semantic_kind, metadata_json, artifact_ids): a user-side message, never a role.
            auto* declared = PyTuple_GET_ITEM(row, 12);
            if (!PyTuple_CheckExact(declared))
                return {};
            for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(declared); ++i) {
                auto* body = PyTuple_GET_ITEM(declared, i);
                if (!PyTuple_CheckExact(body) ||
                    (PyTuple_GET_SIZE(body) != 4 && PyTuple_GET_SIZE(body) != 5))
                    return {};
                std::string background_id;
                if (PyTuple_GET_SIZE(body) == 5) {
                    auto id = string_value(ctx, PyTuple_GET_ITEM(body, 4));
                    if (!out.ok || !id || id->empty() || id->find('\0') != id->npos)
                        return {};
                    background_id = std::move(*id);
                }
                auto content = string_value(ctx, PyTuple_GET_ITEM(body, 0));
                auto kind = string_value(ctx, PyTuple_GET_ITEM(body, 1));
                auto metadata = string_value(ctx, PyTuple_GET_ITEM(body, 2));
                auto* artifacts = PyTuple_GET_ITEM(body, 3);
                if (!content || !kind || !metadata || content->empty() || kind->empty() ||
                    content->size() > 16 * 1024 * 1024 || metadata->size() > 16 * 1024 * 1024 ||
                    !PyTuple_CheckExact(artifacts))
                    return {};
                std::vector<std::string> ids;
                for (Py_ssize_t a = 0; a < PyTuple_GET_SIZE(artifacts); ++a) {
                    auto id = string_value(ctx, PyTuple_GET_ITEM(artifacts, a));
                    if (!id || id->empty() || id->size() > 4096)
                        return {};
                    ids.push_back(std::move(*id));
                }
                out.contexts.push_back({std::move(*content), std::move(*kind), std::move(*metadata),
                                        std::move(ids), std::move(background_id)});
            }
        }
        return out;
    }
};
// The capsule owns only a one-shot response capability. The GIL protects
// consumption. A retained Python callable cannot address another operation.
template <class Result> struct CheckedPython::converter<b::FacetReplyOwner<Result>> {
    static constexpr const char* name = "pal.tool.reply.v2";
    static void release(PyObject* capsule) noexcept {
        delete static_cast<b::FacetReplyOwner<Result>*>(PyCapsule_GetPointer(capsule, name));
    }
    static PyObject* finish(PyObject* capsule, PyObject* row) noexcept {
        auto* slot = static_cast<b::FacetReplyOwner<Result>*>(PyCapsule_GetPointer(capsule, name));
        if (!slot)
            return nullptr;
        if (!*slot)
            Py_RETURN_FALSE;
        auto port = std::move(*slot);
        context_t ctx{};
        auto value = CheckedPython::converter<Result>::from(ctx, row);
        if (!value || PyErr_Occurred()) {
            PyErr_Clear();
            Py_RETURN_FALSE;
        }
        port->finish(std::move(*value));
        Py_RETURN_TRUE;
    }
    static PyObject* to(context_t&, b::FacetReplyOwner<Result> owner) noexcept {
        static PyMethodDef method{"complete_tool", finish, METH_O, nullptr};
        auto slot = std::unique_ptr<b::FacetReplyOwner<Result>>(
            new (std::nothrow) b::FacetReplyOwner<Result>(std::move(owner)));
        if (!slot)
            return PyErr_NoMemory();
        Ref capsule(PyCapsule_New(slot.get(), name, release));
        if (!capsule)
            return nullptr;
        (void)slot.release();
        return PyCFunction_New(&method, capsule.get());
    }
};
template <> struct CheckedPython::converter<c::CommandMenu> {
    static PyObject* to(context_t& ctx, c::CommandMenu menu) {
        auto* result = PyTuple_New(static_cast<Py_ssize_t>(menu.entries.size()));
        if (!result)
            return nullptr;
        for (std::size_t i = 0; i < menu.entries.size(); ++i) {
            auto& row = menu.entries[i];
            auto* item =
                Py_BuildValue("(NN)", Backend::converter<std::string>::to(ctx, std::move(row.name)),
                              Backend::converter<std::string>::to(ctx, std::move(row.description)));
            if (!item) {
                Py_DECREF(result);
                return nullptr;
            }
            PyTuple_SET_ITEM(result, static_cast<Py_ssize_t>(i), item);
        }
        return result;
    }
};
template <> struct CheckedPython::converter<b::QueueOpenReceipt> {
    static optional<b::QueueOpenReceipt> from(context_t& ctx, PyObject* row) {
        std::optional<b::HumanRouteFacts> destination;
        bool interactive = false, sleep_notice = false, model_confirmation = false,
             cache_notice = false, cache_hot_result = false, reset_confirmation = false,
             model_menu = false, control_panel = false, task_notice = false;
        if (PyTuple_CheckExact(row)) {
            auto n = PyTuple_GET_SIZE(row);
            if ((n < 2 || n > 11) || !PyBool_Check(PyTuple_GET_ITEM(row, 1)))
                return {};
            if (n >= 3) {
                if (!PyBool_Check(PyTuple_GET_ITEM(row, 2)))
                    return {};
                sleep_notice = PyTuple_GET_ITEM(row, 2) == Py_True;
            }
            interactive = PyTuple_GET_ITEM(row, 1) == Py_True;
            if (n >= 4) {
                if (!PyBool_Check(PyTuple_GET_ITEM(row, 3)))
                    return {};
                model_confirmation = PyTuple_GET_ITEM(row, 3) == Py_True;
                if (model_confirmation && !interactive)
                    return {};
            }
            if (n >= 5) {
                if (!PyBool_Check(PyTuple_GET_ITEM(row, 4)))
                    return {};
                cache_notice = PyTuple_GET_ITEM(row, 4) == Py_True;
                if (cache_notice && !interactive)
                    return {};
            }
            if (n >= 6) {
                if (!PyBool_Check(PyTuple_GET_ITEM(row, 5)))
                    return {};
                cache_hot_result = PyTuple_GET_ITEM(row, 5) == Py_True;
                if (cache_hot_result && !cache_notice)
                    return {};
            }
            if (n >= 7) {
                if (!PyBool_Check(PyTuple_GET_ITEM(row, 6)))
                    return {};
                reset_confirmation = PyTuple_GET_ITEM(row, 6) == Py_True;
                if (reset_confirmation && !interactive)
                    return {};
            }
            if (n >= 8) {
                if (!PyBool_Check(PyTuple_GET_ITEM(row, 7)))
                    return {};
                model_menu = PyTuple_GET_ITEM(row, 7) == Py_True;
                if (model_menu && !interactive)
                    return {};
            }
            if (n >= 9) {
                if (!PyBool_Check(PyTuple_GET_ITEM(row, 8)))
                    return {};
                control_panel = PyTuple_GET_ITEM(row, 8) == Py_True;
                if (control_panel && !interactive)
                    return {};
            }
            if (n >= 10) {
                if (!PyBool_Check(PyTuple_GET_ITEM(row, 9)))
                    return {};
                task_notice = PyTuple_GET_ITEM(row, 9) == Py_True;
            }
            if (n == 11) {
                auto* pair = PyTuple_GET_ITEM(row, 10);
                if (!task_notice || !PyTuple_CheckExact(pair) || PyTuple_GET_SIZE(pair) != 2)
                    return {};
                auto scope = string_value(ctx, PyTuple_GET_ITEM(pair, 0));
                auto target = string_value(ctx, PyTuple_GET_ITEM(pair, 1));
                if (!scope || !target || scope->empty() || target->empty() ||
                    scope->size() > 65536 || target->size() > 65536 ||
                    scope->find('\0') != scope->npos || target->find('\0') != target->npos)
                    return {};
                destination.emplace(b::HumanRouteFacts{std::move(*target), std::move(*scope)});
            }
            row = PyTuple_GET_ITEM(row, 0);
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
        return b::QueueOpenReceipt{
            static_cast<int>(fd), interactive,      sleep_notice,          model_confirmation,
            cache_notice,         cache_hot_result, reset_confirmation,    model_menu,
            control_panel,        task_notice,      std::move(destination)};
    }
};
template <> struct CheckedPython::converter<b::QueuedHumanIngress> {
    static optional<b::QueuedHumanIngress> from(context_t& ctx, PyObject* row) {
        if (row == Py_None)
            return b::QueuedHumanIngress{b::QueueRead::empty};
        if (!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 4)
            return {};
        auto actor = string_value(ctx, PyTuple_GET_ITEM(row, 0));
        auto request = string_value(ctx, PyTuple_GET_ITEM(row, 1));
        auto route_token = unsigned_value(PyTuple_GET_ITEM(row, 2));
        if (!actor || !request || !route_token || !*route_token)
            return {};
        auto body = PyTuple_GET_ITEM(row, 3);
        if (PyTuple_CheckExact(body) && PyTuple_GET_SIZE(body) == 4 &&
            PyUnicode_CheckExact(PyTuple_GET_ITEM(body, 0))) {
            auto tag = string_value(ctx, PyTuple_GET_ITEM(body, 0));
            auto id = string_value(ctx, PyTuple_GET_ITEM(body, 1)),
                 token = string_value(ctx, PyTuple_GET_ITEM(body, 2));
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
            if (auto* field = PyTuple_GET_ITEM(body, 3); field != Py_None) {
                value = string_value(ctx, field);
                if (!value)
                    return {};
            }
            if (kind != b::HumanInteractionKind::memory_review && value)
                return {};
            return b::QueuedHumanIngress{b::QueuedHumanInput{
                std::move(*actor), std::move(*request), *route_token, std::string{},
                b::HumanInteractionSelection{std::move(*id), std::move(*token), std::move(value),
                                             kind}}};
        }
        std::variant<std::string, h::HumanBody> input;
        if (PyUnicode_CheckExact(body)) {
            auto text = string_value(ctx, body);
            if (!text)
                return {};
            input = std::move(*text);
        } else {
            if (!PyTuple_CheckExact(body) ||
                PyTuple_GET_SIZE(body) > static_cast<Py_ssize_t>(h::human_part_limit))
                return {};
            h::HumanBody rich;
            rich.parts.reserve(PyTuple_GET_SIZE(body));
            for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(body); ++i) {
                auto* part = PyTuple_GET_ITEM(body, i);
                if (!PyTuple_CheckExact(part) || PyTuple_GET_SIZE(part) < 2)
                    return {};
                auto kind = string_value(ctx, PyTuple_GET_ITEM(part, 0));
                auto value = string_value(ctx, PyTuple_GET_ITEM(part, 1));
                if (!kind || !value)
                    return {};
                if (*kind == "text" && PyTuple_GET_SIZE(part) == 2)
                    rich.parts.emplace_back(h::HumanText{std::move(*value)});
                else if (*kind == "image" && PyTuple_GET_SIZE(part) == 3) {
                    auto media = string_value(ctx, PyTuple_GET_ITEM(part, 2));
                    if (!media)
                        return {};
                    // Only the normalized detached value crosses this ABI. The
                    // existing HumanBody owner checks framing before L1 publication.
                    rich.parts.emplace_back(
                        h::HumanInlineImage{std::move(*value), std::move(*media)});
                } else
                    return {}; // no raw attachment/path/URL operation
            }
            input = std::move(rich);
        }
        return b::QueuedHumanIngress{b::QueuedHumanInput{std::move(*actor), std::move(*request),
                                                         *route_token, std::move(input)}};
    }
};
template <> struct CheckedPython::converter<b::QueuedHumanDelivery> {
    static optional<b::QueuedHumanDelivery> from(context_t&, PyObject* row) {
        if (row == Py_None)
            return b::QueuedHumanDelivery{b::QueueRead::empty};
        if (!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 3)
            return {};
        auto ticket = unsigned_value(PyTuple_GET_ITEM(row, 0));
        auto code = unsigned_value(PyTuple_GET_ITEM(row, 1));
        auto written = unsigned_value(PyTuple_GET_ITEM(row, 2));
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
    static PyObject* to(context_t& ctx, b::QueuedTaskNotice value) {
        auto text = [&](std::string part) {
            return Backend::converter<std::string>::to(ctx, std::move(part));
        };
        auto body = std::visit(
            [&](auto item) -> PyObject* {
                if constexpr (std::is_same_v<decltype(item), std::string>)
                    return text(std::move(item));
                else if constexpr (std::is_same_v<decltype(item), b::TaskCard>)
                    return Py_BuildValue("(sN)",
                                         item.mode == b::TaskCardMode::memory    ? "memory"
                                         : item.mode == b::TaskCardMode::resolve ? "resolve"
                                                                                 : "open",
                                         text(std::move(item.projection)));
                else
                    return Py_BuildValue("(NNNNN)", text(std::move(item.path)),
                                         text(std::move(item.name)), text(std::move(item.mime)),
                                         text(std::move(item.caption)),
                                         text(std::move(item.sha256)));
            },
            std::move(value.content));
        return Py_BuildValue("(KNNNN)", static_cast<unsigned long long>(value.ticket),
                             text(std::move(value.scope)), text(std::move(value.reply_target)),
                             text(std::move(value.delivery_id)), body);
    }
};
template <> struct CheckedPython::converter<b::QueuedSleepNotice> {
    static PyObject* to(context_t& ctx, b::QueuedSleepNotice value) {
        return Py_BuildValue(
            "(KNN)", static_cast<unsigned long long>(value.ticket),
            Backend::converter<std::string>::to(ctx, std::move(value.request)),
            Backend::converter<std::string>::to(ctx, std::move(value.reply_target)));
    }
};
template <> struct CheckedPython::converter<b::QueuedCacheNotice> {
    static PyObject* to(context_t& ctx, b::QueuedCacheNotice value) {
        auto projection = std::visit(
            [&ctx](auto item) -> PyObject* {
                using T = decltype(item);
                if constexpr (std::is_same_v<T, b::CacheNoticeCard>) {
                    return Py_BuildValue(
                        "(sNNNNKKs)", "show",
                        Backend::converter<std::string>::to(ctx, std::move(item.identity)),
                        Backend::converter<std::string>::to(ctx, std::move(item.compact)),
                        Backend::converter<std::string>::to(ctx, std::move(item.dismiss)),
                        Backend::converter<std::string>::to(ctx, std::move(item.disable)),
                        static_cast<unsigned long long>(item.context_tokens),
                        static_cast<unsigned long long>(item.remaining_seconds),
                        b::cache_notice_reason(item.fallback).data());
                } else if constexpr (std::is_same_v<T, b::CacheHotResult>) {
                    auto* proposal =
                        item.proposal
                            ? Backend::converter<std::string>::to(ctx, std::move(*item.proposal))
                            : Py_NewRef(Py_None);
                    if (!proposal)
                        return nullptr;
                    return Py_BuildValue(
                        "(sNsNO)", "result",
                        Backend::converter<std::string>::to(ctx, std::move(item.identity)),
                        b::cache_hot_outcome(item.outcome).data(), proposal,
                        item.proposal_unconfirmed ? Py_True : Py_False);
                } else
                    return Py_BuildValue(
                        "(sN)", "withdraw",
                        Backend::converter<std::string>::to(ctx, std::move(item.identity)));
            },
            std::move(value.projection));
        if (!projection)
            return nullptr;
        return Py_BuildValue(
            "(KNNN)", static_cast<unsigned long long>(value.ticket),
            Backend::converter<std::string>::to(ctx, std::move(value.request)),
            Backend::converter<std::string>::to(ctx, std::move(value.reply_target)), projection);
    }
};
template <> struct CheckedPython::converter<b::QueueRouteKey> {
    static PyObject* to(context_t& ctx, b::QueueRouteKey value) {
        if (value.remember)
            return Py_BuildValue("(NKO)",
                                 Backend::converter<std::string>::to(ctx, std::move(value.request)),
                                 static_cast<unsigned long long>(value.token), Py_True);
        return Py_BuildValue("(NK)",
                             Backend::converter<std::string>::to(ctx, std::move(value.request)),
                             static_cast<unsigned long long>(value.token));
    }
};
template <> struct CheckedPython::converter<b::ToolServiceProviders> {
    static PyObject* to(context_t& ctx, b::ToolServiceProviders services) {
        Ref items(PyTuple_New(static_cast<Py_ssize_t>(services.candidates.size())));
        if (!items)
            return nullptr;
        Py_ssize_t index = 0;
        for (auto& candidate : services.candidates) {
            auto* item = Py_BuildValue(
                "(NNONOO)", Backend::converter<std::string>::to(ctx, std::move(candidate.id)),
                Backend::converter<std::string>::to(ctx, std::move(candidate.version)),
                candidate.enabled ? Py_True : Py_False,
                string_tuple(ctx, std::move(candidate.dependencies)),
                candidate.controls ? Py_True : Py_False,
                candidate.community_observer ? Py_True : Py_False);
            if (!item)
                return nullptr;
            PyTuple_SET_ITEM(items.get(), index++, item);
        }
        return items.release();
    }
};
template <> struct CheckedPython::converter<c::TaskDestinations> {
    static PyObject* to(context_t&, c::TaskDestinations value) {
        auto* rows = PyTuple_New(static_cast<Py_ssize_t>(value.routes.size()));
        if (!rows)
            return nullptr;
        Py_ssize_t i = 0;
        for (auto const& route : value.routes) {
            auto* item = Py_BuildValue("(ssss)", route.endpoint.c_str(), route.channel.c_str(),
                                       route.reply_target.c_str(), route.scope.c_str());
            if (!item) {
                Py_DECREF(rows);
                return nullptr;
            }
            PyTuple_SET_ITEM(rows, i++, item);
        }
        return rows;
    }
};
template <> struct CheckedPython::converter<b::QueueRouteSnapshot> {
    static optional<b::QueueRouteSnapshot> from(context_t& ctx, PyObject* value) {
        if (value == Py_None)
            return b::QueueRouteSnapshot{};
        if (!PyUnicode_CheckExact(value))
            return {};
        auto target = string_value(ctx, value);
        if (!target || target->empty() || target->size() > 64 * 1024 ||
            target->find('\0') != target->npos)
            return {};
        return b::QueueRouteSnapshot{std::move(*target)};
    }
};
template <> struct CheckedPython::converter<b::QueuedHumanPresentation> {
    static PyObject* to(context_t& ctx, b::QueuedHumanPresentation value) {
        Ref frames(PyTuple_New(static_cast<Py_ssize_t>(value.frames.size())));
        if (!frames)
            return nullptr;
        for (std::size_t i = 0; i < value.frames.size(); ++i) {
            auto* frame = frame_value(ctx, std::move(value.frames[i]));
            if (!frame)
                return nullptr;
            PyTuple_SET_ITEM(frames.get(), static_cast<Py_ssize_t>(i), frame);
        }
        return Py_BuildValue("(KNKNKs)", static_cast<unsigned long long>(value.ticket),
                             Backend::converter<std::string>::to(ctx, std::move(value.request)),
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
template <class T, class Operation> T checked(T failure, Operation operation) noexcept {
    Gil gil;
    auto result = operation();
    if (!PyErr_Occurred()) {
        if constexpr (std::is_same_v<decltype(result), std::optional<T>>) {
            if (result)
                return std::move(*result);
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
    explicit PythonTextPort(std::string token) : token_(std::move(token)) {}
    PluginTextRead take() noexcept override {
        return checked(PluginTextRead{}, [&] {
            auto port =
                portal::import_from<portal::import_symbols::take_text_request, Backend::context_t>(
                    "pal.plugins.native_text_mailbox");
            return portal::call_take_text_request(port, token_);
        });
    }
    bool settle(std::string ticket, TextRunResult result) noexcept override {
        return checked(false, [&] {
            auto port = portal::import_from<portal::import_symbols::settle_text_request,
                                            Backend::context_t>("pal.plugins.native_text_mailbox");
            return portal::call_settle_text_request(port, token_, std::move(ticket),
                                                    std::move(result)) == 1;
        });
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
    Backend::context_t open_, input_, snapshot_, submit_, notice_, task_, cache_, receipt_, close_;
    int fd_ = -1;
    bool attempted_ = false, contexts_live_ = false, interactive_ = false, sleep_notice_ = false,
         model_confirmation_ = false, cache_notice_ = false, cache_hot_result_ = false,
         reset_confirmation_ = false, model_menu_ = false, control_panel_ = false,
         task_notice_ = false;
    std::optional<HumanRouteFacts> task_default_;
    void clear() noexcept {
        open_ = {};
        input_ = {};
        snapshot_ = {};
        submit_ = {};
        notice_ = {};
        task_ = {};
        cache_ = {};
        receipt_ = {};
        close_ = {};
        contexts_live_ = false;
    }

  public:
    explicit PythonPort(std::string module, std::string ticket, channel::CommandMenu menu,
                        ChannelGeneration generation)
        : generation_(std::move(generation)), menu_(std::move(menu)), module_(std::move(module)),
          ticket_(std::move(ticket)) {}
    ~PythonPort() override {
        if (attempted_ || contexts_live_)
            (void)close();
    }
    bool open(std::string root, channel::ExternalChannelDeclaration value) noexcept override {
        return checked(false, [&] {
            contexts_live_ = true;
            auto module = module_.c_str();
            bool installed = module_ == installed_channel_adapter;
            if (installed && generation_.first_ticket.empty())
                return false;
            if (installed)
                open_ = portal::import_from<portal::import_symbols::open_channel_generation,
                                            Backend::context_t>(module);
            else
                open_ = portal::import_from<portal::import_symbols::open_queue, Backend::context_t>(
                    module);
            input_ =
                portal::import_from<portal::import_symbols::take_input, Backend::context_t>(module);
            snapshot_ =
                portal::import_from<portal::import_symbols::route_snapshot, Backend::context_t>(
                    module);
            submit_ =
                portal::import_from<portal::import_symbols::submit, Backend::context_t>(module);
            receipt_ =
                portal::import_from<portal::import_symbols::take_receipt, Backend::context_t>(
                    module);
            close_ = portal::import_from<portal::import_symbols::close_queue, Backend::context_t>(
                module);
            if (PyErr_Occurred())
                return false;
            attempted_ = true;
            auto opened =
                installed
                    ? portal::call_open_channel_generation(
                          open_, std::move(root), std::move(value.endpoint), std::move(value.kind),
                          std::move(value.provider), std::move(value.version), ticket_,
                          std::move(menu_), generation_.first_ticket)
                    : portal::call_open_queue(open_, std::move(root), std::move(value.endpoint),
                                              std::move(value.kind), std::move(value.provider),
                                              std::move(value.version), ticket_, std::move(menu_));
            if (!opened)
                return false;
            auto receipt = std::move(*opened);
            fd_ = receipt.fd;
            if (installed && fd_ >= 0) {
                auto echo = portal::import_from<portal::import_symbols::channel_echo_fd,
                                                Backend::context_t>(module);
                if (PyErr_Occurred())
                    return false;
                auto descriptor = portal::call_channel_echo_fd(echo, ticket_);
                if (!descriptor || *descriptor < -1)
                    return false;
                if (*descriptor >= 0) {
                    auto activity =
                        portal::import_from<portal::import_symbols::channel_tool_activity,
                                            Backend::context_t>(module);
                    if (PyErr_Occurred())
                        return false;
                    auto enabled = portal::call_channel_tool_activity(activity, ticket_);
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
                cache_ = portal::import_from<portal::import_symbols::submit_cache_notice,
                                             Backend::context_t>(module);
            task_notice_ = receipt.task_notice;
            task_default_ = std::move(receipt.task_default);
            if (task_notice_)
                task_ = portal::import_from<portal::import_symbols::submit_task_notice,
                                            Backend::context_t>(module);
            if (sleep_notice_)
                notice_ = portal::import_from<portal::import_symbols::submit_sleep_notice,
                                              Backend::context_t>(module);
            return fd_ >= 0;
        });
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
        auto result = checked(-2, [&] {
            return portal::call_submit_cache_notice(cache_, ticket_, std::move(value));
        });
        return result == 0    ? LocalDeliveryCode::ok
               : result == 1  ? LocalDeliveryCode::busy
               : result == -1 ? LocalDeliveryCode::wrong_route
                              : LocalDeliveryCode::io;
    }
    LocalDeliveryCode submit_task_notice(QueuedTaskNotice value) noexcept override {
        if (!task_notice_)
            return LocalDeliveryCode::wrong_route;
        auto result = checked(
            -2, [&] { return portal::call_submit_task_notice(task_, ticket_, std::move(value)); });
        return result == 0    ? LocalDeliveryCode::ok
               : result == 1  ? LocalDeliveryCode::busy
               : result == -1 ? LocalDeliveryCode::wrong_route
                              : LocalDeliveryCode::cleanup;
    }
    LocalDeliveryCode submit_sleep_notice(QueuedSleepNotice value) noexcept override {
        if (!sleep_notice_)
            return LocalDeliveryCode::wrong_route;
        auto result = checked(-1, [&] {
            return portal::call_submit_sleep_notice(notice_, ticket_, std::move(value));
        });
        return result == 0   ? LocalDeliveryCode::ok
               : result == 1 ? LocalDeliveryCode::busy
                             : LocalDeliveryCode::io;
    }
    std::string auth_fields() noexcept override {
        if (module_ != installed_channel_adapter)
            return {};
        return checked(std::string{}, [&] {
            auto name = module_.c_str();
            auto port = portal::import_from<portal::import_symbols::channel_auth_fields,
                                            Backend::context_t>(name);
            return portal::call_channel_auth_fields(port, ticket_);
        });
    }
    IngressFence fence(bool pause) noexcept override {
        if (module_ != installed_channel_adapter)
            return IngressFence::unsupported;
        return checked(IngressFence::failed, [&] {
            auto name = module_.c_str();
            auto port = portal::import_from<portal::import_symbols::fence_channel_queue,
                                            Backend::context_t>(name);
            auto code = portal::call_fence_channel_queue(port, ticket_, pause ? 1 : 0);
            return code == 0   ? IngressFence::ready
                   : code == 1 ? IngressFence::busy
                               : IngressFence::failed;
        });
    }
    int wake_fd() noexcept override {
        return fd_;
    }
    QueuedHumanIngress take_input() noexcept override {
        return checked(QueuedHumanIngress{QueueRead::failed},
                       [&] { return portal::call_take_input(input_, ticket_); });
    }
    std::optional<HumanRouteFacts> task_default() const noexcept override {
        if (fd_ < 0 || !task_notice_)
            return {};
        return task_default_;
    }
    QueueRouteSnapshot route_snapshot(QueueRouteKey key) noexcept override {
        return checked(QueueRouteSnapshot{}, [&] {
            return portal::call_route_snapshot(snapshot_, ticket_, std::move(key));
        });
    }
    LocalDeliveryCode submit(QueuedHumanPresentation value) noexcept override {
        auto result =
            checked(-1, [&] { return portal::call_submit(submit_, ticket_, std::move(value)); });
        return result == 0   ? LocalDeliveryCode::ok
               : result == 1 ? LocalDeliveryCode::busy
                             : LocalDeliveryCode::io;
    }
    QueuedHumanDelivery take_receipt() noexcept override {
        return checked(QueuedHumanDelivery{QueueRead::failed},
                       [&] { return portal::call_take_receipt(receipt_, ticket_); });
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
            clean = checked(false, [&] { return portal::call_close_queue(close_, ticket_) == 0; });
        }
        if (contexts_live_) {
            Gil gil;
            clear(); // all Python references retire before interpreter finalization
        }
        return clean;
    }
};
class PythonReviewBinding final : public ReviewBindingOperation {
    std::string module_;
    ReviewProviderSelection selection_;

  public:
    PythonReviewBinding(std::string module, ReviewProviderSelection selection)
        : module_(std::move(module)), selection_(std::move(selection)) {}
    ReviewBindingProof invoke() noexcept override {
        return checked(ReviewBindingProof{ReviewBindingCode::unconfirmed,
                                          {},
                                          {},
                                          {},
                                          false,
                                          "Physical Memory binding observation unavailable"},
                       [&] {
                           auto module = module_.c_str();
                           auto port =
                               portal::import_from<portal::import_symbols::review_binding_facet,
                                                   Backend::context_t>(module);
                           return portal::call_review_binding_facet(
                               port, selection_.root, selection_.provider, selection_.generation);
                       });
    }
};
class PythonReviewSource final : public ReviewSourceOperation {
    std::string root_;

  public:
    explicit PythonReviewSource(std::string root) : root_(std::move(root)) {}
    ReviewSourceReceipt invoke(std::string source) noexcept override {
        return checked(ReviewSourceReceipt{review::FacetCode::unavailable,
                                           "Memory proposal producer verification unavailable."},
                       [&] {
                           auto port =
                               portal::import_from<portal::import_symbols::review_source_facet,
                                                   Backend::context_t>(
                                   "pal.bunshin.native_memory_source_facade");
                           return portal::call_review_source_facet(port, root_, std::move(source));
                       });
    }
};
class PythonMutationOperation final : public mutation::Operation {
    std::string module_;
    ReviewProviderSelection selection_;

  public:
    PythonMutationOperation(std::string module, ReviewProviderSelection selection)
        : module_(std::move(module)), selection_(std::move(selection)) {}
    mutation::Reply invoke(mutation::Request request) noexcept override {
        if (request.provider != selection_.provider || selection_.generation.empty())
            return {mutation::Evidence::not_started, selection_.provider, {}, {}, {}, {}};
        return checked(mutation::Reply{}, [&] {
            auto module = module_.c_str();
            auto port =
                portal::import_from<portal::import_symbols::mutation_facet, Backend::context_t>(
                    module);
            return portal::call_mutation_facet(port, selection_.root, selection_.generation,
                                               std::move(request), selection_.embedding);
        });
    }
};
class PythonRecallOperation final : public recall::Operation {
    std::string module_;
    ReviewProviderSelection selection_;

  public:
    PythonRecallOperation(std::string module, ReviewProviderSelection selection)
        : module_(std::move(module)), selection_(std::move(selection)) {}
    void start(uv_loop_s&, recall::Query request,
               std::unique_ptr<recall::Reply> reply) noexcept override {
        recall::FacetReply unavailable{
            false, selection_.provider, {}, {}, "Memory recall provider unavailable."};
        if (request.provider != selection_.provider || selection_.generation.empty())
            return reply->finish(std::move(unavailable));
        reply->finish(checked(std::move(unavailable), [&] {
            auto module = module_.c_str();
            auto port =
                portal::import_from<portal::import_symbols::recall_facet, Backend::context_t>(
                    module);
            return portal::call_recall_facet(port, selection_.root, selection_.generation,
                                             std::move(request), selection_.embedding);
        }));
    }
};
class PythonReviewOperation final : public ReviewProviderOperation {
    std::string module_;
    ReviewProviderSelection selection_;

  public:
    PythonReviewOperation(std::string module, ReviewProviderSelection selection)
        : module_(std::move(module)), selection_(std::move(selection)) {}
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
        return checked(std::move(unavailable), [&] {
            auto module = module_.c_str();
            auto port =
                portal::import_from<portal::import_symbols::review_facet, Backend::context_t>(
                    module);
            return portal::call_review_facet(port, selection_.root, selection_.generation,
                                             std::move(request), selection_.embedding);
        });
    }
};
class PythonRefreshOperation final : public memory::index_refresh::Operation {
    std::string module_;
    ReviewProviderSelection selection_;
    const bool swap_;

  public:
    PythonRefreshOperation(std::string module, ReviewProviderSelection selection, bool swap = false)
        : module_(std::move(module)), selection_(std::move(selection)), swap_(swap) {}
    memory::index_refresh::Binding binding() const noexcept override {
        return {selection_.root, selection_.provider, selection_.generation};
    }
    memory::index_refresh::Receipt
    invoke(memory::index_refresh::Request request) noexcept override {
        using memory::index_refresh::Receipt;
        if (request.provider && *request.provider != selection_.provider)
            return {memory::index_refresh::Code::refused, {}, {}, "Unknown memory provider"};
        request.provider = selection_.provider;
        return checked(
            Receipt{memory::index_refresh::Code::unconfirmed,
                    {},
                    {},
                    "Memory index refresh outcome unavailable or unconfirmed."},
            [&] {
                auto module = module_.c_str();
                if (swap_) {
                    auto port = portal::import_from<portal::import_symbols::swap_index_facet,
                                                    Backend::context_t>(module);
                    return portal::call_swap_index_facet(port, selection_.root,
                                                         selection_.generation, std::move(request),
                                                         selection_.embedding);
                }
                auto port =
                    portal::import_from<portal::import_symbols::refresh_facet, Backend::context_t>(
                        module);
                return portal::call_refresh_facet(port, selection_.root, selection_.generation,
                                                  std::move(request), selection_.embedding);
            });
    }
};
class PythonSwapGeneration final : public memory::swap_facet::Operation {
    std::string module_;
    ReviewProviderSelection selection_;
    memory::swap_facet::Source source_;

  public:
    PythonSwapGeneration(std::string module, ReviewProviderSelection selection,
                         memory::swap_facet::Source source)
        : module_(std::move(module)), selection_(std::move(selection)), source_(std::move(source)) {
    }
    memory::swap_facet::Binding binding() const noexcept override {
        return {source_, selection_.provider};
    }
    memory::swap_facet::Reply invoke(memory::swap_facet::Request request) noexcept override {
        return checked(memory::swap_facet::Reply{memory::swap_facet::Code::unconfirmed,
                                                 {},
                                                 {},
                                                 {},
                                                 {},
                                                 "Memory provider generation effect unconfirmed."},
                       [&] {
                           auto name = module_.c_str();
                           auto port =
                               portal::import_from<portal::import_symbols::swap_generation_facet,
                                                   Backend::context_t>(name);
                           return portal::call_swap_generation_facet(
                               port, source_.root, selection_.provider, source_.provider,
                               source_.generation, std::move(request), selection_.embedding);
                       });
    }
};
ArchiveTokenizer archive_terms_port() noexcept {
    return [](std::string input) {
        return checked(std::string{}, [&] {
            auto name = "pal.shared.text_search";
            auto port = portal::import_from<portal::import_symbols::archive_terms_facet,
                                            Backend::context_t>(name);
            return portal::call_archive_terms_facet(port, std::move(input));
        });
    };
}
class PythonReviewFactory final : public ReviewProviderFactory {
    std::string module_;
    ReviewProviderSelection selection_;
    const bool refresh_;
    std::optional<bool> recall_available_, mutation_available_;

  public:
    PythonReviewFactory(std::string module, ReviewProviderSelection selection, bool refresh)
        : module_(std::move(module)), selection_(std::move(selection)), refresh_(refresh) {}
    ArchiveTokenizer archive_tokenizer() noexcept override {
        return archive_terms_port();
    }
    std::unique_ptr<mutation::Operation> make_mutation() noexcept override {
        if (selection_.generation.empty())
            return {};
        if (!mutation_available_)
            mutation_available_ = checked(false, [&] {
                auto name = module_.c_str();
                auto port =
                    portal::import_from<portal::import_symbols::mutation_facet, Backend::context_t>(
                        name);
                return true;
            });
        if (!*mutation_available_)
            return {};
        return std::unique_ptr<mutation::Operation>(
            new (std::nothrow) PythonMutationOperation(module_, selection_));
    }
    std::unique_ptr<recall::Operation> make_recall() noexcept override {
        // Optional for review-only providers. Probe once per mounted factory
        // when the resident actually declares the tool.
        if (selection_.generation.empty())
            return {};
        if (!recall_available_)
            recall_available_ = checked(false, [&] {
                auto name = module_.c_str();
                auto port =
                    portal::import_from<portal::import_symbols::recall_facet, Backend::context_t>(
                        name);
                return true;
            });
        if (!*recall_available_)
            return {};
        return std::unique_ptr<recall::Operation>(new (std::nothrow)
                                                      PythonRecallOperation(module_, selection_));
    }
    std::unique_ptr<ReviewBindingOperation> make_binding() noexcept override {
        return std::unique_ptr<ReviewBindingOperation>(
            new (std::nothrow) PythonReviewBinding(module_, selection_));
    }
    std::unique_ptr<ReviewProviderOperation> make() noexcept override {
        if (selection_.generation.empty())
            return {};
        return std::unique_ptr<ReviewProviderOperation>(
            new (std::nothrow) PythonReviewOperation(module_, selection_));
    }
    std::unique_ptr<memory::index_refresh::Operation> make_refresh() noexcept override {
        if (!refresh_ || selection_.generation.empty())
            return {};
        return std::unique_ptr<memory::index_refresh::Operation>(
            new (std::nothrow) PythonRefreshOperation(module_, selection_));
    }
    std::unique_ptr<memory::swap_facet::Operation>
    make_swap_generation(memory::swap_facet::Source source) noexcept override {
        if (!refresh_ || source.root != selection_.root || source.provider.empty() ||
            source.generation.empty() ||
            (!selection_.generation.empty() && (source.provider != selection_.provider ||
                                                source.generation != selection_.generation)))
            return {};
        if (!checked(false, [&] {
                auto name = module_.c_str();
                auto port = portal::import_from<portal::import_symbols::swap_generation_facet,
                                                Backend::context_t>(name);
                auto index = portal::import_from<portal::import_symbols::swap_index_facet,
                                                 Backend::context_t>(name);
                return true;
            }))
            return {};
        return std::unique_ptr<memory::swap_facet::Operation>(
            new (std::nothrow) PythonSwapGeneration(module_, selection_, std::move(source)));
    }
    std::unique_ptr<memory::index_refresh::Operation> make_swap_index() noexcept override {
        if (!refresh_ || selection_.generation.empty())
            return {};
        if (!checked(false, [&] {
                auto module = module_.c_str();
                auto port = portal::import_from<portal::import_symbols::swap_index_facet,
                                                Backend::context_t>(module);
                return true;
            }))
            return {};
        return std::unique_ptr<memory::index_refresh::Operation>(
            new (std::nothrow) PythonRefreshOperation(module_, selection_, true));
    }
};
constexpr char tool_facet_module[] = "pal.execution.native_tool_facet";
std::string tool_lower_ascii(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (unsigned char ch : input)
        out.push_back(static_cast<char>(std::tolower(ch)));
    return out;
}
// The facet publishes the rank manifest as JSON arrays in the same positional
// shape the Portal converter reads from the legacy Python tuple.
using RankWords = execution::search::Words;
std::variant<RankWords, std::string> parse_rank_words(ir::Json const& value) {
    if (!value.is_array())
        return std::string("search rank word list must be an array");
    RankWords words;
    words.reserve(value.size());
    for (auto const& item : value) {
        if (!item.is_string())
            return std::string("search rank word must be a string");
        words.push_back(item.get<std::string>());
    }
    return words;
}
bool parse_rank_words_into(ir::Json const& value, RankWords& target, std::string& error) {
    auto words = parse_rank_words(value);
    if (auto* err = std::get_if<std::string>(&words)) {
        error = std::move(*err);
        return false;
    }
    target = std::move(std::get<RankWords>(words));
    return true;
}
std::variant<execution::search::Policy, std::string> parse_rank_policy(ir::Json const& value) {
    if (!value.is_array() || value.size() != 8)
        return std::string("search rank policy must be an array of 8 fields");
    RankWords fields[7];
    for (std::size_t i = 0; i < 7; ++i) {
        std::string error;
        if (!parse_rank_words_into(value[i], fields[i], error))
            return error;
    }
    execution::search::Policy policy{
        std::move(fields[0]), std::move(fields[1]), std::move(fields[2]), std::move(fields[3]),
        std::move(fields[4]), std::move(fields[5]), std::move(fields[6]), {}};
    if (!value[7].is_array())
        return std::string("search rank fuzzy groups must be an array");
    for (auto const& group : value[7]) {
        RankWords words;
        std::string error;
        if (!parse_rank_words_into(group, words, error))
            return error;
        policy.fuzzy_groups.push_back(std::move(words));
    }
    return policy;
}
std::variant<execution::search::Record, std::string> parse_rank_record(ir::Json const& value) {
    if (!value.is_array() || value.size() != 14)
        return std::string("search rank record must be an array of 14 fields");
    std::string labels[3];
    for (std::size_t i = 0; i < 3; ++i) {
        if (!value[i].is_string())
            return std::string("search rank record label must be a string");
        labels[i] = value[i].get<std::string>();
    }
    RankWords fields[9];
    for (std::size_t i = 0; i < 9; ++i) {
        std::string error;
        if (!parse_rank_words_into(value[i + 3], fields[i], error))
            return error;
    }
    execution::search::Record record{std::move(labels[0]),
                                     std::move(labels[1]),
                                     std::move(labels[2]),
                                     std::move(fields[0]),
                                     std::move(fields[1]),
                                     std::move(fields[2]),
                                     std::move(fields[3]),
                                     std::move(fields[4]),
                                     std::move(fields[5]),
                                     std::move(fields[6]),
                                     std::move(fields[7]),
                                     std::move(fields[8]),
                                     {},
                                     {}};
    if (!value[12].is_array() || !value[13].is_array())
        return std::string("search rank rules and intents must be arrays");
    for (auto const& rule : value[12]) {
        if (!rule.is_array() || rule.size() != 3)
            return std::string("search rank rule must be an array of 3 word lists");
        execution::search::Rule parsed;
        RankWords* targets[3] = {&parsed.requires_any, &parsed.terms, &parsed.domain_terms};
        for (std::size_t i = 0; i < 3; ++i) {
            std::string error;
            if (!parse_rank_words_into(rule[i], *targets[i], error))
                return error;
        }
        record.rules.push_back(std::move(parsed));
    }
    for (auto const& intent : value[13]) {
        if (!intent.is_array() || intent.size() != 2)
            return std::string("search rank intent must be an array of 2 word lists");
        execution::search::Intent parsed;
        std::string error;
        if (!parse_rank_words_into(intent[0], parsed.words, error) ||
            !parse_rank_words_into(intent[1], parsed.leading, error))
            return error;
        record.intents.push_back(std::move(parsed));
    }
    return record;
}
std::variant<execution::search::Manifest, std::string> parse_search_rank(ir::Json const& value) {
    if (!value.is_array() || value.size() != 3)
        return std::string("search rank manifest must be [generation, policy, records]");
    if (!value[0].is_number_unsigned() || !value[0].get<std::uint64_t>())
        return std::string("search rank generation must be a positive integer");
    auto policy = parse_rank_policy(value[1]);
    if (auto* err = std::get_if<std::string>(&policy))
        return std::move(*err);
    if (!value[2].is_array())
        return std::string("search rank records must be an array");
    execution::search::Manifest manifest{
        value[0].get<std::uint64_t>(), std::move(std::get<execution::search::Policy>(policy)), {}};
    manifest.records.reserve(value[2].size());
    for (auto const& row : value[2]) {
        auto record = parse_rank_record(row);
        if (auto* err = std::get_if<std::string>(&record))
            return std::move(*err);
        manifest.records.push_back(std::move(std::get<execution::search::Record>(record)));
    }
    return manifest;
}
struct DeclaredTools {
    ToolFacetManifest manifest;
    execution::admission::Table rules;
};
std::variant<DeclaredTools, std::string> parse_tool_facet_manifest(std::string raw) {
    auto doc = ir::Json::parse(raw, nullptr, false);
    if (doc.is_discarded())
        return std::string("invalid tool facet manifest JSON");
    if (!doc.is_object() || !doc.contains("ok") || !doc["ok"].is_boolean() ||
        !doc["ok"].get<bool>()) {
        auto err = doc.is_object() && doc.contains("error") && doc["error"].is_string()
                       ? doc["error"].get<std::string>()
                       : std::string("tool facet describe refused");
        return err;
    }
    ToolFacetManifest manifest;
    execution::admission::Table rules;
    if (!doc.contains("generation") || !doc["generation"].is_number_unsigned() ||
        !doc["generation"].get<std::uint64_t>())
        return std::string("invalid tool facet generation");
    manifest.generation = doc["generation"].get<std::uint64_t>();
    if (auto guides = doc.find("developer_guides"); guides != doc.end()) {
        if (!guides->is_array() || guides->size() > 64)
            return std::string("invalid developer guide list");
        for (auto const& guide : *guides) {
            if (!guide.is_object() || guide.size() != 4 || !guide.contains("priority") ||
                !guide["priority"].is_number_unsigned() ||
                guide["priority"].get<std::uint64_t>() > 100)
                return std::string("invalid developer guide");
            for (auto key : {"section", "title", "text"})
                if (!guide.contains(key) || !guide[key].is_string() ||
                    guide[key].get_ref<std::string const&>().empty() ||
                    guide[key].get_ref<std::string const&>().size() > 16384 ||
                    guide[key].get_ref<std::string const&>().find('\0') != std::string::npos)
                    return std::string("invalid developer guide text");
            auto section = guide["section"].get<std::string>();
            auto allowed = std::ranges::any_of(prompt::sections, [&](auto item) {
                return item.name == section && item.region == prompt::Region::developer &&
                       section != "persona";
            });
            if (!allowed)
                return std::string("invalid developer guide placement");
            manifest.guides.push_back({std::move(section), guide["title"].get<std::string>(),
                                       guide["text"].get<std::string>(),
                                       guide["priority"].get<std::int64_t>()});
        }
    }
    if (doc.contains("service_deadline")) {
        if (!doc["service_deadline"].is_boolean())
            return std::string("invalid service deadline flag");
        manifest.service_deadline = doc["service_deadline"].get<bool>();
    }
    if (doc.contains("turn_destinations")) {
        if (!doc["turn_destinations"].is_boolean())
            return std::string("invalid turn destination flag");
        manifest.turn_destinations = doc["turn_destinations"].get<bool>();
    }
    if (doc.contains("deadline_writes")) {
        if (!manifest.service_deadline || !doc["deadline_writes"].is_array())
            return std::string("invalid service deadline writes");
        for (auto const& alias : doc["deadline_writes"]) {
            if (!alias.is_string() || alias.get_ref<const std::string&>().empty())
                return std::string("invalid service deadline alias");
            manifest.deadline_writes.push_back(alias.get<std::string>());
        }
    }
    if (doc.contains("controls")) {
        if (!doc["controls"].is_array())
            return std::string("invalid controls");
        for (auto const& group : doc["controls"]) {
            if (!group.is_object() || !group.contains("owner") || !group["owner"].is_string() ||
                !group.contains("binding") || !group["binding"].is_number_unsigned() ||
                !group.contains("commands") || !group["commands"].is_array() ||
                !group.contains("actions") || !group["actions"].is_array())
                return std::string("invalid plugin controls");
            PluginCommands controls{
                group["owner"].get<std::string>(), 0, group["binding"].get<std::uint64_t>(), {}};
            if (!group.contains("interactions") || !group["interactions"].is_array())
                return std::string("invalid plugin interactions");
            for (auto const& key : group["interactions"]) {
                if (!key.is_string())
                    return std::string("invalid plugin interaction key");
                controls.interactions.push_back(key.get<std::string>());
            }
            for (auto const& row : group["commands"]) {
                for (auto key : {"name", "usage", "description", "label", "interaction"})
                    if (!row.contains(key) || !row[key].is_string())
                        return std::string("invalid plugin command");
                if (!row.contains("confirm") || !row["confirm"].is_boolean() ||
                    !row.contains("public") || !row["public"].is_boolean() ||
                    !row.contains("aliases") || !row["aliases"].is_array() ||
                    !std::ranges::all_of(row["aliases"],
                                         [](auto const& alias) { return alias.is_string(); }))
                    return std::string("invalid plugin command flags");
                controls.declarations.push_back(
                    {{row["name"].get<std::string>(), row["usage"].get<std::string>(),
                      row["description"].get<std::string>(), row["public"].get<bool>()},
                     row["aliases"].get<std::vector<std::string>>(),
                     controls.declarations.size() + 1,
                     row["label"].get<std::string>(),
                     row["interaction"].get<std::string>(),
                     row["confirm"].get<bool>()});
            }
            for (auto const& row : group["actions"]) {
                if (!row.contains("kind") || !row["kind"].is_string() ||
                    !row.contains("maintenance") || !row["maintenance"].is_boolean() ||
                    !row.contains("access") ||
                    (row["access"] != "shared" && row["access"] != "exclusive"))
                    return std::string("invalid plugin action");
                controls.actions.push_back(
                    {row["kind"].get<std::string>(), controls.actions.size() + 1,
                     row["access"] == "shared" ? execution::GateMode::shared
                                               : execution::GateMode::exclusive,
                     row["maintenance"].get<bool>()});
            }
            if (controls.owner.empty() || !controls.binding_generation ||
                controls.binding_generation > manifest.generation ||
                (controls.declarations.empty() && controls.actions.empty() &&
                 controls.interactions.empty()))
                return std::string("invalid control generation");
            manifest.controls.push_back(std::move(controls));
        }
    }
    if (doc.contains("dormant")) {
        if (!doc["dormant"].is_array())
            return std::string("invalid dormant declarations");
        for (auto const& row : doc["dormant"]) {
            if (!row.is_object() || row.size() != 4 || !row.contains("input_schema") ||
                !row["input_schema"].is_object())
                return std::string("invalid dormant schema");
            for (auto key : {"alias", "canonical", "description"})
                if (!row.contains(key) || !row[key].is_string() ||
                    row[key].get_ref<std::string const&>().empty())
                    return std::string("invalid dormant tool declaration");
            ir::ToolDefinition def;
            def.name = row["alias"].get<std::string>();
            def.description = row["description"].get<std::string>();
            def.input_schema = row["input_schema"];
            manifest.dormant.push_back({std::move(def), row["canonical"].get<std::string>()});
        }
    }
    if (doc.contains("manageable")) {
        if (!doc["manageable"].is_array())
            return std::string("invalid plugin management roster");
        for (auto const& name : doc["manageable"]) {
            if (!name.is_string())
                return std::string("invalid plugin management target");
            manifest.manageable.push_back(name.get<std::string>());
        }
    }
    manifest.dispatch.generation = manifest.generation;
    manifest.catalog.generation = manifest.generation;
    manifest.catalog.domains = "[]";
    if (!doc.contains("expose_discovery_builtins") ||
        !doc["expose_discovery_builtins"].is_boolean())
        return std::string("invalid tool discovery flag");
    manifest.expose_discovery_builtins = doc["expose_discovery_builtins"].get<bool>();
    if (!doc.contains("tools") || !doc["tools"].is_array())
        return std::string("invalid tool facet declarations");
    std::uint64_t alias_token = 1, binding_token = 1;
    for (auto const& item : doc["tools"]) {
        if (!item.is_object() || !item.contains("alias") || !item["alias"].is_string() ||
            !item.contains("canonical") || !item["canonical"].is_string()) {
            return std::string("tool facet entry missing alias or canonical");
        }
        auto alias = item["alias"].get<std::string>();
        auto canonical = item["canonical"].get<std::string>();
        if (!item.contains("mode") || !item["mode"].is_string())
            return std::string("missing tool visibility");
        auto mode_str = item["mode"].get<std::string>();
        if (mode_str != "direct" && mode_str != "indirect")
            return std::string("invalid tool visibility");
        for (auto key : {"namespace", "family", "module_id"})
            if (item.contains(key) && !item[key].is_string())
                return std::string("invalid search classification");
        auto space = item.value("namespace", std::string{});
        auto family = item.value("family", std::string{});
        auto module_id = item.value("module_id", std::string("python"));
        auto mode = mode_str == "indirect" ? execution::Mode::indirect : execution::Mode::direct;
        const bool provider_visible = (mode == execution::Mode::direct);
        if (!item.contains("requires_approval") || !item["requires_approval"].is_boolean() ||
            !item.contains("consent") || !item["consent"].is_string())
            return std::string("missing tool authorization declaration");
        auto consent = execution::admission::mode(item["consent"].get<std::string>());
        if (!consent)
            return std::string("invalid consent mode");
        execution::admission::Rule rule{canonical, mode_str, item["requires_approval"].get<bool>(),
                                        *consent};
        if (rule.restricted()) {
            for (auto key : {"resident_recall", "resident_management", "resident_mutation",
                             "inspect_registry"})
                if (item.contains(key) && item[key] == true)
                    return std::string("plugin authority cannot guard a resident-only route");
        }
        if (!rules.emplace(alias, std::move(rule)).second)
            return std::string("duplicate tool authorization");

        if (item.contains("isolated_transform")) {
            auto const& limits = item["isolated_transform"];
            if (provider_visible || !limits.is_object() || limits.size() != 2 ||
                !limits.contains("output_tokens") ||
                !limits["output_tokens"].is_number_unsigned() || !limits.contains("temperature") ||
                !limits["temperature"].is_number())
                return std::string("invalid isolated transform policy");
            manifest.transform_routes.push_back({alias,
                                                 canonical,
                                                 {limits["output_tokens"].get<std::uint64_t>(),
                                                  limits["temperature"].get<double>()}});
        }
        if (item.contains("resident_management")) {
            if (!item["resident_management"].is_boolean())
                return std::string("invalid management flag");
            if (item["resident_management"].get<bool>()) {
                if (manifest.resident_management || provider_visible || alias != "manage_plugin" ||
                    canonical != "op_plugin_mgmt_manage" || module_id != "plugins" ||
                    space != "operation" || family != "management" ||
                    item.contains("isolated_transform"))
                    return std::string("invalid plugin management declaration");
                manifest.resident_management = true;
            }
        }
        if (item.contains("resident_mutation")) {
            if (!item["resident_mutation"].is_boolean())
                return std::string("invalid resident mutation flag");
            if (item["resident_mutation"].get<bool>()) {
                bool known = (alias == "remember_memory" && canonical == "op_memory_write") ||
                             (alias == "update_memory" && canonical == "op_memory_update") ||
                             (alias == "forget_memory" && canonical == "op_memory_delete");
                if (!known || !provider_visible || space != "operation" || module_id != "memory")
                    return std::string("invalid resident memory route");
                manifest.resident_mutations.push_back(alias);
            }
        }
        if (item.contains("resident_recall")) {
            if (!item["resident_recall"].is_boolean())
                return std::string("invalid resident recall flag");
            if (item["resident_recall"].get<bool>()) {
                if (manifest.resident_recall || !provider_visible || alias != "recall_memory" ||
                    canonical != "op_memory_recall" || space != "operation" ||
                    module_id != "memory")
                    return std::string("invalid resident recall route");
                manifest.resident_recall = true;
            }
        }
        if (item.contains("inspect_registry")) {
            if (!item["inspect_registry"].is_boolean())
                return std::string("invalid registry inspection flag");
            if (item["inspect_registry"].get<bool>()) {
                if (manifest.inspect_registry || provider_visible ||
                    alias != "inspect_execution_state" || canonical != "intro_module_exec_show" ||
                    space != "introspection" || module_id != "execution")
                    return std::string("invalid registry inspection route");
                manifest.inspect_registry = true;
            }
        }
        for (auto key : {"description", "domain", "summary"})
            if (!item.contains(key) || !item[key].is_string())
                return std::string("invalid tool description");
        if (!item.contains("input_schema") || !item["input_schema"].is_object())
            return std::string("invalid tool schema");
        if (auto purpose = item.find("context_purpose"); purpose != item.end()) {
            if (*purpose == "prompt_context")
                manifest.context_purposes.emplace(alias, ContentPurpose::prompt_context);
            else if (*purpose != "tool_output")
                return std::string("invalid tool context purpose");
        }
        if (auto tag = item.find("echo_tag"); tag != item.end()) {
            if (!tag->is_string())
                return std::string("invalid channel echo tag");
            auto const& name = tag->get_ref<std::string const&>();
            if (name.empty() || name.size() > 64 ||
                name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_.-") !=
                    std::string::npos ||
                !manifest.echo_tags.emplace(alias, name).second)
                return std::string("invalid channel echo declaration");
        }
        if (auto hints = item.find("next_tool_hints"); hints != item.end()) {
            if (!hints->is_array() || hints->empty())
                return std::string("invalid next-tool hints");
            for (auto const& hint : *hints) {
                if (!hint.is_object() || hint.size() != 3)
                    return std::string("invalid next-tool hint shape");
                for (auto key : {"name", "signature", "use_when"})
                    if (!hint.contains(key) || !hint[key].is_string() ||
                        hint[key].get_ref<std::string const&>().empty())
                        return std::string("invalid next-tool hint field");
            }
            if (!manifest.success_hints.emplace(alias, hints->dump()).second)
                return std::string("duplicate next-tool hints");
        }
        auto desc = item["description"].get<std::string>();
        auto domain = item["domain"].get<std::string>();
        auto summary = item["summary"].get<std::string>();
        auto schema = item["input_schema"];
        if (!item.contains("tags") || !item["tags"].is_array())
            return std::string("invalid tool tags");
        std::vector<std::string> tags;
        for (auto const& t : item["tags"]) {
            if (!t.is_string())
                return std::string("invalid tool tag");
            tags.push_back(t.get<std::string>());
        }
        ir::ToolDefinition def;
        def.name = alias;
        def.description = desc;
        auto presentation = item.find("provider_schema");
        if (presentation != item.end() && (!provider_visible || !presentation->is_object()))
            return std::string("invalid provider schema");
        def.input_schema = presentation == item.end() ? schema : *presentation;
        ir::Json sig_doc = {
            {"name", alias}, {"description", desc}, {"input_schema", def.input_schema}};
        auto signature = sig_doc.dump();
        if (provider_visible) {
            manifest.provider_tools.push_back(std::move(def));
            manifest.surface.rows.push_back({alias, signature, alias});
        } else {
            manifest.surface.rows.push_back({alias, signature, ""});
        }
        manifest.dispatch.bindings.push_back(
            {canonical, std::string(execution::singleton), binding_token++});
        manifest.dispatch.aliases.push_back(
            {alias, canonical, mode, provider_visible, alias_token++});
        ir::Json search_doc = {{"alias", alias},        {"domain", domain},   {"summary", summary},
                               {"mode", mode_str},      {"namespace", space}, {"family", family},
                               {"module_id", module_id}};
        if (auto details = item.find("search_contract"); details != item.end()) {
            if (!details->is_object())
                return std::string("invalid discovery contract");
            for (auto const& [key, value] : details->items()) {
                if (key == "execution" || key == "input_contract") {
                    if (!value.is_object())
                        return std::string("invalid discovery schema");
                } else if (key == "tags") {
                    if (!value.is_array() || !std::ranges::all_of(value, [](auto const& tag) {
                            return tag.is_string();
                        }))
                        return std::string("invalid discovery tags");
                } else if ((key != "use_when" && key != "do_not_use_when") || !value.is_string())
                    return std::string("invalid discovery guidance");
            }
            search_doc = *details;
            search_doc["alias"] = alias;
            search_doc["domain"] = domain;
            search_doc["purpose"] = summary;
            search_doc["invocation_mode"] = mode_str;
            search_doc["namespace"] = space;
            search_doc["family"] = family;
            search_doc["module_id"] = module_id;
        }
        ir::Json contract_doc = {{"alias", alias},
                                 {"canonical", canonical},
                                 {"description", desc},
                                 {"input_schema", schema}};
        if (auto output = item.find("output_schema"); output != item.end()) {
            if (!output->is_object())
                return std::string("invalid tool output schema");
            contract_doc["output_schema"] = *output;
        }
        manifest.catalog.rows.push_back(
            {alias, tool_lower_ascii(alias), domain, std::move(space), std::move(family),
             std::move(module_id), std::move(tags), search_doc.dump(),
             provider_visible ? signature : std::string{}, contract_doc.dump()});
    }
    if (auto aliases = doc.find("domain_aliases"); aliases != doc.end()) {
        if (!aliases->is_object())
            return std::string("invalid discovery domain aliases");
        for (auto const& [key, owner] : aliases->items()) {
            if (key.empty() || !owner.is_string() || owner.empty())
                return std::string("invalid discovery domain alias");
            manifest.catalog.domain_aliases.emplace(key, owner.get<std::string>());
        }
    }
    if (doc.contains("search_rank")) {
        auto rank = parse_search_rank(doc["search_rank"]);
        if (auto* err = std::get_if<std::string>(&rank))
            return std::move(*err);
        auto parsed = std::get<execution::search::Manifest>(std::move(rank));
        if (parsed.generation != manifest.generation)
            return std::string("search rank generation does not match the facet generation");
        manifest.search_rank = std::move(parsed);
    }
    return DeclaredTools{std::move(manifest), std::move(rules)};
}
class PythonTaskEvents final : public TaskEventSource {
    std::string root_;
    const TaskEventBinding binding_;

  public:
    PythonTaskEvents(std::string root, TaskEventBinding binding)
        : root_(std::move(root)), binding_(std::move(binding)) {}
    int descriptor() const noexcept override {
        return binding_.descriptor;
    }
    TaskDecision select(TaskSelection selection) noexcept override {
        auto code = checked(-1, [&] {
            const char* module = tool_facet_module;
            auto port =
                portal::import_from<portal::import_symbols::select_task_action, Backend::context_t>(
                    module);
            return portal::call_select_task_action(port, root_, binding_.registration,
                                                   std::move(selection));
        });
        return code == 1   ? TaskDecision::accepted
               : code == 2 ? TaskDecision::refused
                           : TaskDecision::uncertain;
    }
    TaskRead take() noexcept override {
        return checked(TaskRead{TaskPoll::failed}, [&] {
            const char* module = tool_facet_module;
            auto port =
                portal::import_from<portal::import_symbols::take_task_event, Backend::context_t>(
                    module);
            return portal::call_take_task_event(port, root_, binding_.registration);
        });
    }
    TaskRead settle(std::string claim, TaskDisposition code) noexcept override {
        return checked(TaskRead{TaskPoll::failed}, [&] {
            const char* module = tool_facet_module;
            auto port =
                portal::import_from<portal::import_symbols::settle_task_event, Backend::context_t>(
                    module);
            return portal::call_settle_task_event(port, root_, binding_.registration,
                                                  std::move(claim), static_cast<unsigned>(code));
        });
    }
};
TaskEventBinding resolve_task_events(std::string root, std::uint64_t generation) noexcept {
    return checked(TaskEventBinding{}, [&] {
        auto port =
            portal::import_from<portal::import_symbols::task_event_binding, Backend::context_t>(
                tool_facet_module);
        return portal::call_task_event_binding(port, std::move(root), ToolGeneration{generation});
    });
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
        : root_(std::move(root)), producer_(std::move(producer)) {}
    std::variant<ToolFacetManifest, std::string> describe() noexcept override {
        auto raw = checked(std::string{}, [&] {
            const char* module = tool_facet_module;
            auto port = portal::import_from<portal::import_symbols::describe_tool_facet,
                                            Backend::context_t>(module);
            return portal::call_describe_tool_facet(port, root_);
        });
        if (raw.empty())
            return std::string("tool facet describe transport failed");
        auto parsed = parse_tool_facet_manifest(std::move(raw));
        if (auto* error = std::get_if<std::string>(&parsed))
            return std::move(*error);
        auto declared = std::get<DeclaredTools>(std::move(parsed));
        turn_destinations_ = declared.manifest.turn_destinations;
        rules_.insert_or_assign(declared.manifest.generation, std::move(declared.rules));
        return std::move(declared.manifest);
    }
    struct Released final : FacetReplyPort<int> {
        FacetReplyOwner<ToolBindingOutcome> reply;
        std::uint64_t generation;
        std::string error;
        Released(decltype(reply) done, std::uint64_t id, std::string detail)
            : reply(std::move(done)), generation(id), error(std::move(detail)) {}
        void finish(int code) noexcept override {
            if (code)
                error =
                    error.empty() ? "tool generation cleanup failed" : error + "; rollback failed";
            if (error.empty())
                reply->finish(ToolBindingReleased{generation});
            else
                reply->finish(std::move(error));
        }
    };
    void start_bindings(ToolBindingWork work,
                        FacetReplyOwner<ToolBindingOutcome> reply) noexcept override {
        auto release = [&](std::uint64_t id, std::string diagnostic) {
            rules_.erase(id);
            FacetReplyOwner<int> done(new (std::nothrow)
                                          Released(std::move(reply), id, std::move(diagnostic)));
            if (!done)
                return reply->finish(std::string("tool generation retirement allocation failed"));
            int code = checked(-1, [&] {
                auto port =
                    portal::import_from<portal::import_symbols::start_release_tool_generation,
                                        Backend::context_t>(tool_facet_module);
                return portal::call_start_release_tool_generation(port, root_, ToolGeneration{id},
                                                                  std::move(done));
            });
            if (code != 0)
                std::fputs("Tool generation retirement submission refused\n", stderr);
        };
        if (auto* request = std::get_if<ToolBindingRelease>(&work))
            return release(request->generation, {});
        auto change = std::get<ToolBindingChange>(std::move(work));
        auto generation = change.generation;
        bool changes_source = !producer_.empty() && change.provider == producer_;
        bool attach = change.attach;
        auto raw = checked(std::string{}, [&] {
            auto port =
                portal::import_from<portal::import_symbols::stage_tool_binding, Backend::context_t>(
                    tool_facet_module);
            return portal::call_stage_tool_binding(port, root_, std::move(change));
        });
        if (raw.empty())
            return reply->finish(std::string("tool generation staging transport failed"));
        auto parsed = parse_tool_facet_manifest(raw);
        if (auto* declared = std::get_if<DeclaredTools>(&parsed);
            declared && declared->manifest.generation == generation) {
            auto* ready = &declared->manifest;
            if (!rules_.emplace(generation, std::move(declared->rules)).second)
                return reply->finish(std::string("duplicate authorization generation"));
            if (!changes_source)
                return reply->finish(std::move(*ready));
            auto binding = resolve_task_events(root_, generation);
            if (!attach && binding.descriptor == -1)
                return reply->finish(TaskBinding{std::move(*ready), {}});
            if (attach && binding.descriptor >= 0) {
                auto source = std::unique_ptr<TaskEventSource>(
                    new (std::nothrow) PythonTaskEvents(root_, std::move(binding)));
                if (source)
                    return reply->finish(TaskBinding{std::move(*ready), std::move(source)});
            }
            return release(generation, "task event staging failed");
        }
        auto envelope = ir::Json::parse(raw, nullptr, false);
        auto* error = std::get_if<std::string>(&parsed);
        auto diagnostic =
            error ? std::move(*error) : std::string("staged tool generation mismatch");
        if (envelope.is_object() &&
            ((envelope.contains("ok") && envelope["ok"] == true) ||
             (envelope.contains("rollback") && envelope["rollback"] == true)))
            return release(generation, std::move(diagnostic));
        reply->finish(std::move(diagnostic));
    }
    void start_deadline(std::uint64_t generation, channel::TaskDestinations routes,
                        DeadlineReplyOwner reply) noexcept override {
        auto code = checked(-1, [&] {
            auto port = portal::import_from<portal::import_symbols::start_service_deadline,
                                            Backend::context_t>(tool_facet_module);
            return portal::call_start_service_deadline(port, root_, ToolGeneration{generation},
                                                       std::move(routes), std::move(reply));
        });
        if (code != 0)
            std::fputs("Native service deadline submission refused\n", stderr);
    }
    void start_control(std::uint64_t generation, std::string wire,
                       ControlReplyOwner reply) noexcept override {
        auto code = checked(-1, [&] {
            auto port = portal::import_from<portal::import_symbols::start_control_generation,
                                            Backend::context_t>(tool_facet_module);
            return portal::call_start_control_generation(port, root_, ToolGeneration{generation},
                                                         std::move(wire), std::move(reply));
        });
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
        auto code = checked(-1, [&] {
            auto port = portal::import_from<portal::import_symbols::start_tool_invocation_v2,
                                            Backend::context_t>(tool_facet_module);
            return portal::call_start_tool_invocation_v2(
                port, root_, ToolGeneration{generation},
                AdmittedInvocation{std::move(request), rule->second}, std::move(reply));
        });
        if (code != 0)
            std::fputs("Native tool submission refused\n", stderr);
    }
    bool lifecycle(ToolFacetLifecycleKind kind, std::string turn_id,
                   std::optional<channel::UserRoute> origin,
                   channel::TaskDestinations destinations) noexcept override {
        return checked(false, [&] {
            const char* module = tool_facet_module;
            auto port = portal::import_from<portal::import_symbols::lifecycle_tool_facet,
                                            Backend::context_t>(module);
            channel::UserRoute route{};
            if ((!producer_.empty() || turn_destinations_) && origin)
                route = std::move(*origin);
            else {
                route.reply_target.clear();
                destinations.routes.clear();
            }
            if (!turn_destinations_)
                std::erase_if(destinations.routes,
                              [](auto const& value) { return value.scope.empty(); });
            return portal::call_lifecycle_tool_facet(
                       port, root_, static_cast<unsigned>(kind), std::move(turn_id),
                       std::move(route.endpoint), std::move(route.channel),
                       std::move(route.reply_target), std::move(route.scope),
                       std::move(destinations)) == 0;
        });
    }
    bool asynchronous_delivery() const noexcept override {
        return true;
    }
    void start_delivery(std::string token, ToolFacetDeliveryAction action,
                        FacetReplyOwner<int> reply) noexcept override {
        auto submitted = checked(-1, [&] {
            auto port = portal::import_from<portal::import_symbols::start_tool_delivery,
                                            Backend::context_t>(tool_facet_module);
            return portal::call_start_tool_delivery(
                port, root_, std::move(token), static_cast<unsigned>(action), std::move(reply));
        });
        if (submitted != 0)
            std::fputs("Native tool delivery submission refused\n", stderr);
    }
};
class PythonToolRetirement final : public ToolFacetRetirement {
    const std::string root_;

  public:
    explicit PythonToolRetirement(std::string root) : root_(std::move(root)) {}
    bool close() noexcept override {
        return checked(false, [&] {
            const char* module = tool_facet_module;
            auto port =
                portal::import_from<portal::import_symbols::close_tool_facet, Backend::context_t>(
                    module);
            return portal::call_close_tool_facet(port, root_) == 0;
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
    if (!::dladdr(reinterpret_cast<void const*>(&publish_image_location), &image) ||
        !image.dli_fname || image.dli_fname[0] != '/')
        return false;
    portal::image::Object value(PyUnicode_DecodeFSDefault(image.dli_fname));
    return value && PySys_SetObject("_pal_language_image", value.get()) == 0;
}
class PythonLanguagePorts final : public LanguagePortFactory {
    std::optional<LanguageRuntimeOptions> options_;
    PyThreadState* saved_ = nullptr; // CPython ABI token, restored exactly once
    std::thread::id owner_;
    bool attempted_ = false, cleanup_ok_ = true;
    bool initialize() noexcept {
        if (!options_)
            return Py_IsInitialized();
        if (saved_)
            return owner_ == std::this_thread::get_id();
        if (attempted_ || Py_IsInitialized())
            return false;
        attempted_ = true;
        owner_ = std::this_thread::get_id();
        PyConfig config;
        PyConfig_InitPythonConfig(&config);
        config.use_environment = 0;
        config.safe_path = 1;
        config.install_signal_handlers = 0;
        config.write_bytecode = 0;
        auto status = PyConfig_SetBytesString(&config, &config.program_name,
                                              options_->python_executable.c_str());
        if (!PyStatus_Exception(status))
            status = Py_InitializeFromConfig(&config);
        PyConfig_Clear(&config);
        if (PyStatus_Exception(status)) {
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
        : options_(std::move(options)) {}
    std::unique_ptr<HumanQueuePort> create(std::string module, std::string ticket,
                                           channel::CommandMenu menu,
                                           ChannelGeneration generation) noexcept override {
        if (!initialize())
            return {};
        return std::unique_ptr<HumanQueuePort>(new (std::nothrow) PythonPort(
            std::move(module), std::move(ticket), std::move(menu), std::move(generation)));
    }
    bool refresh_channel_menu(ChannelGeneration generation,
                              channel::CommandMenu menu) noexcept override {
        if (generation.first_ticket.empty() || !Py_IsInitialized())
            return false;
        return checked(false, [&] {
            auto module = installed_channel_adapter.data();
            auto port = portal::import_from<portal::import_symbols::refresh_channel_menu,
                                            Backend::context_t>(module);
            return portal::call_refresh_channel_menu(port, std::move(generation.first_ticket),
                                                     std::move(menu)) == 0;
        });
    }
    ChannelRelease release_channel(std::string module,
                                   ChannelGeneration generation) noexcept override {
        if (module != installed_channel_adapter)
            return ChannelRelease::unsupported;
        if (generation.first_ticket.empty() || !Py_IsInitialized())
            return ChannelRelease::failed;
        return checked(ChannelRelease::failed, [&] {
            auto name = module.c_str();
            auto port = portal::import_from<portal::import_symbols::release_channel_generation,
                                            Backend::context_t>(name);
            auto code =
                portal::call_release_channel_generation(port, std::move(generation.first_ticket));
            return code == 0   ? ChannelRelease::released
                   : code == 1 ? ChannelRelease::busy
                               : ChannelRelease::failed;
        });
    }
    std::function<bool(std::string)> observation_port(std::string root) noexcept override {
        if (!initialize())
            return {};
        return [root = std::move(root)](std::string frame) {
            return checked(-1, [&] {
                       auto port =
                           portal::import_from<portal::import_symbols::post_core_observation,
                                               Backend::context_t>(
                               "pal.shared.native_observations");
                       return portal::call_post_core_observation(port, std::string(root),
                                                                 std::move(frame));
                   }) == 1;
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
        if (!checked(false, [&] {
                auto name = module.c_str();
                {
                    auto port = portal::import_from<portal::import_symbols::review_facet,
                                                    Backend::context_t>(name);
                    auto binding = portal::import_from<portal::import_symbols::review_binding_facet,
                                                       Backend::context_t>(name);
                }
                if (index_refresh) {
                    auto refresh = portal::import_from<portal::import_symbols::refresh_facet,
                                                       Backend::context_t>(name);
                }
                return true;
            }))
            return {};
        return std::unique_ptr<ReviewProviderFactory>(new (std::nothrow) PythonReviewFactory(
            std::move(module), std::move(selection), index_refresh));
    }
    std::unique_ptr<ReviewSourceOperation>
    create_bunshin_review_source(std::string root) noexcept override {
        if (!initialize())
            return {};
        return std::unique_ptr<ReviewSourceOperation>(new (std::nothrow)
                                                          PythonReviewSource(std::move(root)));
    }
    ToolFacetScope create_tool_facet(std::string root, ToolFacetMount mount) noexcept override {
        if (!initialize())
            return {};
        auto facet = std::unique_ptr<ToolFacet>(new (std::nothrow)
                                                    PythonToolFacet(root, mount.owned_provider));
        auto retirement =
            std::unique_ptr<ToolFacetRetirement>(new (std::nothrow) PythonToolRetirement(root));
        if (!facet || !retirement)
            return {};
        bool opened = checked(false, [&] {
            const char* module = tool_facet_module;
            auto open = portal::import_from<portal::import_symbols::open_installed_tool_facet,
                                            Backend::context_t>(module);
            auto describe = portal::import_from<portal::import_symbols::describe_tool_facet,
                                                Backend::context_t>(module);
            auto stage =
                portal::import_from<portal::import_symbols::stage_tool_binding, Backend::context_t>(
                    module);
            auto release =
                portal::import_from<portal::import_symbols::start_release_tool_generation,
                                    Backend::context_t>(module);
            (void)stage;
            (void)release;
            auto invoke = portal::import_from<portal::import_symbols::start_tool_invocation_v2,
                                              Backend::context_t>(module);
            auto lifecycle = portal::import_from<portal::import_symbols::lifecycle_tool_facet,
                                                 Backend::context_t>(module);
            auto settle = portal::import_from<portal::import_symbols::start_tool_delivery,
                                              Backend::context_t>(module);
            auto close =
                portal::import_from<portal::import_symbols::close_tool_facet, Backend::context_t>(
                    module);
            (void)describe;
            (void)invoke;
            (void)lifecycle;
            (void)settle;
            (void)close;
            return portal::call_open_installed_tool_facet(open, root, mount.owned_provider,
                                                          std::move(mount.services)) == 0;
        });
        if (!opened) {
            cleanup_ok_ = false;
            return {};
        }
        std::unique_ptr<TaskEventSource> events, observations;
        auto observation = checked(TaskEventBinding{}, [&] {
            auto port = portal::import_from<portal::import_symbols::tool_observation_binding,
                                            Backend::context_t>(tool_facet_module);
            return portal::call_tool_observation_binding(port, root);
        });
        if (observation.descriptor != -1) {
            if (observation.descriptor >= 0)
                observations.reset(new (std::nothrow)
                                       PythonTaskEvents(root, std::move(observation)));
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
                    events.reset(new (std::nothrow)
                                     PythonTaskEvents(std::move(root), std::move(binding)));
                if (!events) {
                    if (!retirement->close())
                        cleanup_ok_ = false;
                    return {};
                }
            }
        }
        return {std::move(facet), std::move(retirement), std::move(events),
                std::move(observations)};
    }
    std::unique_ptr<PluginTextPort> create_text(std::string token) noexcept override {
        if (!Py_IsInitialized() || token.size() != 32 ||
            token.find_first_not_of("0123456789abcdef") != std::string::npos)
            return {};
        return std::unique_ptr<PluginTextPort>(new (std::nothrow) PythonTextPort(std::move(token)));
    }
    bool retire(bool all_joined) noexcept override {
        if (!options_)
            return all_joined;
        if (!all_joined || !cleanup_ok_)
            return false;
        if (!saved_)
            return true;
        if (owner_ != std::this_thread::get_id())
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
    return std::unique_ptr<LanguagePortFactory>(new (std::nothrow)
                                                    PythonLanguagePorts(std::move(options)));
}
}
