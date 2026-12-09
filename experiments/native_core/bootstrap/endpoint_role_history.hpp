#pragma once
#include "endpoint_history_guard.hpp"
#include "endpoint_role_quiescence.hpp"
#include "../persistence/runtime_key.hpp"
#include "../security/fernet.hpp"
#include "pal_native/sqlite_helpers.hpp"
#include <filesystem>
#include <tuple>

namespace pal::native_v1::bootstrap {
// Read-only route evidence. No decrypted checkpoint, task body, artifact
// content, secret or worker control surface is returned to the caller.
enum class RoleHistoryCode { ok, database, schema, key, envelope, authentication, history, artifact, quiescence };
struct RoleHistoryFailure {
  RoleHistoryCode code;
  int system{};
};
struct RoleHistoryReceipt {
  std::set<std::string, std::less<>> bindings;
  std::vector<RoleGroupIdentity> groups;
  std::uint64_t checkpoints{}, assignments{}, artifact_refs{};
};
using RoleHistoryOutcome = std::variant<RoleHistoryReceipt, RoleHistoryFailure>;
namespace role_history_detail {
namespace p = persistence;
namespace f = security::fernet;
constexpr std::size_t max_bytes = p::max_record;
inline p::Json const* field(p::Json const& value, char const* key) noexcept {
  if(!value.is_object()) return nullptr;
  auto it = value.find(key);
  return it == value.end() ? nullptr : std::addressof(*it);
}
inline std::optional<std::string> text(p::Json const& value, char const* key) {
  auto item = field(value, key);
  if(!item || !item->is_string()) return {};
  auto result = item->get<std::string>();
  if(result.find('\0') != result.npos) return {};
  return result;
}
inline std::optional<std::uint64_t> positive(p::Json const& value, char const* key) noexcept {
  auto item = field(value, key);
  if(!item || !item->is_number_integer()) return {};
  if(item->is_number_unsigned()) return item->get<std::uint64_t>() ? std::optional(item->get<std::uint64_t>()) : std::nullopt;
  auto number = item->get<std::int64_t>();
  return number > 0 ? std::optional(static_cast<std::uint64_t>(number)) : std::nullopt;
}
inline std::optional<p::Json> parse(std::string_view value) {
  // Same bounded native JSON scanner used at the other typed IR edges.
  // It checks depth, nodes, raw NUL and duplicate keys while constructing
  // the value rather than after an unbounded DOM has already been built.
  auto parsed = ir::parse_json(value);
  auto* accepted = std::get_if<ir::Json>(&parsed);
  if(!accepted) return {};
  return p::Json(std::move(*accepted));
}
inline void endpoint_refs(p::Json const& value, std::set<std::string, std::less<>>& refs) {
  if(value.is_object()) {
    for(auto it = value.begin(); it != value.end(); ++it) {
      if((it.key() == "preferred_endpoint_id" || it.key() == "preferred_llm_endpoint_id" || it.key() == "endpoint_id") && it->is_string())
        refs.insert(it->get<std::string>());
      endpoint_refs(*it, refs);
    }
  } else if(value.is_array())
    for(auto const& item : value) endpoint_refs(item, refs);
}
inline std::variant<f::Key, RoleHistoryFailure> checkpoint_key(std::string root) {
  auto master = p::runtime_key::resolve(std::move(root), p::runtime_key::Policy::require_existing);
  if(!master.failure.ok() || !master.key) return RoleHistoryFailure{RoleHistoryCode::key, master.failure.system};
  auto derived = master.key->derive(p::prefix("pal_bunshin_logical_coroutine_checkpoint_v8"));
  if(!derived.failure.ok()) return RoleHistoryFailure{RoleHistoryCode::key, derived.failure.system};
  auto key = f::Key::from_bytes(f::Bytes(derived.value.begin(), derived.value.end()));
  OPENSSL_cleanse(derived.value.data(), derived.value.size());
  if(auto* fail = std::get_if<f::Failure>(&key)) return RoleHistoryFailure{RoleHistoryCode::key, static_cast<int>(*fail)};
  return std::get<f::Key>(std::move(key));
}
inline std::optional<RoleHistoryFailure> checkpoint_bindings(p::Json envelope, f::Key const& key, RoleHistoryReceipt& out) {
  constexpr std::array identity{"logical_coroutine_id", "workflow_id", "stage_key", "sequence", "producer_fencing_token", "runtime_spec_hash"};
  if(!envelope.is_object() || envelope.size() != 10 || text(envelope, "schema_version") != "8" || text(envelope, "cipher") != "fernet" ||
     !field(envelope, "metrics") || !field(envelope, "metrics")->is_object())
    return RoleHistoryFailure{RoleHistoryCode::envelope};
  for(auto name : {identity[0], identity[1], identity[2], identity[5]}) {
    auto value = text(envelope, name);
    if(!value || value->empty()) return RoleHistoryFailure{RoleHistoryCode::envelope};
  }
  auto seq = positive(envelope, identity[3]), fence = positive(envelope, identity[4]);
  auto ciphertext = text(envelope, "ciphertext");
  if(!seq || !fence || !ciphertext || ciphertext->empty()) return RoleHistoryFailure{RoleHistoryCode::envelope};
  auto decoded = key.open(std::move(*ciphertext), max_bytes);
  if(auto* fault = std::get_if<f::Failure>(&decoded)) return RoleHistoryFailure{RoleHistoryCode::authentication, static_cast<int>(*fault)};
  f::Cleansed plaintext(std::move(std::get<std::string>(decoded)));
  auto private_record = parse(plaintext.value);
  if(!private_record || !private_record->is_object()) return RoleHistoryFailure{RoleHistoryCode::envelope};
  auto state = field(*private_record, "coroutine_state"), snapshot = field(*private_record, "runtime_snapshot");
  if(!state || !state->is_object() || !snapshot || !snapshot->is_object() || snapshot->size() != 8) return RoleHistoryFailure{RoleHistoryCode::envelope};
  for(auto name : identity) {
    auto a = field(envelope, name), b = field(*private_record, name), c = field(*snapshot, name);
    if(!a || !b || !c || *a != *b || *b != *c) return RoleHistoryFailure{RoleHistoryCode::envelope};
  }
  auto history = observe_endpoint_snapshot(*snapshot, *seq);
  if(!history) return RoleHistoryFailure{RoleHistoryCode::history, static_cast<int>(history.code)};
  out.bindings.merge(history.bindings);
  if(auto preferred = field(*state, "preferred_llm_endpoint_id"); preferred && !preferred->is_null()) {
    if(!preferred->is_string()) return RoleHistoryFailure{RoleHistoryCode::envelope};
    if(!preferred->get_ref<std::string const&>().empty()) out.bindings.insert(preferred->get<std::string>());
  }
  ++out.checkpoints;
  return {};
}
inline bool digest_name(std::string_view value) noexcept {
  return value.size() == 64 && std::ranges::all_of(value, [](unsigned char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}
inline std::optional<RoleHistoryFailure> artifact_bindings(std::filesystem::path role_root, p::Json ref, RoleHistoryReceipt& out) {
  if(!ref.is_object()) return RoleHistoryFailure{RoleHistoryCode::artifact};
  auto digest = text(ref, "sha256");
  // As in the legacy guard, an absent optional pack is not a reference.
  if(!digest) {
    if(auto raw = field(ref, "sha256"); raw && !raw->is_null()) return RoleHistoryFailure{RoleHistoryCode::artifact};
    return {};
  }
  if(digest->empty()) return {};
  auto type = text(ref, "artifact_type"), schema = text(ref, "schema_version"), media = text(ref, "media_type");
  if(!digest_name(*digest) || !type || type->empty() || !schema || schema->empty() || !media || media->empty())
    return RoleHistoryFailure{RoleHistoryCode::artifact};
  p::Descriptor directory(::open(role_root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
  if(!directory.valid()) return RoleHistoryFailure{RoleHistoryCode::artifact, errno};
  for(auto part : {std::string("artifacts"), std::string("sha256"), digest->substr(0, 2)}) {
    p::Descriptor next(::openat(directory.get(), part.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if(!next.valid()) return RoleHistoryFailure{RoleHistoryCode::artifact, errno};
    directory = std::move(next);
  }
  p::Descriptor file(::openat(directory.get(), digest->c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
  struct stat info{};
  if(!file.valid() || ::fstat(file.get(), &info)) return RoleHistoryFailure{RoleHistoryCode::artifact, errno};
  if(!S_ISREG(info.st_mode) || info.st_size < 0 || static_cast<std::uint64_t>(info.st_size) > max_bytes) return RoleHistoryFailure{RoleHistoryCode::artifact};
  std::string data(static_cast<std::size_t>(info.st_size), '\0');
  if(!p::read_all(file.get(), std::span(reinterpret_cast<unsigned char*>(data.data()), data.size())))
    return RoleHistoryFailure{RoleHistoryCode::artifact, errno};
  struct stat after{};
  if(::fstat(file.get(), &after) || after.st_size != info.st_size || after.st_ino != info.st_ino || after.st_dev != info.st_dev)
    return RoleHistoryFailure{RoleHistoryCode::artifact, errno};
  // Authenticate the exact typed reference before interpreting its JSON.
  auto context = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>(EVP_MD_CTX_new(), EVP_MD_CTX_free);
  if(!context || EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr) != 1) return RoleHistoryFailure{RoleHistoryCode::artifact};
  for(auto const* value : {&*type, &*schema, &*media}) {
    static constexpr char separator = 0;
    if(EVP_DigestUpdate(context.get(), value->data(), value->size()) != 1 || EVP_DigestUpdate(context.get(), &separator, 1) != 1)
      return RoleHistoryFailure{RoleHistoryCode::artifact};
  }
  std::array<unsigned char, 32> hash{};
  unsigned size = 0;
  if(EVP_DigestUpdate(context.get(), data.data(), data.size()) != 1 || EVP_DigestFinal_ex(context.get(), hash.data(), &size) != 1 || size != hash.size())
    return RoleHistoryFailure{RoleHistoryCode::artifact};
  std::string encoded;
  constexpr char hex[] = "0123456789abcdef";
  for(auto byte : hash) {
    encoded += hex[byte >> 4];
    encoded += hex[byte & 15];
  }
  if(encoded != *digest) return RoleHistoryFailure{RoleHistoryCode::artifact};
  auto parsed = parse(data);
  if(!parsed) return RoleHistoryFailure{RoleHistoryCode::artifact};
  endpoint_refs(*parsed, out.bindings);
  ++out.artifact_refs;
  return {};
}
template <class Receive> std::optional<RoleHistoryFailure> rows(sqlite3* database, std::string sql, Receive receive) {
  sqlite3_stmt* raw = nullptr;
  auto code = sqlite3_prepare_v2(database, sql.c_str(), -1, &raw, nullptr);
  sqlite::Statement statement(raw);
  if(code != SQLITE_OK) return RoleHistoryFailure{RoleHistoryCode::database, sqlite3_extended_errcode(database)};
  while((code = sqlite3_step(raw)) == SQLITE_ROW) {
    if(sqlite3_column_type(raw, 0) != SQLITE_TEXT || static_cast<std::size_t>(sqlite3_column_bytes(raw, 0)) > max_bytes * 2)
      return RoleHistoryFailure{RoleHistoryCode::schema};
    auto value = sqlite::column_text(raw, 0);
    if(!value.valid || !value.value) return RoleHistoryFailure{RoleHistoryCode::schema};
    if(auto fault = receive(std::move(*value.value))) return fault;
  }
  if(code != SQLITE_DONE) return RoleHistoryFailure{RoleHistoryCode::database, sqlite3_extended_errcode(database)};
  return {};
}
}
inline RoleHistoryOutcome inspect_role_history(std::filesystem::path root) {
  namespace d = role_history_detail;
  auto role_root = root / "data/bunshin";
  std::error_code ec;
  auto data_status = std::filesystem::symlink_status(root / "data", ec);
  if(ec || !std::filesystem::is_directory(data_status)) return RoleHistoryFailure{RoleHistoryCode::database, ec.value()};
  auto role_status = std::filesystem::symlink_status(role_root, ec);
  if(ec || !std::filesystem::is_directory(role_status)) return RoleHistoryFailure{RoleHistoryCode::database, ec.value()};
  auto path = role_root / "bunshin.sqlite3";
  auto db_status = std::filesystem::symlink_status(path, ec);
  if(ec || !std::filesystem::is_regular_file(db_status)) return RoleHistoryFailure{RoleHistoryCode::database, ec.value()};
  sqlite3* raw = nullptr;
  auto code = sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX | SQLITE_OPEN_NOFOLLOW, nullptr);
  sqlite::Database db(raw);
  if(code != SQLITE_OK) return RoleHistoryFailure{RoleHistoryCode::database, code};
  if((code = sqlite3_busy_timeout(raw, 5000)) != SQLITE_OK || (code = sqlite3_exec(raw, "BEGIN", nullptr, nullptr, nullptr)) != SQLITE_OK)
    return RoleHistoryFailure{RoleHistoryCode::database, code};
  // Only known, explicitly supported schema rosters are observed.
  std::string prefix;
  if(auto fault = d::rows(raw, "SELECT name FROM sqlite_schema WHERE type='table' AND name IN ('bunshin_schema_meta','bunshin_v2_schema_meta')",
                          [&](std::string table) -> std::optional<RoleHistoryFailure> {
                            if(!prefix.empty()) return RoleHistoryFailure{RoleHistoryCode::schema};
                            prefix = table == "bunshin_schema_meta" ? "bunshin_" : "bunshin_v2_";
                            return {};
                          }))
    return *fault;
  if(prefix.empty()) return RoleHistoryFailure{RoleHistoryCode::schema};
  std::string version;
  if(auto fault = d::rows(raw, "SELECT schema_value FROM " + prefix + "schema_meta WHERE schema_key='schema_version'",
                          [&](std::string value) -> std::optional<RoleHistoryFailure> {
                            if(!version.empty()) return RoleHistoryFailure{RoleHistoryCode::schema};
                            version = std::move(value);
                            return {};
                          }))
    return *fault;
  if(version != "29" && version != "30" && version != "31" && version != "32") return RoleHistoryFailure{RoleHistoryCode::schema};
  RoleHistoryReceipt out;
  std::set<std::tuple<std::string, std::uint64_t, pid_t>> exact_leases;
  if(auto fault =
         d::rows(raw, "SELECT json_array(resource_key,fencing_token,metadata_json) FROM " + prefix + "leases",
                 [&](std::string value) -> std::optional<RoleHistoryFailure> {
                   auto row = d::parse(value);
                   if(!row || !row->is_array() || row->size() != 3 || !(*row)[0].is_string() || !(*row)[1].is_number_unsigned() || !(*row)[2].is_string())
                     return RoleHistoryFailure{RoleHistoryCode::schema};
                   auto metadata = d::parse((*row)[2].get_ref<std::string const&>());
                   if(!metadata || !metadata->is_object()) return RoleHistoryFailure{RoleHistoryCode::schema};
                   auto group = d::field(*metadata, "process_group_id");
                   if(!group || group->is_null() || *group == 0) return {};
                   auto number = d::positive(*metadata, "process_group_id");
                   if(!number || *number > static_cast<std::uint64_t>(std::numeric_limits<pid_t>::max())) return RoleHistoryFailure{RoleHistoryCode::schema};
                   auto birth = d::text(*metadata, "process_group_birth");
                   auto id = static_cast<pid_t>(*number);
                   out.groups.push_back({id, birth.value_or("")});
                   if(birth && !birth->empty()) exact_leases.emplace((*row)[0].get<std::string>(), (*row)[1].get<std::uint64_t>(), id);
                   return {};
                 }))
    return *fault;
  std::optional<security::fernet::Key> key;
  if(auto fault = d::rows(raw, "SELECT envelope_json FROM " + prefix + "role_checkpoint_heads", [&](std::string value) -> std::optional<RoleHistoryFailure> {
       auto envelope = d::parse(value);
       if(!envelope) return RoleHistoryFailure{RoleHistoryCode::envelope};
       if(!key) {
         auto derived = d::checkpoint_key(root.string());
         if(auto* failure = std::get_if<RoleHistoryFailure>(&derived)) return *failure;
         key.emplace(std::get<security::fernet::Key>(std::move(derived)));
       }
       return d::checkpoint_bindings(std::move(*envelope), *key, out);
     }))
    return *fault;
  if(auto fault = d::rows(raw, "SELECT execution_spec_json FROM " + prefix + "role_assignments WHERE state NOT IN ('settled','cancelled')",
                          [&](std::string value) -> std::optional<RoleHistoryFailure> {
                            auto spec = d::parse(value);
                            if(!spec) return RoleHistoryFailure{RoleHistoryCode::schema};
                            d::endpoint_refs(*spec, out.bindings);
                            ++out.assignments;
                            return {};
                          }))
    return *fault;
  if(auto fault = d::rows(
         raw, "SELECT json_array(lease_resource_key,fencing_token,process_group_id) FROM " + prefix + "role_attempts WHERE process_group_id != 0",
         [&](std::string value) -> std::optional<RoleHistoryFailure> {
           auto row = d::parse(value);
           if(!row || !row->is_array() || row->size() != 3 || !(*row)[0].is_string() || !(*row)[1].is_number_unsigned() || !(*row)[2].is_number_unsigned())
             return RoleHistoryFailure{RoleHistoryCode::schema};
           auto group = (*row)[2].get<std::uint64_t>();
           if(!group || group > static_cast<std::uint64_t>(std::numeric_limits<pid_t>::max())) return RoleHistoryFailure{RoleHistoryCode::schema};
           auto id = static_cast<pid_t>(group);
           if(!exact_leases.contains({(*row)[0].get<std::string>(), (*row)[1].get<std::uint64_t>(), id})) out.groups.push_back({id, ""});
           return {};
         }))
    return *fault;
  if(auto fault = d::rows(raw,
                          "SELECT t.prompt_pack_ref_json FROM " + prefix + "role_attempts t JOIN " + prefix +
                              "role_assignments a ON a.assignment_id=t.assignment_id WHERE a.state NOT IN ('settled','cancelled')",
                          [&](std::string value) -> std::optional<RoleHistoryFailure> {
                            auto ref = d::parse(value);
                            if(!ref) return RoleHistoryFailure{RoleHistoryCode::artifact};
                            return d::artifact_bindings(role_root, std::move(*ref), out);
                          }))
    return *fault;
  if((code = sqlite3_exec(raw, "COMMIT", nullptr, nullptr, nullptr)) != SQLITE_OK) return RoleHistoryFailure{RoleHistoryCode::database, code};
  return out;
}
}
