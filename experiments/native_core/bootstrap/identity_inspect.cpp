#include "../identity/service.hpp"
#include "../identity/snapshot_json.hpp"
#include <cstdio>
#include <filesystem>

namespace pal::native_v1::bootstrap {
namespace {
using Json = nlohmann::ordered_json;
using namespace identity;
int inspect_error(StorageReply failure, bool json) {
  auto output = Json{{"status", "error"},
                     {"source", "persisted"},
                     {"error", "identity inspection refused"},
                     {"storage_code", static_cast<int>(failure.code)},
                     {"sqlite_code", failure.sqlite_code},
                     {"cleanup_code", failure.cleanup_code},
                     {"extent", static_cast<int>(failure.extent)}}
                    .dump();
  auto* stream = json ? stdout : stderr;
  std::fputs(output.c_str(), stream);
  std::fputc('\n', stream);
  return 2;
}
}
int inspect_identity(std::string root, bool json) {
  // Inspection observes a coherent persisted read, not the live prompt
  // epoch, and never provisions defaults or updates a resident projection.
  std::error_code ec;
  auto path = std::filesystem::canonical(std::move(root), ec) / "pal.sqlite3";
  if(ec || !std::filesystem::is_regular_file(path, ec) || ec) return inspect_error({StorageCode::unavailable}, json);
  ResidentIdentityOwner owner;
  auto opened = owner.configure(path.string(), Access::read_only);
  if(!opened) return inspect_error(std::move(opened), json);
  auto reply = owner.apply(RefreshIdentity{});
  if(!reply.storage) return inspect_error(std::move(reply.storage), json);
  auto snapshot = snapshot_json(std::move(reply.snapshot));
  if(!snapshot) return inspect_error({StorageCode::invalid}, json);
  // Build the complete result before the first write.
  std::string output = "{\"status\":\"ok\",\"source\":\"persisted\",\"activation\":\"not_requested\",\"state\":" + *snapshot + "}";
  if(std::puts(output.c_str()) < 0 || std::fflush(stdout) == EOF) return 2;
  return 0;
}
}
