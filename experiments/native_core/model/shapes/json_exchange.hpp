#pragma once

#include "model_failure.hpp"
#include "legacy_ir_adapter.hpp"
#include <type_traits>

// A one-shot operation uses the same borrowed HttpIo and owner loop. It
// joins the physical terminal before settling the typed Portal invocation.
// This is not an additional scheduler, or a provider-specific HTTP port.
namespace pal::native_v1::model::shapes {

enum class JoinState { joined, unresolved };

template <class Result, auto Decode, class Completion>
class JsonExchange final : public http::Receiver, public std::enable_shared_from_this<JsonExchange<Result, Decode, Completion>> {
  static_assert(std::is_nothrow_move_constructible_v<Completion>);
  static_assert(std::is_nothrow_invocable_v<Completion&, Result, JoinState>);
  static_assert(std::is_nothrow_move_constructible_v<Result>);
  std::shared_ptr<HttpIo> io_;
  http::RequestId id_{0};
  std::optional<unsigned> status_;
  std::string body_;
  std::optional<Failure> rejected_;
  std::optional<Completion> complete_;

  void settle(Result result, JoinState joined) noexcept {
    auto callback = std::move(*complete_);
    complete_.reset();
    callback(std::move(result), joined);
  }
  void pull() noexcept {
    auto self = this->weak_from_this().lock();
    if(!self) {
      settle(failure(FailureKind::unavailable, Extent::unknown), JoinState::unresolved);
      return;
    }
    if(io_->next(id_, http::ReceiverPin(self)) == http::NextAdmission::queued) return;
    // A live owner lease normally guarantees one next admission. If
    // the borrowed port violates it, try to obtain the joined receipt,
    // but never pretend an unresolved lower request has joined.
    (void)io_->cancel(id_);
    if(io_->next(id_, http::ReceiverPin(self)) == http::NextAdmission::queued) {
      rejected_.emplace(failure(FailureKind::unavailable, Extent::unknown));
      return;
    }
    settle(failure(FailureKind::unavailable, Extent::unknown), JoinState::unresolved);
  }
  void reject(Failure reason) noexcept {
    rejected_.emplace(std::move(reason));
    (void)io_->cancel(id_);
  }
  Result terminal(http::Observation&& value) {
    if(auto* f = std::get_if<http::Failure>(&value)) return lower_failure(*f);
    if(rejected_) return std::move(*rejected_);
    if(std::holds_alternative<http::Cancelled>(value)) return failure(FailureKind::transport, status_ ? Extent::submitted : Extent::unknown);
    if(!status_) return failure(FailureKind::protocol, Extent::unknown);
    if(*status_ < 200 || *status_ >= 300) {
      auto f = failure(FailureKind::provider, Extent::submitted);
      f.http_status = status_;
      attach_provider_detail(f, ir::parse_json(body_));
      return f;
    }
    auto parsed = ir::parse_json(body_);
    if(auto* error = std::get_if<ir::Error>(&parsed)) return ir_protocol_failure(*error);
    return Decode(std::get<0>(std::move(parsed)));
  }

public:
  JsonExchange(std::shared_ptr<HttpIo> io, Completion completion) : io_(std::move(io)), complete_(std::move(completion)) {}
  void start(http::RequestId id) noexcept {
    id_ = id;
    pull();
  }
  void resume(http::Observation&& value) noexcept override {
    if(std::holds_alternative<http::End>(value) || std::holds_alternative<http::Failure>(value) || std::holds_alternative<http::Cancelled>(value)) {
      try {
        settle(terminal(std::move(value)), JoinState::joined);
      } catch(ProviderRejected& rejected) { settle(std::move(rejected.outcome), JoinState::joined); } catch(ir::SchemaError const& e) {
        auto failed = failure(FailureKind::protocol, status_ ? Extent::submitted : Extent::unknown, e.what());
        failed.ir_error = e.ir_kind;
        settle(std::move(failed), JoinState::joined);
      } catch(...) {
        settle(failure(FailureKind::protocol, status_ ? Extent::submitted : Extent::unknown, "legacy decoder failed without typed IR evidence"),
               JoinState::joined);
      }
      return;
    }
    if(!rejected_) {
      try {
        if(auto* head = std::get_if<http::Head>(&value)) {
          if(status_ || head->framing != http::ReceivedFraming::bytes) reject(failure(FailureKind::protocol, Extent::submitted));
          else status_ = head->status;
        } else if(auto* chunk = std::get_if<http::Chunk>(&value)) {
          if(!status_) reject(failure(FailureKind::protocol, Extent::unknown));
          else body_.append(chunk->bytes);
        } else if(!std::holds_alternative<http::Activity>(value)) reject(failure(FailureKind::protocol, status_ ? Extent::submitted : Extent::unknown));
      } catch(...) { reject(failure(FailureKind::protocol, status_ ? Extent::submitted : Extent::unknown)); }
    }
    pull();
  }
};
}
