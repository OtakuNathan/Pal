// Exercise the actual production image through its native ABI. The owner
// port is a finite in-memory fixture; no network, runtime or model SDK.
#include "pal_native/model_service.hpp"
#include "ir_test_support.hpp"
#include <dlfcn.h>
#include <algorithm>
#include <deque>
#include <iterator>
#include <source_location>

using namespace pal::native_v1;
namespace m = pal::native_v1::model;

void check(bool value, std::source_location loc = std::source_location::current()) {
  if(!value) {
    std::cerr << "offline shape check failed at line " << loc.line() << '\n';
    std::abort();
  }
}
struct FixtureHttp final : m::HttpIo {
  std::optional<http::Request> request;
  std::deque<http::Observation> observations;
  std::optional<http::ReceiverPin> pending;
  http::Admission submit(http::Request value) noexcept override {
    check(!request);
    request.emplace(std::move(value));
    return http::RequestId{1};
  }
  http::NextAdmission next(http::RequestId id, http::ReceiverPin pin) noexcept override {
    check(id.value == 1 && request && pin && !pending);
    pending.emplace(std::move(pin));
    return http::NextAdmission::queued;
  }
  bool cancel(http::RequestId) noexcept override {
    check(false);
    return false;
  }
  void deliver() {
    check(pending && !observations.empty());
    auto pin = std::move(*pending);
    pending.reset();
    auto value = std::move(observations.front());
    observations.pop_front();
    std::move(pin).resume(std::move(value));
  }
};

template <class R> R run(portal::invocation<R> invocation, FixtureHttp& io) {
  std::optional<R> result;
  std::move(invocation).start([&](portal::async_result<R> receipt) noexcept {
    check(receipt.has_value() && !result);
    result.emplace(std::move(*receipt.value));
  });
  // The fixture completes owner-port callbacks only after next() returns,
  // mirroring the non-reentrant owner loop contract.
  while(!result) io.deliver();
  return std::move(*result);
}

struct Fixture {
  std::string_view shape, path, payload, expected_request;
};
constexpr Fixture fixtures[] = {
    {"openai_completion", "/v1/chat/completions",
     R"({"id":"generation","model":"offline","choices":[{"index":0,"message":{"role":"assistant","content":"hello back"},"finish_reason":"stop"}],"usage":{"prompt_tokens":3,"completion_tokens":2}})",
     R"({"model":"offline","messages":[{"role":"user","content":[{"type":"text","text":"hello"}]}],"max_tokens":128})"},
    {"anthropic_messages", "/v1/messages",
     R"({"id":"generation","model":"offline","type":"message","role":"assistant","content":[{"type":"text","text":"hello back"}],"stop_reason":"end_turn","usage":{"input_tokens":3,"output_tokens":2}})",
     R"({"model":"offline","messages":[{"role":"user","content":[{"type":"text","text":"hello"}]}],"max_tokens":128})"},
    {"openai_response", "/v1/responses",
     R"({"id":"generation","model":"offline","status":"completed","output":[{"id":"item","type":"message","role":"assistant","status":"completed","content":[{"type":"output_text","text":"hello back","annotations":[]}]}],"usage":{"input_tokens":3,"output_tokens":2}})",
     R"({"model":"offline","input":[{"role":"user","content":[{"type":"input_text","text":"hello"}]}],"max_output_tokens":128,"store":false,"include":["reasoning.encrypted_content"]})"},
    {"gemini_interactions", "/v1/interactions",
     R"({"id":"generation","status":"completed","steps":[{"type":"model_output","content":[{"type":"text","text":"hello back"}]}],"usage":{"total_input_tokens":3,"total_output_tokens":2}})",
     R"({"model":"offline","input":[{"type":"user_input","content":[{"type":"text","text":"hello"}]}],"generation_config":{"max_output_tokens":128},"store":true})"},
};

