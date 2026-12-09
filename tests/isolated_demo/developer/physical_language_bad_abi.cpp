// Deliberately incompatible declaration only: no interpreter, provider or
// executable effects. The host must refuse its ABI before calling make.
#include <cstdint>
namespace {
struct Header {
  std::uint32_t abi, size;
  void* make;
};
constexpr Header bad{999, sizeof(Header), nullptr};
}
extern "C" __attribute__((visibility("default"))) Header const* pal_native_physical_language_v1() noexcept { return &bad; }
