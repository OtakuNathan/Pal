#pragma once
#include "pal_native/model_registry.hpp"
#include "../execution/owner_cell.hpp"
#include <portal/extensions/flux_foundry/async.h>
#if __has_include(<flux_foundry/executor/uv_executor.h>)
#include <flux_foundry/executor/uv_executor.h>
#else
#include <executor/uv_executor.h>
#endif
#include <uv.h>
#include <atomic>
#include <limits>
#include <map>
#include <semaphore>
#include <set>
#define SM_DEF "host_stream_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model {
struct HostNumber {
  std::uint64_t value = 0;
};
struct HostOpened {
  HostNumber id;
  std::uint64_t wire_bytes = 0;
};
struct MountInput {
  std::string image, endpoint_id, model_id, base_url, shape, scope, options, ca;
  std::vector<http::Header> headers;
  bool direct = false;
  bool operator==(MountInput const&) const = default;
};
struct EndpointIds {
  std::vector<std::string> values;
};
struct MountReply {
  RegistryStatus status{};
  http::PoolInitStatus pool{};
};
using HostGenerateResult = std::variant<HostOpened, Failure, MountReply>;
struct HostRequest {
  std::string endpoint, request;
  std::uint32_t timeout_ms = 0;
};
struct HostGenerate {
  HostRequest input;
  std::string response_id;
  bool stream = false;
  std::string expected_wire{};
  std::optional<MountInput> mount{};
};
struct HostCompact {
  HostRequest input;
  std::uint64_t target = 0;
};
enum class HostInitCode { ok, thread, loop, executor };
struct HostInit {
  HostInitCode code = HostInitCode::thread;
  int system = 0;
  explicit operator bool() const noexcept { return code == HostInitCode::ok; }
};
inline Failure host_failure(FailureKind kind, Extent extent = Extent::not_submitted, std::string diagnostic = {}) {
  return {kind, extent, std::move(diagnostic), {}, nullptr, {}};
}
inline Failure portal_failure(portal::async_error error, Extent extent) {
  auto kind =
      error.code == std::errc::operation_canceled || error.code == std::errc::no_such_file_or_directory ? FailureKind::closed : FailureKind::unavailable;
  return host_failure(kind, extent, "native model invocation refused");
}
inline Failure request_failure(ir::Error error) {
  auto result = host_failure(FailureKind::invalid_request, Extent::not_submitted, std::string(error.diagnostic));
  result.ir_error = error.kind;
  return result;
}
inline std::variant<ir::RequestRef, Failure> decode_host_request(std::string value) {
  auto parsed = ir::parse_json(value);
  if(auto* error = std::get_if<ir::Error>(&parsed)) return request_failure(*error);
  auto decoded = ir::decode_request(std::move(std::get<ir::Json>(parsed)));
  if(auto* error = std::get_if<ir::Error>(&decoded)) return request_failure(*error);
  return std::move(std::get<ir::RequestRef>(decoded));
}
[[noreturn]] inline void host_invariant(char const* message) noexcept {
  std::fputs(message, stderr);
  std::fputc('\n', stderr);
  std::terminate();
}
struct HostStreamMachine final : jacquard::ModelHostStreamPhase::Machine<HostStreamMachine> {
  struct Rules {
    template <State F, Event E, State T> constexpr bool operator()(trans_t<F, E, T>, HostStreamMachine&) const noexcept { return true; }
  };
  using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(HostStreamMachine::validate_rulebook());
struct HostStreamAccess {
  BoundService service;
  StreamId lower;
};
class HostStreams {
  struct Entry {
    BoundService service;
    HostStreamMachine phase;
    StreamId lower{0};
  };
  std::map<std::uint64_t, Entry> entries_;
  std::uint64_t next_ = 1;
  std::size_t capacity_;

public:
  explicit HostStreams(std::size_t capacity) : capacity_(capacity) {}
  std::optional<HostNumber> prepare(BoundService service) {
    if(!service || !next_ || entries_.size() >= capacity_) return {};
    auto number = next_++;
    auto [where, inserted] = entries_.try_emplace(number);
    if(!inserted) host_invariant("native model stream identity reused");
    where->second.service = std::move(service);
    return HostNumber{number};
  }
  void publish(HostNumber number, StreamId lower) noexcept {
    auto found = entries_.find(number.value);
    if(found == entries_.end() || !lower.value || !found->second.phase.dispatch<HostStreamMachine::Event::Publish>())
      host_invariant("native model stream publication invariant");
    found->second.lower = lower;
  }
  void refuse(HostNumber number) noexcept {
    auto found = entries_.find(number.value);
    if(found == entries_.end() || !found->second.phase.dispatch<HostStreamMachine::Event::Refuse>()) host_invariant("native model stream refusal invariant");
    entries_.erase(found);
  }
  std::optional<HostStreamAccess> lookup(HostNumber number) const {
    auto found = entries_.find(number.value);
    if(found == entries_.end() || found->second.phase.state() != HostStreamMachine::State::Open) return {};
    return HostStreamAccess{found->second.service, found->second.lower};
  }
  std::optional<HostStreamAccess> begin_close(HostNumber number) {
    auto found = entries_.find(number.value);
    if(found == entries_.end() || !found->second.phase.dispatch<HostStreamMachine::Event::BeginClose>()) return {};
    return HostStreamAccess{found->second.service, found->second.lower};
  }
  void close_failed(HostNumber number) noexcept {
    auto found = entries_.find(number.value);
    if(found == entries_.end() || !found->second.phase.dispatch<HostStreamMachine::Event::CloseFailed>())
      host_invariant("native model stream close failure invariant");
  }
  void join(HostNumber number) noexcept {
    auto found = entries_.find(number.value);
    if(found == entries_.end() || !found->second.phase.dispatch<HostStreamMachine::Event::Join>()) host_invariant("native model stream join invariant");
    entries_.erase(found);
  }
  std::vector<HostNumber> open_ids() const {
    std::vector<HostNumber> ids;
    ids.reserve(entries_.size());
    for(auto const& [id, entry] : entries_)
      if(entry.phase.state() == HostStreamMachine::State::Open) ids.push_back({id});
    return ids;
  }
  bool empty() const noexcept { return entries_.empty(); }
};
class HostHttp final : public HttpIo {
  std::unique_ptr<http::Pool> pool_;

public:
  explicit HostHttp(std::unique_ptr<http::Pool> pool) : pool_(std::move(pool)) {}
  http::Admission submit(http::Request request) noexcept override { return pool_->submit(std::move(request)); }
  http::NextAdmission next(http::RequestId id, http::ReceiverPin receiver) noexcept override { return pool_->next(id, std::move(receiver)); }
  bool cancel(http::RequestId id) noexcept override { return pool_->cancel(id); }
  void shutdown() noexcept { pool_->shutdown(); }
};
class HostWireStorage final : public WireStorage {
public:
  http::UploadChunk seal(std::string bytes) override { return http::Pool::seal_upload_chunk(std::move(bytes)); }
};
class ModelHostState {
  using Executor = flux_foundry::uv_executor;
  using Task = flux_foundry::task_wrapper_sbo;
  struct PoolBinding {
    bool direct;
    std::string ca;
    std::weak_ptr<HostHttp> value;
  };
  using PoolIndex = std::map<std::string, PoolBinding, std::less<>>;
  using MountIndex = std::map<std::string, MountInput, std::less<>>;
  uv_loop_t& loop_; // owner-local libuv lifetime, no caller borrow
  Executor& ff_;
  std::shared_ptr<HostWireStorage> storage_ = std::make_shared<HostWireStorage>();
  execution::OwnerCell<PoolIndex> pools_;
  execution::OwnerCell<MountIndex> mounts_;
  Registry registry_;
  execution::OwnerCell<HostStreams> streams_;
  std::size_t capacity_;
  template <class R, class Done> void invoke(BoundInvocation<R> operation, Extent extent, Done done) {
    portal::ff::start_invocation(std::move(operation), [extent, done = std::move(done)](flux_foundry::result_t<R, portal::async_error> value) mutable noexcept {
      if(value.has_value()) done(std::move(value).value());
      else done(R(portal_failure(std::move(value).error(), extent)));
    });
  }
  template <class F> void defer(F fn) noexcept {
    Task task{std::move(fn)};
    if(ff_.try_dispatch_batch(&task, 1) != 1) host_invariant("native model drain continuation admission invariant");
  }
  template <class Done> struct Drain {
    std::vector<HostNumber> ids;
    std::size_t index = 0;
    Done done;
  };
  template <class Done> void advance(std::shared_ptr<Drain<Done>> batch) {
    if(batch->index == batch->ids.size()) {
      auto result = registry_.shutdown();
      if(!result) {
        // Disowned caller: no further wire operations are admitted.
        // Shut down lower pools and retain/quarantine any image that
        // cannot prove its own semantic join.
        auto live = pools_.read([](PoolIndex const& index) {
          std::vector<std::shared_ptr<HostHttp>> values;
          for(auto const& [key, entry] : index)
            if(auto value = entry.value.lock()) values.push_back(std::move(value));
          return values;
        });
        for(auto const& pool : live) pool->shutdown();
      }
      batch->done(result);
      return;
    }
    auto id = batch->ids[batch->index++];
    close(id, [this, batch = std::move(batch)](CloseResult result) mutable noexcept {
      if(std::holds_alternative<Failure>(result)) std::fputs("native model host: abandoned stream close unresolved\n", stderr);
      // Do not collect a generation while its Portal completion is on
      // the module callback stack.
      defer([this, batch = std::move(batch)]() mutable noexcept { advance(std::move(batch)); });
    });
  }

public:
  ModelHostState(uv_loop_t& loop, Executor& ff, std::size_t capacity) : loop_(loop), ff_(ff), streams_(capacity), capacity_(capacity) {}
  void collect() {
    (void)registry_.collect_retired();
    pools_.write([](PoolIndex& index) { std::erase_if(index, [](auto const& item) { return item.second.value.expired(); }); });
  }
  MountReply mount(MountInput input) {
    if(input.scope.empty() || input.endpoint_id.empty() || input.model_id.empty() || input.shape.empty()) return {{RegistryCode::invalid_identity}};
    struct Known {
      bool same, full;
    };
    auto known = mounts_.read([&input, this](MountIndex const& index) -> Known {
      auto found = index.find(input.endpoint_id);
      return {found != index.end() && found->second == input, found == index.end() && index.size() >= capacity_};
    });
    if(known.same) return {registry_.bind(input.endpoint_id).status(), {}};
    if(known.full) return {{RegistryCode::capacity}};
    auto parsed = ir::parse_json(input.options);
    if(auto* error = std::get_if<ir::Error>(&parsed)) {
      (void)error;
      return {{RegistryCode::bind_refused}};
    }
    auto options = std::move(std::get<ir::Json>(parsed));
    struct PoolLookup {
      bool conflict;
      std::shared_ptr<HostHttp> value;
    };
    auto found = pools_.read([&input](PoolIndex const& index) -> PoolLookup {
      auto it = index.find(input.scope);
      if(it == index.end()) return {false, {}};
      if(it->second.direct != input.direct || it->second.ca != input.ca) return {true, {}};
      return {false, it->second.value.lock()};
    });
    if(found.conflict) return {{RegistryCode::bind_refused}};
    auto transport = std::move(found.value);
    if(!transport) {
      if(pools_.read([](PoolIndex const& index) { return index.size(); }) >= capacity_) return {{RegistryCode::capacity}};
      auto initialized = http::Pool::create(loop_, capacity_, input.ca.empty() ? std::nullopt : std::optional<std::string>(input.ca),
                                            input.direct ? http::ProxyPolicy::direct : http::ProxyPolicy::environment);
      if(!initialized) return {{RegistryCode::bind_refused}, initialized.status};
      transport = std::make_shared<HostHttp>(std::move(initialized.pool));
      pools_.write([&](PoolIndex& index) { index.insert_or_assign(input.scope, PoolBinding{input.direct, input.ca, transport}); });
    }
    // Prepare the exact stamp node before changing the registry. This is
    // derived idempotency metadata, not a second generation authority.
    MountIndex prepared;
    prepared.emplace(input.endpoint_id, input);
    EndpointConfig config{std::move(input.endpoint_id), std::move(input.model_id), std::move(input.base_url),
                          {std::move(input.shape)},     std::move(input.headers),  std::move(options)};
    auto status = registry_.publish(std::filesystem::path(std::move(input.image)), std::move(config), {std::move(transport), {}, storage_});
    if(status)
      mounts_.write([&prepared](MountIndex& index) {
        index.erase(prepared.begin()->first);
        index.merge(prepared);
      });
    return {status, {}};
  }
  RegistryStatus retire(std::string endpoint) {
    auto status = registry_.retire(endpoint);
    if(status) mounts_.write([&endpoint](MountIndex& index) { index.erase(endpoint); });
    return status;
  }
  RegistryStatus retain(EndpointIds endpoints) {
    std::set<std::string, std::less<>> desired;
    for(auto& endpoint : endpoints.values)
      if(endpoint.empty() || !desired.insert(std::move(endpoint)).second) return {RegistryCode::invalid_identity};
    auto removed = mounts_.read([&desired](MountIndex const& index) {
      std::vector<std::string> result;
      for(auto const& [id, value] : index)
        if(!desired.contains(id)) result.push_back(id);
      return result;
    });
    for(auto& endpoint : removed) {
      auto status = retire(std::move(endpoint));
      if(!status) return status;
    }
    return {};
  }
  RegistryJoin shutdown() {
    auto status = registry_.shutdown();
    if(status.status) mounts_.write([](MountIndex& index) { index.clear(); });
    return status;
  }
  template <class Done> void generate(HostGenerate input, Done done) {
    // Mount and pin the resulting generation in one FF owner command.
    // Neither a replacement nor a credential change can enter this window.
    if(input.mount) {
      if(input.mount->endpoint_id != input.input.endpoint) {
        done(HostGenerateResult(host_failure(FailureKind::invalid_request)));
        return;
      }
      auto mounted = mount(std::move(*input.mount));
      if(!mounted.status || !mounted.pool) {
        done(HostGenerateResult(std::move(mounted)));
        return;
      }
    }
    auto service = registry_.bind(std::move(input.input.endpoint));
    if(!service) {
      done(HostGenerateResult(host_failure(FailureKind::closed)));
      return;
    }
    auto decoded = decode_host_request(std::move(input.input.request));
    if(auto* error = std::get_if<Failure>(&decoded)) {
      done(HostGenerateResult(std::move(*error)));
      return;
    }
    std::optional<ir::Json> expected;
    if(!input.expected_wire.empty()) {
      auto parsed = ir::parse_json(input.expected_wire);
      if(auto* error = std::get_if<ir::Error>(&parsed)) {
        done(HostGenerateResult(request_failure(*error)));
        return;
      }
      auto value = std::move(std::get<ir::Json>(parsed));
      if(!value.is_object()) {
        done(HostGenerateResult(host_failure(FailureKind::invalid_request)));
        return;
      }
      expected.emplace(std::move(value));
    }
    if(!input.input.timeout_ms || input.response_id.empty()) {
      done(HostGenerateResult(host_failure(FailureKind::invalid_request)));
      return;
    }
    auto number = streams_.write([service](HostStreams& streams) mutable { return streams.prepare(std::move(service)); });
    if(!number) {
      done(HostGenerateResult(host_failure(FailureKind::unavailable)));
      return;
    }
    auto operation = service.generate(
        {std::move(std::get<ir::RequestRef>(decoded)), std::move(input.response_id), input.stream, input.input.timeout_ms, std::move(expected)});
    invoke(std::move(operation), Extent::not_submitted, [this, number = *number, done = std::move(done)](GenerateResult result) mutable noexcept {
      if(auto* opened = std::get_if<StreamOpened>(&result)) {
        streams_.write([number, lower = opened->id](HostStreams& streams) { streams.publish(number, lower); });
        done(HostGenerateResult(HostOpened{number, opened->wire_bytes}));
      } else {
        streams_.write([number](HostStreams& streams) { streams.refuse(number); });
        done(HostGenerateResult(std::move(std::get<Failure>(result))));
      }
    });
  }
  template <class Done> void next(HostNumber number, Done done) {
    auto entry = streams_.read([number](HostStreams const& streams) { return streams.lookup(number); });
    if(!entry) {
      done(Observation(host_failure(FailureKind::closed, Extent::unknown)));
      return;
    }
    invoke(entry->service.next({entry->lower}), Extent::unknown, std::move(done));
  }
  template <class Done> void cancel(HostNumber number, Done done) {
    auto entry = streams_.read([number](HostStreams const& streams) { return streams.lookup(number); });
    if(!entry) {
      done(CancelResult(host_failure(FailureKind::closed, Extent::unknown)));
      return;
    }
    invoke(entry->service.cancel({entry->lower}), Extent::unknown, std::move(done));
  }
  template <class Done> void close(HostNumber number, Done done) {
    auto entry = streams_.write([number](HostStreams& streams) { return streams.begin_close(number); });
    if(!entry) {
      done(CloseResult(host_failure(FailureKind::closed, Extent::unknown)));
      return;
    }
    invoke(entry->service.close({entry->lower}), Extent::unknown, [this, number, done = std::move(done)](CloseResult result) mutable noexcept {
      if(std::holds_alternative<Joined>(result)) streams_.write([number](HostStreams& streams) { streams.join(number); });
      else streams_.write([number](HostStreams& streams) { streams.close_failed(number); });
      done(std::move(result));
    });
  }
  template <class Done> void count(HostRequest input, Done done) {
    auto service = registry_.bind(std::move(input.endpoint));
    if(!service) {
      done(CountResult(host_failure(FailureKind::closed)));
      return;
    }
    auto decoded = decode_host_request(std::move(input.request));
    if(auto* error = std::get_if<Failure>(&decoded)) {
      done(CountResult(std::move(*error)));
      return;
    }
    invoke(service.count({std::move(std::get<ir::RequestRef>(decoded)), input.timeout_ms}), Extent::not_submitted, std::move(done));
  }
  template <class Done> void compact(HostCompact input, Done done) {
    auto service = registry_.bind(std::move(input.input.endpoint));
    if(!service) {
      done(CompactResult(host_failure(FailureKind::closed)));
      return;
    }
    auto decoded = decode_host_request(std::move(input.input.request));
    if(auto* error = std::get_if<Failure>(&decoded)) {
      done(CompactResult(std::move(*error)));
      return;
    }
    invoke(service.compact({std::move(std::get<ir::RequestRef>(decoded)), input.target, input.input.timeout_ms}), Extent::not_submitted, std::move(done));
  }
  template <class Done> void drain(Done done) {
    (void)registry_.shutdown();
    auto ids = streams_.read([](HostStreams const& streams) { return streams.open_ids(); });
    advance(std::make_shared<Drain<Done>>(Drain<Done>{std::move(ids), 0, std::move(done)}));
  }
};
class ModelHostLane {
  using Executor = flux_foundry::uv_executor;
  using Task = flux_foundry::task_wrapper_sbo;
  uv_loop_t loop_{};
  uv_thread_t thread_{};
  std::binary_semaphore ready_{0};
  std::optional<Executor> ff_;
  std::unique_ptr<ModelHostState> state_;
  std::size_t capacity_;
  HostInit init_{};
  bool started_ = false;
  std::atomic<bool> accepting_{true};
  static void entry(void* raw) noexcept { static_cast<ModelHostLane*>(raw)->run(); }
  void run() noexcept {
    if(auto error = uv_loop_init(&loop_); error) {
      init_ = {HostInitCode::loop, error};
      ready_.release();
      return;
    }
    ff_.emplace(std::nothrow, &loop_, capacity_ * 2 + 16, 16);
    if(ff_->error()) {
      init_ = {HostInitCode::executor, ff_->error()};
      ff_.reset();
      (void)uv_loop_close(&loop_);
      ready_.release();
      return;
    }
    state_ = std::make_unique<ModelHostState>(loop_, *ff_, capacity_);
    init_ = {HostInitCode::ok, 0};
    ready_.release();
    (void)uv_run(&loop_, UV_RUN_DEFAULT);
    state_.reset();
    if(uv_loop_close(&loop_)) std::fputs("native model FF loop did not join\n", stderr);
  }
  template <class R, class F> R wait(F fn, R unavailable, R full, bool drain = false) noexcept {
    if(!init_ || (!drain && !accepting_.load(std::memory_order_acquire))) return unavailable;
    struct Receipt {
      std::binary_semaphore done{0};
      std::optional<R> result;
    };
    auto receipt = std::make_shared<Receipt>();
    Task task{[this, receipt, fn = std::move(fn)]() mutable noexcept {
      state_->collect();
      fn(*state_, [receipt](R value) mutable noexcept {
        receipt->result.emplace(std::move(value));
        receipt->done.release();
      });
    }};
    if(ff_->try_dispatch_batch(&task, 1) != 1) return full;
    receipt->done.acquire();
    return std::move(*receipt->result);
  }

public:
  explicit ModelHostLane(std::size_t capacity = 16) : capacity_(capacity) {
    if(!capacity_ || capacity_ > 128) {
      init_ = {HostInitCode::executor, UV_EINVAL};
      return;
    }
    if(auto error = uv_thread_create(&thread_, entry, this); error) {
      init_ = {HostInitCode::thread, error};
      return;
    }
    started_ = true;
    ready_.acquire();
  }
  ModelHostLane(ModelHostLane const&) = delete;
  ModelHostLane& operator=(ModelHostLane const&) = delete;
  ~ModelHostLane() {
    accepting_.store(false, std::memory_order_release);
    if(started_) {
      if(init_) {
        auto joined = wait<RegistryJoin>([](ModelHostState& state, auto done) { state.drain(std::move(done)); }, {{RegistryCode::closed}},
                                         {{RegistryCode::capacity}}, true);
        if(joined.status.code == RegistryCode::capacity) host_invariant("native model host could not admit its final drain");
        if(!joined) std::fputs("native model host: unjoined generation quarantined\n", stderr);
        ff_->close();
      }
      if(uv_thread_join(&thread_)) host_invariant("native model host thread join failed");
    }
  }
  HostInit status() const noexcept { return init_; }
  MountReply mount(MountInput value) noexcept {
    return wait<MountReply>([value = std::move(value)](ModelHostState& state, auto done) mutable { done(state.mount(std::move(value))); },
                            {{RegistryCode::closed}}, {{RegistryCode::capacity}});
  }
  RegistryStatus retire(std::string endpoint) noexcept {
    return wait<RegistryStatus>([endpoint = std::move(endpoint)](ModelHostState& state, auto done) mutable { done(state.retire(std::move(endpoint))); },
                                {RegistryCode::closed}, {RegistryCode::capacity});
  }
  RegistryStatus retain(EndpointIds endpoints) noexcept {
    return wait<RegistryStatus>([endpoints = std::move(endpoints)](ModelHostState& state, auto done) mutable { done(state.retain(std::move(endpoints))); },
                                {RegistryCode::closed}, {RegistryCode::capacity});
  }
  RegistryJoin shutdown() noexcept {
    return wait<RegistryJoin>([](ModelHostState& state, auto done) { done(state.shutdown()); }, {{RegistryCode::closed}}, {{RegistryCode::capacity}});
  }
#define HOST_OPERATION(Name, Argument, Result, FailureExtent)                                                                                                  \
  Result Name(Argument value) noexcept {                                                                                                                       \
    return wait<Result>([value = std::move(value)](ModelHostState& state, auto done) mutable { state.Name(std::move(value), std::move(done)); },               \
                        Result(host_failure(FailureKind::closed, Extent::FailureExtent)),                                                                      \
                        Result(host_failure(FailureKind::unavailable, Extent::FailureExtent)));                                                                \
  }
  HOST_OPERATION(generate, HostGenerate, HostGenerateResult, not_submitted)
  HOST_OPERATION(next, HostNumber, Observation, unknown)
  HOST_OPERATION(cancel, HostNumber, CancelResult, unknown)
  HOST_OPERATION(close, HostNumber, CloseResult, unknown)
  HOST_OPERATION(count, HostRequest, CountResult, not_submitted)
  HOST_OPERATION(compact, HostCompact, CompactResult, not_submitted)
#undef HOST_OPERATION
};
}
