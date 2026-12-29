#include "closed_wire_encoder.hpp"
#include <filesystem>
namespace pal::native_v1::receipt_probe {
namespace receipt = model::closed_receipt;
Contract contract() noexcept {
#if PAL_PROBE_openai_response
  return {Layout::responses, "openai_response", "input"};
#elif PAL_PROBE_openai_completion
  return {Layout::chat, "openai_completion", "messages"};
#elif PAL_PROBE_gemini_interactions
  return {Layout::interactions, "gemini_interactions", "input"};
#elif PAL_PROBE_anthropic_messages
  return {Layout::messages, "anthropic_messages", "messages"};
#else
#error Select a closed wire fixture
#endif
}
namespace {
struct Storage {
  std::optional<std::vector<std::size_t>> ends;
  std::optional<http::UploadChunk> pin;
  http::UploadChunk seal(std::string bytes) { return http::Pool::seal_upload_chunk(transfer::move(bytes)); }
  void closed_run(http::UploadChunk sealed, std::vector<std::size_t> offsets) {
    pin.emplace(transfer::move(sealed));
    ends.emplace(transfer::move(offsets));
  }
};
}
bool Encoder::open(std::string_view executable) {
  const auto expected = contract();
  std::error_code error;
  auto path = std::filesystem::canonical(std::filesystem::path(executable), error);
  if(error || library_) return false;
  auto image = path.parent_path() / (std::string("pal_model_") + expected.shape + ".so");
  if(!library_.open(image.c_str(), RTLD_NOW | RTLD_LOCAL)) return false;
  auto entry = library_.entry<receipt::Entry>("pal_model_closed_receipt_v1");
  auto* descriptor = entry ? entry() : nullptr;
  if(!descriptor || descriptor->version != receipt::abi || descriptor->size != sizeof(receipt::Image) || !descriptor->shape ||
     std::string_view(descriptor->shape) != expected.shape || descriptor->layout != expected.layout || !descriptor->encode)
    return false;
  image_.emplace(*descriptor);
  return true;
}
Result Encoder::encode(ir::MessageBatch source, std::size_t previous_items) const {
  if(!image_) return Refusal::unsupported;
  auto storage = flux_foundry::make_lite_ptr<Storage>();
  auto result = image_->encode(source, previous_items, model::IoPort<model::WireStorage>(storage));
  if(auto* reason = std::get_if<Refusal>(&result)) return *reason;
  auto run = std::get<receipt::Run>(transfer::move(result));
  if(!storage->pin || !storage->ends || run.message_ends.empty() || storage->ends->size() != run.message_ends.back()) return Refusal::freeze;
  return Encoded{transfer::move(source), *std::exchange(storage->pin, std::nullopt), *std::exchange(storage->ends, std::nullopt),
                 transfer::move(run).message_ends};
}
}
