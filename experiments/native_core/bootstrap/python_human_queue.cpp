#include "python_human_queue.hpp"
#include "portal/backends/python_api.h"
#include <limits>
#include <cstdio>
#include <set>
#include <atomic>
#define PORTAL_IMPORT_DEF "human_queue_import.def"
#include "portal/portal.h"
#include "portal/backends/python.h"

namespace b = pal::native_v1::bootstrap;
namespace c = pal::native_v1::channel;
namespace h = pal::native_v1::history;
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
        else if constexpr(std::is_same_v<T, c::Completed>)
          return Py_BuildValue("(sss)", "complete", value.kind == c::CompletionKind::generation ? "generation" : "control",
                               value.reason == c::FinishReason::stop ? "stop" : "interrupted");
        else if constexpr(std::is_same_v<T, c::PresentationFailure>)
          return Py_BuildValue("(ssN)", "failure", value.kind == c::FailureKind::terminal ? "terminal" : "generation",
                               Backend::converter<std::string>::to(ctx, std::move(value.diagnostic)));
        else return Py_BuildValue("(s)", "message_end");
      },
      std::move(frame));
}
}
template <> struct py_backend::converter<b::QueuedHumanIngress> {
  static optional<b::QueuedHumanIngress> from(context_t& ctx, PyObject* row) {
    if(row == Py_None) return b::QueuedHumanIngress{b::QueueRead::empty};
    if(!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 4) return {};
    auto actor = string_value(ctx, PyTuple_GET_ITEM(row, 0));
    auto request = string_value(ctx, PyTuple_GET_ITEM(row, 1));
    auto target = string_value(ctx, PyTuple_GET_ITEM(row, 2));
    if(!actor || !request || !target) return {};
    auto body = PyTuple_GET_ITEM(row, 3);
    std::variant<std::string, h::HumanBody> input;
    if(PyUnicode_CheckExact(body)) {
      auto text = string_value(ctx, body);
      if(!text) return {};
      input = std::move(*text);
    } else {
      if(!PyTuple_CheckExact(body) || PyTuple_GET_SIZE(body) > 128) return {};
      h::HumanBody rich;
      for(Py_ssize_t i = 0; i < PyTuple_GET_SIZE(body); ++i) {
        auto* part = PyTuple_GET_ITEM(body, i);
        if(!PyTuple_CheckExact(part) || PyTuple_GET_SIZE(part) != 2) return {};
        auto kind = string_value(ctx, PyTuple_GET_ITEM(part, 0));
        auto value = string_value(ctx, PyTuple_GET_ITEM(part, 1));
        if(!kind || !value) return {};
        if(*kind == "text") rich.parts.emplace_back(h::HumanText{std::move(*value)});
        else return {}; // unsupported part is an explicit conversion refusal
      }
      input = std::move(rich);
    }
    return b::QueuedHumanIngress{b::QueuedHumanInput{std::move(*actor), std::move(*request), std::move(*target), std::move(input)}};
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
template <> struct py_backend::converter<b::QueuedHumanPresentation> {
  static PyObject* to(context_t& ctx, b::QueuedHumanPresentation value) {
    Ref frames(PyTuple_New(static_cast<Py_ssize_t>(value.frames.size())), Backend::ref_policy::owned);
    if(!frames) return nullptr;
    for(std::size_t i = 0; i < value.frames.size(); ++i) {
      auto* frame = frame_value(ctx, std::move(value.frames[i]));
      if(!frame) return nullptr;
      PyTuple_SET_ITEM(frames.get(), static_cast<Py_ssize_t>(i), frame);
    }
    return Py_BuildValue("(KNNNKs)", static_cast<unsigned long long>(value.ticket), Backend::converter<std::string>::to(ctx, std::move(value.request)),
                         Backend::converter<std::string>::to(ctx, std::move(value.reply_target)), frames.release(),
                         static_cast<unsigned long long>(value.extent), value.kind == b::LocalDeliveryKind::terminal ? "terminal" : "preview");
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
  std::string module_, ticket_;
  Backend::context_t open_, input_, submit_, receipt_, close_;
  int fd_ = -1;
  bool attempted_ = false;
  void clear() noexcept {
    open_ = {};
    input_ = {};
    submit_ = {};
    receipt_ = {};
    close_ = {};
  }

public:
  explicit PythonPort(std::string module, std::string ticket) : module_(std::move(module)), ticket_(std::move(ticket)) {}
  ~PythonPort() override {
    if(attempted_) (void)close();
    Gil gil;
    clear();
  }
  bool open(std::string root, channel::ExternalChannelDeclaration value) noexcept override {
    return checked(false, [&] {
      auto module = module_.c_str();
      open_ = portal::import_from<portal::import_symbols::open_queue, Backend::context_t>(module);
      input_ = portal::import_from<portal::import_symbols::take_input, Backend::context_t>(module);
      submit_ = portal::import_from<portal::import_symbols::submit, Backend::context_t>(module);
      receipt_ = portal::import_from<portal::import_symbols::take_receipt, Backend::context_t>(module);
      close_ = portal::import_from<portal::import_symbols::close_queue, Backend::context_t>(module);
      attempted_ = true;
      fd_ = portal::call_open_queue(open_, std::move(root), std::move(value.endpoint), std::move(value.kind), std::move(value.provider),
                                    std::move(value.version), ticket_);
      return fd_ >= 0;
    });
  }
  int wake_fd() noexcept override { return fd_; }
  QueuedHumanIngress take_input() noexcept override {
    return checked(QueuedHumanIngress{QueueRead::failed}, [&] { return portal::call_take_input(input_, ticket_); });
  }
  LocalDeliveryCode submit(QueuedHumanPresentation value) noexcept override {
    auto result = checked(-1, [&] { return portal::call_submit(submit_, ticket_, std::move(value)); });
    return result == 0 ? LocalDeliveryCode::ok : result == 1 ? LocalDeliveryCode::busy : LocalDeliveryCode::io;
  }
  QueuedHumanDelivery take_receipt() noexcept override {
    return checked(QueuedHumanDelivery{QueueRead::failed}, [&] { return portal::call_take_receipt(receipt_, ticket_); });
  }
  bool close() noexcept override {
    if(!attempted_) return true;
    attempted_ = false;
    return checked(false, [&] { return portal::call_close_queue(close_, ticket_) == 0; });
  }
};
// Process-scoped, cold-only incarnation allocation. A subsequent factory in
// the same interpreter cannot reuse a previous physical owner ticket.
std::atomic<std::uint64_t> next_ticket{1};
std::optional<std::string> allocate_ticket() noexcept {
  auto current = next_ticket.load(std::memory_order_relaxed);
  while(current != std::numeric_limits<std::uint64_t>::max()) {
    if(next_ticket.compare_exchange_weak(current, current + 1, std::memory_order_relaxed)) return "physical-" + std::to_string(current);
  }
  return {};
}
class PythonFactory final : public ExternalChannelFactoryPort {
  std::vector<PythonProviderRegistration> registrations_;

public:
  explicit PythonFactory(std::vector<PythonProviderRegistration> value) : registrations_(std::move(value)) {}
  std::unique_ptr<HumanPhysicalTransport> create(uv_loop_s& loop, channel::ExternalChannelDeclaration declaration, std::uint64_t prefix) noexcept override {
    auto found = std::ranges::find_if(registrations_, [&](auto const& value) {
      return value.provider == declaration.provider && value.version == declaration.version &&
             std::ranges::find(value.kinds, declaration.kind) != value.kinds.end();
    });
    if(found == registrations_.end()) return {};
    auto ticket = allocate_ticket();
    if(!ticket) return {};
    auto port = std::unique_ptr<HumanQueuePort>(new(std::nothrow) PythonPort(found->module, std::move(*ticket)));
    return make_queued_human_transport(loop, std::move(declaration), prefix, std::move(port));
  }
};
bool field(std::string_view value) noexcept { return !value.empty() && value.size() <= 4096 && value.find('\0') == value.npos; }
}
LanguageFactory make_python_human_queue_factory(std::vector<PythonProviderRegistration> registrations) noexcept {
  std::set<std::string> kinds, providers;
  ExternalChannelFactory result;
  for(auto& entry : registrations) {
    if(!field(entry.provider) || !field(entry.version) || !field(entry.module) || entry.kinds.empty()) return LanguageRegistryCode::invalid;
    if(!providers.insert(entry.provider).second) return LanguageRegistryCode::conflicting;
    for(auto& kind : entry.kinds) {
      if(!field(kind) || kind == "socket" || kind == "null") return LanguageRegistryCode::invalid;
      if(!kinds.insert(kind).second) return LanguageRegistryCode::conflicting;
      result.kinds.push_back({kind, entry.provider, entry.version});
    }
  }
  if(!registrations.empty()) {
    result.port = std::unique_ptr<ExternalChannelFactoryPort>(new(std::nothrow) PythonFactory(std::move(registrations)));
    if(!result.port) return LanguageRegistryCode::allocation;
  }
  return result;
}
}
