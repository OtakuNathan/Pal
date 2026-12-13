#pragma once
#include "ollama_query.hpp"
namespace pal::native_v1::bootstrap {
namespace refresh = memory::index_refresh;
struct RefreshImage {
  virtual RefreshPlan prepare(refresh::Request) noexcept = 0;
  virtual refresh::Receipt apply(RefreshBatch, RefreshVectors, std::string) noexcept = 0;
  virtual ReviewEmbeddingConfiguration settings() const = 0;
  virtual ~RefreshImage() = default;
};
struct IndexDispatch final : refresh::Dispatch {
  std::unique_ptr<RefreshImage> image;
  static std::string status_name(unsigned status) noexcept {
    switch(status) {
    case 400:
      return "Bad Request";
    case 401:
      return "Unauthorized";
    case 402:
      return "Payment Required";
    case 403:
      return "Forbidden";
    case 404:
      return "Not Found";
    case 405:
      return "Method Not Allowed";
    case 406:
      return "Not Acceptable";
    case 407:
      return "Proxy Authentication Required";
    case 408:
      return "Request Timeout";
    case 409:
      return "Conflict";
    case 410:
      return "Gone";
    case 411:
      return "Length Required";
    case 412:
      return "Precondition Failed";
    case 413:
      return "Content Too Large";
    case 414:
      return "URI Too Long";
    case 415:
      return "Unsupported Media Type";
    case 416:
      return "Range Not Satisfiable";
    case 417:
      return "Expectation Failed";
    case 418:
      return "I'm a Teapot";
    case 421:
      return "Misdirected Request";
    case 422:
      return "Unprocessable Content";
    case 423:
      return "Locked";
    case 424:
      return "Failed Dependency";
    case 425:
      return "Too Early";
    case 426:
      return "Upgrade Required";
    case 428:
      return "Precondition Required";
    case 429:
      return "Too Many Requests";
    case 431:
      return "Request Header Fields Too Large";
    case 451:
      return "Unavailable For Legal Reasons";
    case 500:
      return "Internal Server Error";
    case 501:
      return "Not Implemented";
    case 502:
      return "Bad Gateway";
    case 503:
      return "Service Unavailable";
    case 504:
      return "Gateway Timeout";
    case 505:
      return "HTTP Version Not Supported";
    case 506:
      return "Variant Also Negotiates";
    case 507:
      return "Insufficient Storage";
    case 508:
      return "Loop Detected";
    case 510:
      return "Not Extended";
    case 511:
      return "Network Authentication Required";
    default:
      return "Unknown Status";
    }
  }
  struct Resume final : memory::ollama::RouteReply {
    std::unique_ptr<RefreshImage> image;
    std::unique_ptr<refresh::Reply> reply;
    std::unique_ptr<http::Pool> pool;
    RefreshBatch batch;
    void finish(memory::ollama::PoolAccess access, memory::ollama::Delivery response) noexcept override {
      access->shutdown();
      auto error = ollama_query::reason(response.result);
      if(auto* f = std::get_if<memory::ollama::Failure>(&response.result)) {
        if(f->code == memory::ollama::Error::http_status) {
          auto phrase = status_name(f->status);
          error = "HTTPError: HTTP Error " + std::to_string(f->status) + ": " + phrase;
        }
      }
      auto* rows = std::get_if<RefreshVectors>(&response.result);
      if(!rows && error.empty()) error = "Invalid index embedding receipt";
      auto receipt = image->apply(std::move(batch), rows ? std::move(*rows) : RefreshVectors{}, std::move(error));
      image.reset();
      reply->finish(std::move(receipt));
    }
  };
  explicit IndexDispatch(std::unique_ptr<RefreshImage> source) : image(std::move(source)) {}
  void start(uv_loop_s& loop, refresh::Request request, std::unique_ptr<refresh::Reply> reply) noexcept override {
    auto finish = [&](refresh::Receipt receipt) {
      image.reset();
      reply->finish(std::move(receipt));
    };
    auto prepared = image->prepare(std::move(request));
    if(auto* terminal = std::get_if<refresh::Receipt>(&prepared)) return finish(std::move(*terminal));
    auto batch = std::get<RefreshBatch>(std::move(prepared));
    if(batch.rows.empty()) return finish(image->apply(std::move(batch), {}, {}));
    auto plan = ollama_query::plan_for(image->settings());
    auto* routes = std::get_if<memory::ollama::Routes>(&plan);
    if(!routes) return finish({refresh::Code::refused, {}, {}, "Memory index refresh embedding configuration unavailable."});
    auto initialized = http::Pool::create(loop, 1, {}, http::ProxyPolicy::direct);
    if(!initialized) return finish({refresh::Code::refused, {}, {}, "Memory index transport unavailable."});
    auto resume = std::make_unique<Resume>();
    resume->pool = std::move(initialized.pool);
    resume->image = std::move(image);
    resume->reply = std::move(reply);
    std::vector<std::string> texts;
    texts.reserve(batch.rows.size());
    for(auto& row : batch.rows) texts.push_back(std::move(row.text));
    resume->batch = std::move(batch);
    auto access = lease::access::make_rw(*resume->pool);
    memory::ollama::submit(std::move(access), std::move(*routes), std::move(texts), {}, 0, std::move(resume));
  }
};
struct MountedIndex final : refresh::Operation {
  refresh::Binding target;
  std::unique_ptr<IndexDispatch> work;
  MountedIndex(refresh::Binding value, std::unique_ptr<RefreshImage> image)
      : target(std::move(value)), work(std::make_unique<IndexDispatch>(std::move(image))) {}
  refresh::Binding binding() const noexcept override { return target; }
  std::unique_ptr<refresh::Dispatch> detach() noexcept override { return std::move(work); }
  refresh::Receipt invoke(refresh::Request) noexcept override {
    return {refresh::Code::refused, target.provider, {}, "Native index refresh requires its storage lane."};
  }
};
}
