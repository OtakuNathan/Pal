#include "cold_restore.hpp"
#include <cstdio>
#include <fstream>
#include <limits>

namespace pal::native_v1::bootstrap {
namespace {
// Independent CLI receives the expected descriptor inventory explicitly;
// never treat the snapshot's own claims as the current composition.
std::optional<ColdRestoreInput> read_descriptors(std::string path) {
  using persistence::Json;
  constexpr std::size_t max_bytes = 1024 * 1024;
  std::ifstream file(path, std::ios::binary);
  if(!file) return {};
  std::string bytes(max_bytes + 1, '\0');
  file.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  auto count = file.gcount();
  if(file.bad() || !file.eof() || count <= 0 || static_cast<std::size_t>(count) > max_bytes) return {};
  bytes.resize(static_cast<std::size_t>(count));
  auto json = Json::parse(bytes, nullptr, false);
  if(!json.is_object() || json.size() != 3 || !json.contains("host") || !json["host"].is_string() || !json.contains("modules") || !json["modules"].is_array() ||
     !json.contains("replay_shapes") || !json["replay_shapes"].is_array())
    return {};
  ColdRestoreInput input;
  input.descriptors = {json["host"].get<std::string>(), {}, persistence::manifest::Mode::compile, {}, {}};
  for(auto& row : json["modules"]) {
    if(!row.is_object() || row.size() != 4 || !row.contains("id") || !row["id"].is_string() || !row.contains("schema") || !row["schema"].is_string() ||
       !row.contains("readable") || !row["readable"].is_array() || !row.contains("order") || !row["order"].is_number_integer())
      return {};
    if(row["order"].is_number_unsigned() && row["order"].get<std::uint64_t>() > std::numeric_limits<std::int64_t>::max()) return {};
    persistence::manifest::Module module{row["id"].get<std::string>(), row["schema"].get<std::string>(), {}, row["order"].get<std::int64_t>()};
    for(auto const& version : row["readable"]) {
      if(!version.is_string()) return {};
      module.readable.push_back(version.get<std::string>());
    }
    input.descriptors.current.push_back(std::move(module));
  }
  for(auto const& shape : json["replay_shapes"]) {
    if(!shape.is_string() || shape.get_ref<std::string const&>().empty()) return {};
    auto value = shape.get<std::string>();
    if(std::ranges::find(input.replay_shapes, value) != input.replay_shapes.end()) return {};
    input.replay_shapes.push_back(std::move(value));
  }
  return input;
}
constexpr char const* spelling(ColdRestoreCode code) noexcept {
  switch(code) {
  case ColdRestoreCode::prepared:
    return "prepared";
  case ColdRestoreCode::absent:
    return "absent";
  case ColdRestoreCode::journal:
    return "journal";
  case ColdRestoreCode::manifest:
    return "manifest";
  case ColdRestoreCode::memory_metadata:
    return "memory_metadata";
  case ColdRestoreCode::reference_inventory:
    return "reference_inventory";
  case ColdRestoreCode::legacy_reference:
    return "legacy_reference";
  case ColdRestoreCode::replay_identity:
    return "replay_identity";
  case ColdRestoreCode::history:
    return "history";
  case ColdRestoreCode::cut_identity:
    return "cut_identity";
  case ColdRestoreCode::cut:
    return "cut";
  }
  return "unknown";
}
}
int check_restore(std::string root, std::string descriptor_path) {
  auto input = read_descriptors(std::move(descriptor_path));
  if(!input) {
    std::puts("restore: refused (descriptor)");
    return 1;
  }
  auto result = read_cold_restore(std::move(root), std::move(*input));
  if(result.code == ColdRestoreCode::absent) {
    std::puts("restore: absent");
    return 0;
  }
  if(result.code != ColdRestoreCode::prepared || !result.memory) {
    std::printf("restore: refused (%s)\n", spelling(result.code));
    return 1;
  }
  // The diagnostic never installs these owners or exposes their contents.
  std::printf("restore: memory prepared\nsequence: %llu\n", static_cast<unsigned long long>(result.sequence));
  return 0;
}
}
