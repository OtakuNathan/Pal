#include "python_human_queue.hpp"
#include "portal/backends/python_api.h"
#include <limits>
#include <array>
#include <cstdio>
#include <thread>
#define PORTAL_IMPORT_DEF "human_queue_import.def"
#include "portal/portal.h"
#include "portal/backends/python.h"
#include "../live/embedding_facet_converters.hpp"

namespace b = pal::native_v1::bootstrap;
namespace c = pal::native_v1::channel;
namespace h = pal::native_v1::history;
namespace review = pal::native_v1::memory::review_coordinator;
namespace portal {
namespace {
using Backend = py_backend;
using Ref = Backend::object_ref;
std::optional<std::string> string_value(Backend::context_t& ctx, PyObject* item) {
  auto result = Backend::converter<std::string>::from(ctx, item);
  if(!result) return {};
  return std::move(*result);
}
std::optional<std::uint64_t> unsigned_value(PyObject* item) {
  if(!PyLong_CheckExact(item)) return {};
  auto number = PyLong_AsUnsignedLongLong(item);
  if(PyErr_Occurred()) {
    PyErr_Clear();
    return {};
  }
  return number;
}
PyObject* frame_value(Backend::context_t& ctx, c::HumanFrame frame) {
  return std::visit(
      [&ctx](auto value) -> PyObject* {
        using T = decltype(value);
        if constexpr(std::is_same_v<T, c::TextDelta>) return Py_BuildValue("(sN)", "text", Backend::converter<std::string>::to(ctx, std::move(value.text)));
        else if constexpr(std::is_same_v<T, c::ControlText>)
          return Py_BuildValue("(sN)", "text", Backend::converter<std::string>::to(ctx, std::move(value.human)));
        else if constexpr(std::is_same_v<T, c::Completed>)
          return Py_BuildValue("(sss)", "complete", value.kind == c::CompletionKind::generation ? "generation" : "control",
                               value.reason == c::FinishReason::stop ? "stop" : "interrupted");
        else if constexpr(std::is_same_v<T, c::PresentationFailure>)
          return Py_BuildValue("(ssN)", "failure", value.kind == c::FailureKind::terminal ? "terminal" : "generation",
                               Backend::converter<std::string>::to(ctx, std::move(value.diagnostic)));
        else if constexpr(std::is_same_v<T, c::InteractiveCard>) {
          auto mode = value.mode == c::InteractionMode::open ? "open" : value.mode == c::InteractionMode::update ? "update" : "resolve";
          return Py_BuildValue("(ssN)", "interaction", mode, Backend::converter<std::string>::to(ctx, std::move(value.projection)));
        } else return Py_BuildValue("(s)", "message_end");
      },
      std::move(frame));
}
}
template <> struct py_backend::converter<b::ReviewEmbeddingConfiguration> {
  static PyObject* to(context_t& ctx, b::ReviewEmbeddingConfiguration value) {
    Ref urls(PyTuple_New(static_cast<Py_ssize_t>(value.remote_urls.size())), Backend::ref_policy::owned);
    if(!urls) return nullptr;
    for(std::size_t i = 0; i < value.remote_urls.size(); ++i) {
      auto* url = Backend::converter<std::string>::to(ctx, std::move(value.remote_urls[i]));
      if(!url) return nullptr;
      PyTuple_SET_ITEM(urls.get(), static_cast<Py_ssize_t>(i), url);
    }
    return Py_BuildValue(
        "(NNNNNNddd)", Backend::converter<std::string>::to(ctx, std::move(value.model)), Backend::converter<std::string>::to(ctx, std::move(value.revision)),
        Backend::converter<std::string>::to(ctx, std::move(value.processing)), Backend::converter<std::string>::to(ctx, std::move(value.keep_alive)),
        Backend::converter<std::string>::to(ctx, std::move(value.local_url)), urls.release(), value.local_timeout, value.remote_timeout, value.cooldown);
  }
};
template <> struct py_backend::converter<b::ReviewBindingProof> {
  static optional<b::ReviewBindingProof> from(context_t& ctx, PyObject* row) {
    if(!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 6) return {};
    auto code = unsigned_value(PyTuple_GET_ITEM(row, 0));
    if(!code || *code > static_cast<unsigned>(b::ReviewBindingCode::unconfirmed) || !PyBool_Check(PyTuple_GET_ITEM(row, 4))) return {};
    auto provider = string_value(ctx, PyTuple_GET_ITEM(row, 1)), generation = string_value(ctx, PyTuple_GET_ITEM(row, 2)),
         repository = string_value(ctx, PyTuple_GET_ITEM(row, 3)), diagnostic = string_value(ctx, PyTuple_GET_ITEM(row, 5));
    if(!provider || !generation || !repository || !diagnostic) return {};
    return b::ReviewBindingProof{static_cast<b::ReviewBindingCode>(*code), std::move(*provider),  std::move(*generation), std::move(*repository),
                                 PyTuple_GET_ITEM(row, 4) == Py_True,      std::move(*diagnostic)};
  }
};
template <> struct py_backend::converter<b::ReviewSourceReceipt> {
  static optional<b::ReviewSourceReceipt> from(context_t& ctx, PyObject* row) {
    if(!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 2) return {};
    auto code = unsigned_value(PyTuple_GET_ITEM(row, 0));
    auto diagnostic = string_value(ctx, PyTuple_GET_ITEM(row, 1));
    if(!code || !diagnostic || (*code != 0 && *code != 2 && *code != 3)) return {};
    return b::ReviewSourceReceipt{static_cast<review::FacetCode>(*code), std::move(*diagnostic)};
  }
};
template <> struct py_backend::converter<review::FacetRequest> {
  static PyObject* to(context_t& ctx, review::FacetRequest value) {
    Ref refs(PyTuple_New(static_cast<Py_ssize_t>(value.refs.size())), Backend::ref_policy::owned);
    if(!refs) return nullptr;
    for(std::size_t i = 0; i < value.refs.size(); ++i) {
      auto* ref = Backend::converter<std::string>::to(ctx, std::move(value.refs[i]));
      if(!ref) return nullptr;
      PyTuple_SET_ITEM(refs.get(), static_cast<Py_ssize_t>(i), ref);
    }
    return Py_BuildValue("(INNNNN)", static_cast<unsigned>(value.kind), Backend::converter<std::string>::to(ctx, std::move(value.provider)),
                         Backend::converter<std::string>::to(ctx, std::move(value.batch)), Backend::converter<std::string>::to(ctx, std::move(value.source)),
                         Backend::converter<std::string>::to(ctx, std::move(value.requests)), refs.release());
  }
};
template <> struct py_backend::converter<review::FacetReply> {
  static optional<review::FacetReply> from(context_t& ctx, PyObject* row) {
    if(!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 6) return {};
    auto code = unsigned_value(PyTuple_GET_ITEM(row, 0));
    if(!code || *code > static_cast<unsigned>(review::FacetCode::unavailable)) return {};
    std::array<std::string, 5> fields;
    for(std::size_t i = 0; i < fields.size(); ++i) {
      auto value = string_value(ctx, PyTuple_GET_ITEM(row, static_cast<Py_ssize_t>(i + 1)));
      if(!value || value->size() > 16 * 1024 * 1024 || value->find('\0') != value->npos) return {};
      fields[i] = std::move(*value);
    }
    return review::FacetReply{
        static_cast<review::FacetCode>(*code), std::move(fields[0]), std::move(fields[1]), std::move(fields[2]), std::move(fields[3]), std::move(fields[4])};
  }
};
namespace refresh = ::pal::native_v1::memory::index_refresh;
template <> struct py_backend::converter<refresh::Request> {
  static PyObject* to(context_t& ctx, refresh::Request value) {
    auto* name = value.provider ? Backend::converter<std::string>::to(ctx, std::move(*value.provider)) : Py_NewRef(Py_None);
    return Py_BuildValue("(NIO)", name, value.limit, value.retry_failed ? Py_True : Py_False);
  }
};
template <> struct py_backend::converter<refresh::Receipt> {
  static optional<refresh::Receipt> from(context_t& ctx, PyObject* row) {
    if(!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 4) return {};
    auto code = unsigned_value(PyTuple_GET_ITEM(row, 0));
    if(!code || *code > static_cast<unsigned>(refresh::Code::unconfirmed)) return {};
    std::array<std::string, 3> fields;
    for(std::size_t i = 0; i < fields.size(); ++i) {
      auto value = string_value(ctx, PyTuple_GET_ITEM(row, static_cast<Py_ssize_t>(i + 1)));
      if(!value || value->size() > 16 * 1024 * 1024 || value->find('\0') != value->npos) return {};
      fields[i] = std::move(*value);
    }
    return refresh::Receipt{static_cast<refresh::Code>(*code), std::move(fields[0]), std::move(fields[1]), std::move(fields[2])};
  }
};
namespace gf = ::pal::native_v1::memory::swap_facet;
template <> struct py_backend::converter<gf::Request> {
  static PyObject* to(context_t& ctx, gf::Request value) {
    return Py_BuildValue("(INN)", static_cast<unsigned>(value.kind), Backend::converter<std::string>::to(ctx, std::move(value.candidate)),
                         Backend::converter<std::string>::to(ctx, std::move(value.payload)));
  }
};
template <> struct py_backend::converter<gf::Reply> {
  static optional<gf::Reply> from(context_t& ctx, PyObject* row) {
    if(!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 6) return {};
    auto code = unsigned_value(PyTuple_GET_ITEM(row, 0));
    if(!code || *code > static_cast<unsigned>(gf::Code::unconfirmed)) return {};
    std::array<std::string, 5> fields;
    for(std::size_t i = 0; i < fields.size(); ++i) {
      auto value = string_value(ctx, PyTuple_GET_ITEM(row, static_cast<Py_ssize_t>(i + 1)));
      if(!value || value->size() > 16 * 1024 * 1024 || value->find('\0') != value->npos) return {};
      fields[i] = std::move(*value);
    }
    return gf::Reply{static_cast<gf::Code>(*code), std::move(fields[0]), std::move(fields[1]),
                     std::move(fields[2]),         std::move(fields[3]), std::move(fields[4])};
  }
};
template <> struct py_backend::converter<c::CommandMenu> {
  static PyObject* to(context_t& ctx, c::CommandMenu menu) {
    auto* result = PyTuple_New(static_cast<Py_ssize_t>(menu.entries.size()));
    if(!result) return nullptr;
    for(std::size_t i = 0; i < menu.entries.size(); ++i) {
      auto& row = menu.entries[i];
      auto* item = Py_BuildValue("(NN)", Backend::converter<std::string>::to(ctx, std::move(row.name)),
                                 Backend::converter<std::string>::to(ctx, std::move(row.description)));
      if(!item) {
        Py_DECREF(result);
        return nullptr;
      }
      PyTuple_SET_ITEM(result, static_cast<Py_ssize_t>(i), item);
    }
    return result;
  }
};
template <> struct py_backend::converter<b::QueueOpenReceipt> {
  static optional<b::QueueOpenReceipt> from(context_t&, PyObject* row) {
    bool interactive = false, sleep_notice = false, model_confirmation = false, cache_notice = false, cache_hot_result = false, reset_confirmation = false,
         model_menu = false, control_panel = false;
    if(PyTuple_CheckExact(row)) {
      auto n = PyTuple_GET_SIZE(row);
      if((n < 2 || n > 9) || !PyBool_Check(PyTuple_GET_ITEM(row, 1))) return {};
      if(n >= 3) {
        if(!PyBool_Check(PyTuple_GET_ITEM(row, 2))) return {};
        sleep_notice = PyTuple_GET_ITEM(row, 2) == Py_True;
      }
      interactive = PyTuple_GET_ITEM(row, 1) == Py_True;
      if(n >= 4) {
        if(!PyBool_Check(PyTuple_GET_ITEM(row, 3))) return {};
        model_confirmation = PyTuple_GET_ITEM(row, 3) == Py_True;
        if(model_confirmation && !interactive) return {};
      }
      if(n >= 5) {
        if(!PyBool_Check(PyTuple_GET_ITEM(row, 4))) return {};
        cache_notice = PyTuple_GET_ITEM(row, 4) == Py_True;
        if(cache_notice && !interactive) return {};
      }
      if(n >= 6) {
        if(!PyBool_Check(PyTuple_GET_ITEM(row, 5))) return {};
        cache_hot_result = PyTuple_GET_ITEM(row, 5) == Py_True;
        if(cache_hot_result && !cache_notice) return {};
      }
      if(n >= 7) {
        if(!PyBool_Check(PyTuple_GET_ITEM(row, 6))) return {};
        reset_confirmation = PyTuple_GET_ITEM(row, 6) == Py_True;
        if(reset_confirmation && !interactive) return {};
      }
      if(n >= 8) {
        if(!PyBool_Check(PyTuple_GET_ITEM(row, 7))) return {};
        model_menu = PyTuple_GET_ITEM(row, 7) == Py_True;
        if(model_menu && !interactive) return {};
      }
      if(n == 9) {
        if(!PyBool_Check(PyTuple_GET_ITEM(row, 8))) return {};
        control_panel = PyTuple_GET_ITEM(row, 8) == Py_True;
        if(control_panel && !interactive) return {};
      }
      row = PyTuple_GET_ITEM(row, 0);
    }
    if(!PyLong_CheckExact(row)) return {};
    auto fd = PyLong_AsLong(row);
    if(PyErr_Occurred() || fd < -1 || fd > std::numeric_limits<int>::max()) {
      PyErr_Clear();
      return {};
    }
    if(fd < 0 && (interactive || sleep_notice || model_confirmation || cache_notice || reset_confirmation || model_menu || control_panel)) return {};
    return b::QueueOpenReceipt{static_cast<int>(fd), interactive,        sleep_notice, model_confirmation, cache_notice,
                               cache_hot_result,     reset_confirmation, model_menu,   control_panel};
  }
};
template <> struct py_backend::converter<b::QueuedHumanIngress> {
  static optional<b::QueuedHumanIngress> from(context_t& ctx, PyObject* row) {
    if(row == Py_None) return b::QueuedHumanIngress{b::QueueRead::empty};
    if(!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 4) return {};
    auto actor = string_value(ctx, PyTuple_GET_ITEM(row, 0));
    auto request = string_value(ctx, PyTuple_GET_ITEM(row, 1));
    auto route_token = unsigned_value(PyTuple_GET_ITEM(row, 2));
    if(!actor || !request || !route_token || !*route_token) return {};
    auto body = PyTuple_GET_ITEM(row, 3);
    if(PyTuple_CheckExact(body) && PyTuple_GET_SIZE(body) == 4 && PyUnicode_CheckExact(PyTuple_GET_ITEM(body, 0))) {
      auto tag = string_value(ctx, PyTuple_GET_ITEM(body, 0));
      auto id = string_value(ctx, PyTuple_GET_ITEM(body, 1)), token = string_value(ctx, PyTuple_GET_ITEM(body, 2));
      if(!tag ||
         (*tag != "interaction" && *tag != "model_confirmation" && *tag != "cache_notice" && *tag != "reset_confirmation" && *tag != "model_menu" &&
          *tag != "control_panel") ||
         !id || !token)
        return {};
      auto kind = *tag == "control_panel"        ? b::HumanInteractionKind::control_panel
                  : *tag == "model_menu"         ? b::HumanInteractionKind::model_menu
                  : *tag == "reset_confirmation" ? b::HumanInteractionKind::reset_confirmation
                  : *tag == "model_confirmation" ? b::HumanInteractionKind::model_confirmation
                  : *tag == "cache_notice"       ? b::HumanInteractionKind::cache_notice
                                                 : b::HumanInteractionKind::memory_review;
      std::optional<std::string> value;
      if(auto* field = PyTuple_GET_ITEM(body, 3); field != Py_None) {
        value = string_value(ctx, field);
        if(!value) return {};
      }
      if(kind != b::HumanInteractionKind::memory_review && value) return {};
      return b::QueuedHumanIngress{b::QueuedHumanInput{std::move(*actor), std::move(*request), *route_token, std::string{},
                                                       b::HumanInteractionSelection{std::move(*id), std::move(*token), std::move(value), kind}}};
    }
    std::variant<std::string, h::HumanBody> input;
    if(PyUnicode_CheckExact(body)) {
      auto text = string_value(ctx, body);
      if(!text) return {};
      input = std::move(*text);
    } else {
      if(!PyTuple_CheckExact(body) || PyTuple_GET_SIZE(body) > static_cast<Py_ssize_t>(h::human_part_limit)) return {};
      h::HumanBody rich;
      rich.parts.reserve(PyTuple_GET_SIZE(body));
      for(Py_ssize_t i = 0; i < PyTuple_GET_SIZE(body); ++i) {
        auto* part = PyTuple_GET_ITEM(body, i);
        if(!PyTuple_CheckExact(part) || PyTuple_GET_SIZE(part) < 2) return {};
        auto kind = string_value(ctx, PyTuple_GET_ITEM(part, 0));
        auto value = string_value(ctx, PyTuple_GET_ITEM(part, 1));
        if(!kind || !value) return {};
        if(*kind == "text" && PyTuple_GET_SIZE(part) == 2) rich.parts.emplace_back(h::HumanText{std::move(*value)});
        else if(*kind == "image" && PyTuple_GET_SIZE(part) == 3) {
          auto media = string_value(ctx, PyTuple_GET_ITEM(part, 2));
          if(!media) return {};
          // Only the normalized detached value crosses this ABI. The
          // existing HumanBody owner checks framing before L1 publication.
          rich.parts.emplace_back(h::HumanInlineImage{std::move(*value), std::move(*media)});
        } else return {}; // no raw attachment/path/URL operation
      }
      input = std::move(rich);
    }
    return b::QueuedHumanIngress{b::QueuedHumanInput{std::move(*actor), std::move(*request), *route_token, std::move(input)}};
  }
};
template <> struct py_backend::converter<b::QueuedHumanDelivery> {
  static optional<b::QueuedHumanDelivery> from(context_t&, PyObject* row) {
    if(row == Py_None) return b::QueuedHumanDelivery{b::QueueRead::empty};
    if(!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 3) return {};
    auto ticket = unsigned_value(PyTuple_GET_ITEM(row, 0));
    auto code = unsigned_value(PyTuple_GET_ITEM(row, 1));
    auto written = unsigned_value(PyTuple_GET_ITEM(row, 2));
    if(!ticket || !code || !written || *code > 1 || *written > std::numeric_limits<std::size_t>::max()) return {};
    return b::QueuedHumanDelivery{
        b::QueuedHumanReceipt{*ticket, *code == 0 ? b::LocalDeliveryCode::ok : b::LocalDeliveryCode::io, static_cast<std::size_t>(*written)}};
  }
};
template <> struct py_backend::converter<b::QueuedSleepNotice> {
  static PyObject* to(context_t& ctx, b::QueuedSleepNotice value) {
    return Py_BuildValue("(KNN)", static_cast<unsigned long long>(value.ticket), Backend::converter<std::string>::to(ctx, std::move(value.request)),
                         Backend::converter<std::string>::to(ctx, std::move(value.reply_target)));
  }
};
template <> struct py_backend::converter<b::QueuedCacheNotice> {
  static PyObject* to(context_t& ctx, b::QueuedCacheNotice value) {
    auto projection = std::visit(
        [&ctx](auto item) -> PyObject* {
          using T = decltype(item);
          if constexpr(std::is_same_v<T, b::CacheNoticeCard>) {
            return Py_BuildValue("(sNNNNKKs)", "show", Backend::converter<std::string>::to(ctx, std::move(item.identity)),
                                 Backend::converter<std::string>::to(ctx, std::move(item.compact)),
                                 Backend::converter<std::string>::to(ctx, std::move(item.dismiss)),
                                 Backend::converter<std::string>::to(ctx, std::move(item.disable)), static_cast<unsigned long long>(item.context_tokens),
                                 static_cast<unsigned long long>(item.remaining_seconds), b::cache_notice_reason(item.fallback).data());
          } else if constexpr(std::is_same_v<T, b::CacheHotResult>) {
            auto* proposal = item.proposal ? Backend::converter<std::string>::to(ctx, std::move(*item.proposal)) : Py_NewRef(Py_None);
            if(!proposal) return nullptr;
            return Py_BuildValue("(sNsNO)", "result", Backend::converter<std::string>::to(ctx, std::move(item.identity)),
                                 b::cache_hot_outcome(item.outcome).data(), proposal, item.proposal_unconfirmed ? Py_True : Py_False);
          } else return Py_BuildValue("(sN)", "withdraw", Backend::converter<std::string>::to(ctx, std::move(item.identity)));
        },
        std::move(value.projection));
    if(!projection) return nullptr;
    return Py_BuildValue("(KNNN)", static_cast<unsigned long long>(value.ticket), Backend::converter<std::string>::to(ctx, std::move(value.request)),
                         Backend::converter<std::string>::to(ctx, std::move(value.reply_target)), projection);
  }
};
template <> struct py_backend::converter<b::QueueRouteKey> {
  static PyObject* to(context_t& ctx, b::QueueRouteKey value) {
    if(value.remember)
      return Py_BuildValue("(NKO)", Backend::converter<std::string>::to(ctx, std::move(value.request)), static_cast<unsigned long long>(value.token), Py_True);
    return Py_BuildValue("(NK)", Backend::converter<std::string>::to(ctx, std::move(value.request)), static_cast<unsigned long long>(value.token));
  }
};
template <> struct py_backend::converter<b::QueueRouteSnapshot> {
  static optional<b::QueueRouteSnapshot> from(context_t& ctx, PyObject* value) {
    if(value == Py_None) return b::QueueRouteSnapshot{};
    if(!PyUnicode_CheckExact(value)) return {};
    auto target = string_value(ctx, value);
    if(!target || target->empty() || target->size() > 64 * 1024 || target->find('\0') != target->npos) return {};
    return b::QueueRouteSnapshot{std::move(*target)};
  }
};
template <> struct py_backend::converter<b::QueuedHumanPresentation> {
  static PyObject* to(context_t& ctx, b::QueuedHumanPresentation value) {
    Ref frames(PyTuple_New(static_cast<Py_ssize_t>(value.frames.size())), Backend::ref_policy::owned);
    if(!frames) return nullptr;
    for(std::size_t i = 0; i < value.frames.size(); ++i) {
      auto* frame = frame_value(ctx, std::move(value.frames[i]));
      if(!frame) return nullptr;
      PyTuple_SET_ITEM(frames.get(), static_cast<Py_ssize_t>(i), frame);
    }
    return Py_BuildValue("(KNKNKs)", static_cast<unsigned long long>(value.ticket), Backend::converter<std::string>::to(ctx, std::move(value.request)),
                         static_cast<unsigned long long>(value.route_token), frames.release(), static_cast<unsigned long long>(value.extent),
                         value.kind == b::LocalDeliveryKind::terminal ? "terminal" : "preview");
  }
};
}
namespace pal::native_v1::bootstrap {
namespace {
using Backend = portal::py_backend;
class Gil {
  PyGILState_STATE state_ = PyGILState_Ensure();

public:
  ~Gil() { PyGILState_Release(state_); }
};
// Portal's Python backend uses exceptions. Translate them at this single
// third-party edge; no Python exception or object crosses the native graph.
template <class T, class Operation> T checked(T failure, Operation operation) noexcept {
  Gil gil;
  try {
    return operation();
  } catch(Backend::python_error const& e) {
    e.restore();
    PyErr_Clear();
  } catch(...) { PyErr_Clear(); }
  std::fputs("Native physical queue: Portal language operation refused\n", stderr);
  return failure;
}
class PythonPort final : public HumanQueuePort {
  channel::CommandMenu menu_;
  std::string module_, ticket_;
  Backend::context_t open_, input_, snapshot_, submit_, notice_, cache_, receipt_, close_;
  int fd_ = -1;
  bool attempted_ = false, contexts_live_ = false, interactive_ = false, sleep_notice_ = false, model_confirmation_ = false, cache_notice_ = false,
       cache_hot_result_ = false, reset_confirmation_ = false, model_menu_ = false, control_panel_ = false;
  void clear() noexcept {
    open_ = {};
    input_ = {};
    snapshot_ = {};
    submit_ = {};
    notice_ = {};
    cache_ = {};
    receipt_ = {};
    close_ = {};
    contexts_live_ = false;
  }

public:
  explicit PythonPort(std::string module, std::string ticket, channel::CommandMenu menu)
      : menu_(std::move(menu)), module_(std::move(module)), ticket_(std::move(ticket)) {}
  ~PythonPort() override {
    if(attempted_ || contexts_live_) (void)close();
  }
  bool open(std::string root, channel::ExternalChannelDeclaration value) noexcept override {
    return checked(false, [&] {
      contexts_live_ = true;
      auto module = module_.c_str();
      open_ = portal::import_from<portal::import_symbols::open_queue, Backend::context_t>(module);
      input_ = portal::import_from<portal::import_symbols::take_input, Backend::context_t>(module);
      snapshot_ = portal::import_from<portal::import_symbols::route_snapshot, Backend::context_t>(module);
      submit_ = portal::import_from<portal::import_symbols::submit, Backend::context_t>(module);
      receipt_ = portal::import_from<portal::import_symbols::take_receipt, Backend::context_t>(module);
      close_ = portal::import_from<portal::import_symbols::close_queue, Backend::context_t>(module);
      attempted_ = true;
      auto receipt = portal::call_open_queue(open_, std::move(root), std::move(value.endpoint), std::move(value.kind), std::move(value.provider),
                                             std::move(value.version), ticket_, std::move(menu_));
      fd_ = receipt.fd;
      interactive_ = receipt.interactive;
      sleep_notice_ = receipt.sleep_notice;
      model_confirmation_ = receipt.model_confirmation;
      cache_notice_ = receipt.cache_notice;
      cache_hot_result_ = receipt.cache_hot_result;
      reset_confirmation_ = receipt.reset_confirmation;
      model_menu_ = receipt.model_menu;
      control_panel_ = receipt.control_panel;
      if(cache_notice_) cache_ = portal::import_from<portal::import_symbols::submit_cache_notice, Backend::context_t>(module);
      if(sleep_notice_) notice_ = portal::import_from<portal::import_symbols::submit_sleep_notice, Backend::context_t>(module);
      return fd_ >= 0;
    });
  }
  bool interaction_capable() const noexcept override { return interactive_; }
  bool model_confirmation_capable() const noexcept override { return model_confirmation_; }
  bool reset_confirmation_capable() const noexcept override { return reset_confirmation_; }
  bool model_menu_capable() const noexcept override { return model_menu_; }
  bool control_panel_capable() const noexcept override { return control_panel_; }
  bool sleep_notice_capable() const noexcept override { return sleep_notice_; }
  bool cache_notice_capable() const noexcept override { return cache_notice_; }
  bool cache_hot_result_capable() const noexcept override { return cache_hot_result_; }
  LocalDeliveryCode submit_cache_notice(QueuedCacheNotice value) noexcept override {
    if(!cache_notice_) return LocalDeliveryCode::wrong_route;
    auto result = checked(-2, [&] { return portal::call_submit_cache_notice(cache_, ticket_, std::move(value)); });
    return result == 0 ? LocalDeliveryCode::ok : result == 1 ? LocalDeliveryCode::busy : result == -1 ? LocalDeliveryCode::wrong_route : LocalDeliveryCode::io;
  }
  LocalDeliveryCode submit_sleep_notice(QueuedSleepNotice value) noexcept override {
    if(!sleep_notice_) return LocalDeliveryCode::wrong_route;
    auto result = checked(-1, [&] { return portal::call_submit_sleep_notice(notice_, ticket_, std::move(value)); });
    return result == 0 ? LocalDeliveryCode::ok : result == 1 ? LocalDeliveryCode::busy : LocalDeliveryCode::io;
  }
  int wake_fd() noexcept override { return fd_; }
  QueuedHumanIngress take_input() noexcept override {
    return checked(QueuedHumanIngress{QueueRead::failed}, [&] { return portal::call_take_input(input_, ticket_); });
  }
  QueueRouteSnapshot route_snapshot(QueueRouteKey key) noexcept override {
    return checked(QueueRouteSnapshot{}, [&] { return portal::call_route_snapshot(snapshot_, ticket_, std::move(key)); });
  }
  LocalDeliveryCode submit(QueuedHumanPresentation value) noexcept override {
    auto result = checked(-1, [&] { return portal::call_submit(submit_, ticket_, std::move(value)); });
    return result == 0 ? LocalDeliveryCode::ok : result == 1 ? LocalDeliveryCode::busy : LocalDeliveryCode::io;
  }
  QueuedHumanDelivery take_receipt() noexcept override {
    return checked(QueuedHumanDelivery{QueueRead::failed}, [&] { return portal::call_take_receipt(receipt_, ticket_); });
  }
  bool close() noexcept override {
    interactive_ = false;
    sleep_notice_ = false;
    model_confirmation_ = false;
    cache_notice_ = false;
    cache_hot_result_ = false;
    reset_confirmation_ = false;
    model_menu_ = false;
    control_panel_ = false;
    bool clean = true;
    if(attempted_) {
      attempted_ = false;
      clean = checked(false, [&] { return portal::call_close_queue(close_, ticket_) == 0; });
    }
    if(contexts_live_) {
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
  PythonReviewBinding(std::string module, ReviewProviderSelection selection) : module_(std::move(module)), selection_(std::move(selection)) {}
  ReviewBindingProof invoke() noexcept override {
    return checked(ReviewBindingProof{ReviewBindingCode::unconfirmed, {}, {}, {}, false, "Physical Memory binding observation unavailable"}, [&] {
      auto module = module_.c_str();
      auto port = portal::import_from<portal::import_symbols::review_binding_facet, Backend::context_t>(module);
      return portal::call_review_binding_facet(port, selection_.root, selection_.provider, selection_.generation);
    });
  }
};
class PythonReviewSource final : public ReviewSourceOperation {
  std::string root_;

public:
  explicit PythonReviewSource(std::string root) : root_(std::move(root)) {}
  ReviewSourceReceipt invoke(std::string source) noexcept override {
    return checked(ReviewSourceReceipt{review::FacetCode::unavailable, "Memory proposal producer verification unavailable."}, [&] {
      auto port = portal::import_from<portal::import_symbols::review_source_facet, Backend::context_t>("pal.bunshin.native_memory_source_facade");
      return portal::call_review_source_facet(port, root_, std::move(source));
    });
  }
};
class PythonReviewOperation final : public ReviewProviderOperation {
  std::string module_;
  ReviewProviderSelection selection_;

public:
  PythonReviewOperation(std::string module, ReviewProviderSelection selection) : module_(std::move(module)), selection_(std::move(selection)) {}
  review::FacetReply invoke(review::FacetRequest request) noexcept override {
    review::FacetReply unavailable{review::FacetCode::unavailable, {}, {}, {}, {}, "Memory review provider operation unavailable or unconfirmed."};
    if(request.provider != selection_.provider) return unavailable;
    return checked(std::move(unavailable), [&] {
      auto module = module_.c_str();
      auto port = portal::import_from<portal::import_symbols::review_facet, Backend::context_t>(module);
      return portal::call_review_facet(port, selection_.root, selection_.generation, std::move(request), selection_.embedding);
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
  memory::index_refresh::Binding binding() const noexcept override { return {selection_.root, selection_.provider, selection_.generation}; }
  memory::index_refresh::Receipt invoke(memory::index_refresh::Request request) noexcept override {
    using memory::index_refresh::Receipt;
    if(request.provider && *request.provider != selection_.provider) return {memory::index_refresh::Code::refused, {}, {}, "Unknown memory provider"};
    request.provider = selection_.provider;
    return checked(Receipt{memory::index_refresh::Code::unconfirmed, {}, {}, "Memory index refresh outcome unavailable or unconfirmed."}, [&] {
      auto module = module_.c_str();
      if(swap_) {
        auto port = portal::import_from<portal::import_symbols::swap_index_facet, Backend::context_t>(module);
        return portal::call_swap_index_facet(port, selection_.root, selection_.generation, std::move(request), selection_.embedding);
      }
      auto port = portal::import_from<portal::import_symbols::refresh_facet, Backend::context_t>(module);
      return portal::call_refresh_facet(port, selection_.root, selection_.generation, std::move(request), selection_.embedding);
    });
  }
};
class PythonSwapGeneration final : public memory::swap_facet::Operation {
  std::string module_;
  ReviewProviderSelection selection_;
  memory::swap_facet::Source source_;

public:
  PythonSwapGeneration(std::string module, ReviewProviderSelection selection, memory::swap_facet::Source source)
      : module_(std::move(module)), selection_(std::move(selection)), source_(std::move(source)) {}
  memory::swap_facet::Binding binding() const noexcept override { return {source_, selection_.provider}; }
  memory::swap_facet::Reply invoke(memory::swap_facet::Request request) noexcept override {
    return checked(memory::swap_facet::Reply{memory::swap_facet::Code::unconfirmed, {}, {}, {}, {}, "Memory provider generation effect unconfirmed."}, [&] {
      auto name = module_.c_str();
      auto port = portal::import_from<portal::import_symbols::swap_generation_facet, Backend::context_t>(name);
      return portal::call_swap_generation_facet(port, source_.root, selection_.provider, source_.provider, source_.generation, std::move(request),
                                                selection_.embedding);
    });
  }
};
class PythonReviewFactory final : public ReviewProviderFactory {
  std::string module_;
  ReviewProviderSelection selection_;
  const bool refresh_;

public:
  PythonReviewFactory(std::string module, ReviewProviderSelection selection, bool refresh)
      : module_(std::move(module)), selection_(std::move(selection)), refresh_(refresh) {}
  std::unique_ptr<ReviewBindingOperation> make_binding() noexcept override {
    return std::unique_ptr<ReviewBindingOperation>(new(std::nothrow) PythonReviewBinding(module_, selection_));
  }
  std::unique_ptr<ReviewProviderOperation> make() noexcept override {
    if(selection_.generation.empty()) return {};
    return std::unique_ptr<ReviewProviderOperation>(new(std::nothrow) PythonReviewOperation(module_, selection_));
  }
  std::unique_ptr<memory::index_refresh::Operation> make_refresh() noexcept override {
    if(!refresh_ || selection_.generation.empty()) return {};
    return std::unique_ptr<memory::index_refresh::Operation>(new(std::nothrow) PythonRefreshOperation(module_, selection_));
  }
  std::unique_ptr<memory::swap_facet::Operation> make_swap_generation(memory::swap_facet::Source source) noexcept override {
    if(!refresh_ || source.root != selection_.root || source.provider.empty() || source.generation.empty() ||
       (!selection_.generation.empty() && (source.provider != selection_.provider || source.generation != selection_.generation)))
      return {};
    if(!checked(false, [&] {
         auto name = module_.c_str();
         auto port = portal::import_from<portal::import_symbols::swap_generation_facet, Backend::context_t>(name);
         auto index = portal::import_from<portal::import_symbols::swap_index_facet, Backend::context_t>(name);
         return true;
       }))
      return {};
    return std::unique_ptr<memory::swap_facet::Operation>(new(std::nothrow) PythonSwapGeneration(module_, selection_, std::move(source)));
  }
  std::unique_ptr<memory::index_refresh::Operation> make_swap_index() noexcept override {
    if(!refresh_ || selection_.generation.empty()) return {};
    if(!checked(false, [&] {
         auto module = module_.c_str();
         auto port = portal::import_from<portal::import_symbols::swap_index_facet, Backend::context_t>(module);
         return true;
       }))
      return {};
    return std::unique_ptr<memory::index_refresh::Operation>(new(std::nothrow) PythonRefreshOperation(module_, selection_, true));
  }
};
namespace embedding = memory::embedding_resume;
constexpr char embedding_module[] = "pal.plugins.l3.embedding_migration_facet";
class PythonEmbeddingFacet final : public embedding::Facet {
  const std::string root_;

public:
  explicit PythonEmbeddingFacet(std::string root) : root_(std::move(root)) {}
  embedding::Reply invoke(embedding::Request request) noexcept override {
    return checked(embedding::Reply{false, "Embedding provider facet receipt unavailable"}, [&] {
      const char* module = embedding_module;
      auto port = portal::import_from<portal::import_symbols::invoke_embedding_facet, Backend::context_t>(module);
      return portal::call_invoke_embedding_facet(port, root_, std::move(request));
    });
  }
};
class PythonEmbeddingRetirement final : public EmbeddingRetirement {
  const std::string root_;

public:
  explicit PythonEmbeddingRetirement(std::string root) : root_(std::move(root)) {}
  bool close() noexcept override {
    return checked(false, [&] {
      const char* module = embedding_module;
      auto port = portal::import_from<portal::import_symbols::close_embedding_facet, Backend::context_t>(module);
      return portal::call_close_embedding_facet(port, root_) == 0;
    });
  }
};
// Lazy image-owned interpreter. The native physical owner lane invokes
// both creation and retirement. The injected test host may instead borrow
// its explicitly initialized interpreter.
class PythonLanguagePorts final : public LanguagePortFactory {
  std::optional<LanguageRuntimeOptions> options_;
  PyThreadState* saved_ = nullptr; // CPython ABI token, restored exactly once
  std::thread::id owner_;
  bool attempted_ = false, cleanup_ok_ = true;
  bool initialize() noexcept {
    if(!options_) return Py_IsInitialized();
    if(saved_) return owner_ == std::this_thread::get_id();
    if(attempted_ || Py_IsInitialized()) return false;
    attempted_ = true;
    owner_ = std::this_thread::get_id();
    PyConfig config;
    PyConfig_InitPythonConfig(&config);
    config.use_environment = 0;
    config.safe_path = 1;
    config.install_signal_handlers = 0;
    config.write_bytecode = 0;
    auto status = PyConfig_SetBytesString(&config, &config.program_name, options_->python_executable.c_str());
    if(!PyStatus_Exception(status)) status = Py_InitializeFromConfig(&config);
    PyConfig_Clear(&config);
    if(PyStatus_Exception(status)) {
      std::fputs("Native physical language: interpreter initialization refused\n", stderr);
      cleanup_ok_ = false;
      return false;
    }
    auto* paths = PySys_GetObject("path"); // local borrowed CPython ABI value
    bool valid = paths && PyList_Check(paths);
    for(auto it = options_->search_paths.rbegin(); valid && it != options_->search_paths.rend(); ++it) {
      Backend::object_ref value(PyUnicode_DecodeFSDefault(it->c_str()), Backend::ref_policy::owned);
      valid = value && PyList_Insert(paths, 0, value.get()) == 0;
    }
    if(!valid) {
      PyErr_Clear();
      cleanup_ok_ = Py_FinalizeEx() == 0;
      std::fputs("Native physical language: explicit import roots refused\n", stderr);
      return false;
    }
    saved_ = PyEval_SaveThread();
    return true;
  }

public:
  explicit PythonLanguagePorts(std::optional<LanguageRuntimeOptions> options) : options_(std::move(options)) {}
  std::unique_ptr<HumanQueuePort> create(std::string module, std::string ticket, channel::CommandMenu menu) noexcept override {
    if(!initialize()) return {};
    return std::unique_ptr<HumanQueuePort>(new(std::nothrow) PythonPort(std::move(module), std::move(ticket), std::move(menu)));
  }
  std::unique_ptr<ReviewProviderFactory> create_review(std::string module, ReviewProviderSelection selection, bool index_refresh) noexcept override {
    if(!initialize()) return {};
    if(!checked(false, [&] {
         auto name = module.c_str();
         auto port = portal::import_from<portal::import_symbols::review_facet, Backend::context_t>(name);
         auto binding = portal::import_from<portal::import_symbols::review_binding_facet, Backend::context_t>(name);
         if(index_refresh) { auto refresh = portal::import_from<portal::import_symbols::refresh_facet, Backend::context_t>(name); }
         return true;
       }))
      return {};
    return std::unique_ptr<ReviewProviderFactory>(new(std::nothrow) PythonReviewFactory(std::move(module), std::move(selection), index_refresh));
  }
  std::unique_ptr<ReviewSourceOperation> create_bunshin_review_source(std::string root) noexcept override {
    if(!initialize()) return {};
    return std::unique_ptr<ReviewSourceOperation>(new(std::nothrow) PythonReviewSource(std::move(root)));
  }
  EmbeddingScope create_embedding(std::string root) noexcept override {
    if(!initialize()) return {};
    auto facet = std::unique_ptr<embedding::Facet>(new(std::nothrow) PythonEmbeddingFacet(root));
    auto retirement = std::unique_ptr<EmbeddingRetirement>(new(std::nothrow) PythonEmbeddingRetirement(root));
    if(!facet || !retirement) return {};
    bool opened = checked(false, [&] {
      const char* module = embedding_module;
      auto open = portal::import_from<portal::import_symbols::open_embedding_facet, Backend::context_t>(module);
      auto invoke = portal::import_from<portal::import_symbols::invoke_embedding_facet, Backend::context_t>(module);
      auto close = portal::import_from<portal::import_symbols::close_embedding_facet, Backend::context_t>(module);
      return portal::call_open_embedding_facet(open, std::move(root)) == 0;
    });
    if(!opened) {
      // An unconfirmed opening is not proof that this owner acquired a
      // root registration. Do not close a possibly older registration.
      cleanup_ok_ = false;
      return {};
    }
    return {std::move(facet), std::move(retirement)};
  }
  bool retire(bool all_joined) noexcept override {
    if(!options_) return all_joined;
    if(!all_joined || !cleanup_ok_) return false;
    if(!saved_) return true;
    if(owner_ != std::this_thread::get_id()) return false;
    PyEval_RestoreThread(std::exchange(saved_, nullptr));
    cleanup_ok_ = Py_FinalizeEx() == 0;
    return cleanup_ok_;
  }
  // An unresolved physical receipt forbids finalization. The host retains
  // the loaded image through process exit instead of unloading live code.
  ~PythonLanguagePorts() override = default;
};
}
std::unique_ptr<LanguagePortFactory> make_python_language_ports(std::optional<LanguageRuntimeOptions> options) noexcept {
  return std::unique_ptr<LanguagePortFactory>(new(std::nothrow) PythonLanguagePorts(std::move(options)));
}
}