int main(int argc, char** argv) {
  check(argc == 3);
  auto found = std::find_if(std::begin(fixtures), std::end(fixtures), [&](auto value) { return value.shape == argv[1]; });
  check(found != std::end(fixtures));
  auto spec = *found;
  // The caller supplies only CMake's exact built target; this is not a
  // general module loader. Destroy every module-owned value before dlclose.
  auto unload = [](void* value) noexcept { check(dlclose(value) == 0); };
  auto image = std::unique_ptr<void, decltype(unload)>(dlopen(argv[2], RTLD_NOW | RTLD_LOCAL), unload);
  check(bool(image));
  auto entry = reinterpret_cast<m::ModuleEntry>(dlsym(image.get(), "pal_model_module_v1"));
  check(entry != nullptr);
  auto descriptor = entry();
  check(descriptor && descriptor->version == m::module_abi && descriptor->size == sizeof(m::ModuleV1) && descriptor->shape_id == spec.shape);
  check(descriptor->create && descriptor->destroy);
  std::optional<std::string> baseline_body;
  for(bool annotated : {false, true}) {
    auto io = std::make_shared<FixtureHttp>();
    io->observations.emplace_back(http::Head{200, {}, http::ReceivedFraming::bytes});
    io->observations.emplace_back(http::Chunk{std::string(spec.payload)});
    io->observations.emplace_back(http::End{});

    m::EndpointConfig config{"fixture", "offline", "https://example.invalid/v1", {std::string(spec.shape)}, {}, ir::Json::object()};
    auto service = std::unique_ptr<m::Service, decltype(descriptor->destroy)>(descriptor->create(config, {io}), descriptor->destroy);
    check(bool(service));
    auto input = ir_test::take(ir::parse_json(
        R"({"messages":[{"role":"user","parts":[{"kind":"text","text":"hello"}],"message_id":"u","state":"complete","semantic_kind":"","prompt_region":"unspecified","replay":null,"metadata":{}}],"tools":[],"policy":{"max_output_tokens":128,"temperature":null,"thinking_level":null,"thinking_budget_tokens":null,"tool_choice":"auto","thinking_selection":"configured","reasoning_context":null},"model_hint":null,"logical_scope_id":"","metadata":{},"request_instructions":""})"));
    if(annotated) input["metadata"] = ir::Json{{"arbitrary_local_diagnostic", {{"revision", 42}, {"detail", "owner only"}}}};
    auto request = ir_test::take(ir::decode_request(std::move(input)));
    auto opened = run(service->generate({std::move(request), "assistant", false, 1000}), *io);
    check(std::holds_alternative<m::StreamOpened>(opened));
    auto id = std::get<m::StreamOpened>(opened).id;
    std::optional<ir::Json> response;
    for(unsigned i = 0; i < 16 && !response; ++i) {
      auto receipt = run(service->next({id}), *io);
      if(auto* completed = std::get_if<m::Completed>(&receipt)) {
        response.emplace(ir_test::take(ir::encode_response(*completed->response)));
      } else {
        check(std::holds_alternative<m::Activity>(receipt));
      }
    }
    check(response && response->at("finish_reason") == "stop");
    check(response->at("message").at("parts") == ir::Json::array({{{"kind", "text"}, {"text", "hello back"}}}));
    check(response->at("usage").at("input_tokens") == 3 && response->at("usage").at("output_tokens") == 2);
    check(io->request && io->request->method == "POST" && io->request->url == std::string("https://example.invalid") + std::string(spec.path));
    check(io->request->body && !io->request->chunk_body);
    if(baseline_body) check(*io->request->body == *baseline_body);
    else baseline_body = *io->request->body;
    auto body = ir_test::take(ir::parse_json(*io->request->body));
    auto expected_request = ir_test::take(ir::parse_json(spec.expected_request));
    if(body != expected_request) std::cerr << "unexpected fixture request: " << body.dump() << '\n';
    check(body == expected_request);
    check(std::holds_alternative<m::Joined>(run(service->close({id}), *io)));
    check(service->quiescent() && io->observations.empty() && !io->pending);
    service.reset();
  }
}
