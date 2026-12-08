#pragma once
#include "../persistence/io.hpp"
#include "l3_inventory_values.hpp"
#include "pal_native/json_tokens.hpp"
#include "pal_native/json_values.hpp"
#include "pal_native/runtime_config.hpp"
#include "pal_native/sqlite_helpers.hpp"
#include "pal_native/text_trim.hpp"
#include <openssl/evp.h>
#include <set>
#include <array>

namespace pal::native_v1::memory::l3_inventory {
using Json = ir::Json;

namespace detail {
inline bool generation_name(std::string_view value) {
  return !value.empty() && value.size() <= 255 &&
         std::ranges::all_of(value, [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-'; });
}
inline bool same_entry(int directory, char const* name, int fd) {
  struct stat a{}, b{};
  return ::fstat(fd, &a) == 0 && ::fstatat(directory, name, &b, AT_SYMLINK_NOFOLLOW) == 0 && a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}
inline p::Descriptor regular(int directory, char const* name) {
  p::Descriptor file(::openat(directory, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
  struct stat info{};
  if(!file.valid() || ::fstat(file.get(), &info) || !S_ISREG(info.st_mode)) return {};
  return file;
}
inline std::optional<std::string> text_column(sqlite3_stmt* stmt, int index) {
  auto column = sqlite::column_text(stmt, index);
  if(!column.valid || !column.value || !ir::valid_utf8(*column.value)) return {};
  return std::move(column.value);
}
inline std::variant<sqlite::Database, Fault> open_read(std::string path, Stage stage) {
  sqlite3* raw = nullptr;
  auto code = sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX, nullptr);
  sqlite::Database db(raw);
  if(code != SQLITE_OK) return Fault{stage, code};
  if((code = sqlite3_busy_timeout(raw, 0)) != SQLITE_OK || (code = sqlite3_exec(raw, "PRAGMA query_only=ON; BEGIN;", nullptr, nullptr, nullptr)) != SQLITE_OK)
    return Fault{stage, code};
  return db;
}
inline std::variant<std::string, Fault> committed(sqlite3* db) {
  sqlite3_stmt* raw = nullptr;
  auto code = sqlite3_prepare_v2(db,
                                 "SELECT h.generation_id,b.provider_id,g.published_at,g.retired_at,g.collected "
                                 "FROM memory_head h JOIN generations g ON g.generation_id=h.generation_id "
                                 "JOIN generation_bindings b ON b.generation_id=h.generation_id WHERE h.singleton=1",
                                 -1, &raw, nullptr);
  sqlite::Statement stmt(raw);
  if(code != SQLITE_OK) return Fault{Stage::catalogue, sqlite3_extended_errcode(db)};
  if((code = sqlite3_step(raw)) != SQLITE_ROW) return Fault{Stage::binding, code == SQLITE_DONE ? 0 : sqlite3_extended_errcode(db)};
  auto id = text_column(raw, 0), provider = text_column(raw, 1), published = text_column(raw, 2);
  if(!id || !generation_name(*id) || !provider || *provider != "sqlite_vec_l3" || !published || published->empty() ||
     sqlite3_column_type(raw, 3) != SQLITE_NULL || sqlite3_column_type(raw, 4) != SQLITE_INTEGER || sqlite3_column_int(raw, 4) != 0)
    return Fault{Stage::binding};
  if(sqlite3_step(raw) != SQLITE_DONE) return Fault{Stage::binding};
  return std::move(*id);
}
inline constexpr char active_condition[] = "(document_id IN (SELECT 'fact:' || fact_id FROM memory_facts WHERE lifecycle='active') OR "
                                           "document_id IN (SELECT 'case:' || case_id FROM memory_cases WHERE lifecycle='active'))";
inline std::variant<Inventory, Fault> inventory(sqlite3* db) {
  auto sql = std::string("WITH active_embeddings AS (SELECT index_status FROM memory_embeddings WHERE ") + active_condition +
             ") SELECT (SELECT count(*) FROM memory_facts WHERE lifecycle='active'),"
             "(SELECT count(*) FROM memory_cases WHERE lifecycle='active'),(SELECT count(*) FROM memory_topics),"
             "(SELECT count(*) FROM memory_embeddings),"
             "coalesce(sum(index_status='ready'),0),coalesce(sum(index_status='pending'),0),"
             "coalesce(sum(index_status='stale'),0),coalesce(sum(index_status='failed'),0) FROM active_embeddings";
  sqlite3_stmt* raw = nullptr;
  auto code = sqlite3_prepare_v2(db, sql.c_str(), -1, &raw, nullptr);
  sqlite::Statement stmt(raw);
  if(code != SQLITE_OK) return Fault{Stage::inventory, sqlite3_extended_errcode(db)};
  if((code = sqlite3_step(raw)) != SQLITE_ROW) return Fault{Stage::inventory, code};
  std::array<std::uint64_t, 8> counts{};
  for(int i = 0; i < 8; ++i) {
    if(sqlite3_column_type(raw, i) != SQLITE_INTEGER || sqlite3_column_int64(raw, i) < 0) return Fault{Stage::inventory};
    counts[i] = static_cast<std::uint64_t>(sqlite3_column_int64(raw, i));
  }
  if(sqlite3_step(raw) != SQLITE_DONE) return Fault{Stage::inventory, sqlite3_extended_errcode(db)};
  stmt.reset();
  Inventory out{counts[0], counts[1], counts[2], counts[3], counts[4], counts[5], counts[6], counts[7], {}};
  sql = std::string("SELECT embedding_id,document_id,embedding_kind,provider_id,model_name,last_error,updated_at FROM memory_embeddings "
                    "WHERE index_status='failed' AND ") +
        active_condition + " ORDER BY updated_at DESC,embedding_id DESC LIMIT 5";
  raw = nullptr;
  code = sqlite3_prepare_v2(db, sql.c_str(), -1, &raw, nullptr);
  stmt.reset(raw);
  if(code != SQLITE_OK) return Fault{Stage::inventory, sqlite3_extended_errcode(db)};
  while((code = sqlite3_step(raw)) == SQLITE_ROW) {
    std::array<std::optional<std::string>, 7> fields;
    for(int i = 0; i < 7; ++i) {
      auto value = sqlite::column_text(raw, i);
      if(!value.valid || (!value.value && i != 5) || (value.value && !ir::valid_utf8(*value.value))) return Fault{Stage::inventory};
      fields[i] = std::move(value.value);
    }
    out.recent.push_back({std::move(*fields[0]), std::move(*fields[1]), std::move(*fields[2]), std::move(*fields[3]), std::move(*fields[4]),
                          std::move(fields[5]), std::move(*fields[6])});
  }
  if(code != SQLITE_DONE) return Fault{Stage::inventory, sqlite3_extended_errcode(db)};
  return out;
}
inline std::variant<std::string, Fault> migration(int memory_dir) {
  constexpr char name[] = "embedding-migration.json";
  constexpr std::size_t limit = 16 * 1024 * 1024;
  p::Descriptor file(::openat(memory_dir, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
  if(!file.valid())
    return errno == ENOENT ? std::variant<std::string, Fault>(std::string("{}")) : std::variant<std::string, Fault>(Fault{Stage::migration, 0, errno});
  struct stat info{};
  if(::fstat(file.get(), &info) || !S_ISREG(info.st_mode) || info.st_size < 0 || static_cast<std::uint64_t>(info.st_size) > limit)
    return Fault{Stage::migration};
  std::string data;
  data.reserve(static_cast<std::size_t>(info.st_size));
  char buffer[4096];
  for(;;) {
    auto n = ::read(file.get(), buffer, sizeof(buffer));
    if(n < 0 && errno == EINTR) continue;
    if(n < 0 || static_cast<std::size_t>(n) > limit - data.size()) return Fault{Stage::migration, 0, errno};
    if(!n) break;
    data.append(buffer, static_cast<std::size_t>(n));
  }
  if(!same_entry(memory_dir, name, file.get())) return Fault{Stage::migration, 0, ESTALE};
  if(auto error = file.close()) return Fault{Stage::close, 0, error};
  auto parsed = ir::split_json_object_strict(data);
  auto* values = std::get_if<ir::JsonObjectMembers>(&parsed);
  if(!values) return Fault{Stage::migration};
  // Existing public journal projection. Preserve exact raw JSON, including
  // arbitrary-width numbers, without returning private journal fields.
  constexpr std::string_view keys[] = {"run_id",    "stage", "source_generation", "candidate_generation", "target_identity", "refreshed",
                                       "inventory", "error", "verification",      "model_digest",         "remote_only"};
  std::string output = "{";
  for(auto& member : *values) {
    if(std::ranges::find(keys, member.key) == std::end(keys)) continue;
    if(output.size() != 1) output += ',';
    output += Json(member.key).dump() + ':' + member.value;
  }
  output += '}';
  return output;
}
inline std::string normalize_url(std::string value) {
  value = text::strip(std::move(value));
  while(value.ends_with('/')) value.pop_back();
  if(!value.empty() && value.find("://") == value.npos) value = "http://" + value;
  return value;
}
// Legacy fingerprint uses Python's ASCII JSON array spelling and comma-space
// separators. These are configuration facts only; there is no provider I/O.
inline std::string python_array(Json value) {
  std::string result = "[";
  for(auto const& item : value) {
    if(result.size() != 1) result += ", ";
    result += item.is_array() ? python_array(item) : item.dump(-1, ' ', true);
  }
  return result + ']';
}
inline std::optional<std::string> digest(Json value) {
  if(ir::validate_wire_json(value)) return {};
  auto bytes = python_array(std::move(value));
  p::Hash hash{};
  unsigned length = 0;
  if(EVP_Digest(bytes.data(), bytes.size(), hash.data(), &length, EVP_sha256(), nullptr) != 1 || length != hash.size()) return {};
  return p::hex(hash);
}
inline std::optional<EmbeddingIdentity> identity(config::RuntimeConfig config) {
  constexpr std::string_view local_id = "ollama_local_embedding";
  auto model = config.embedding_ollama_model_name.empty() ? "bge-m3" : std::move(config.embedding_ollama_model_name);
  std::optional<std::string> revision;
  if(!config.embedding_model_revision.empty()) revision = std::move(config.embedding_model_revision);
  auto revision_json = revision ? Json(*revision) : Json(nullptr);
  auto processing = std::move(config.embedding_text_processing_version);
  auto local = normalize_url(config.embedding_ollama_local_base_url.empty() ? "http://127.0.0.1:11434" : std::move(config.embedding_ollama_local_base_url));
  auto fingerprint = digest(Json::array({local_id, model, local, revision_json, processing}));
  if(!fingerprint) return {};
  Json remote = Json::array();
  std::set<std::string, std::less<>> seen;
  for(auto& value : config.embedding_ollama_remote_base_urls) {
    auto url = normalize_url(std::move(value));
    if(url.empty() || !seen.insert(url).second) continue;
    auto next = digest(Json::array({"ollama_remote_embedding_" + std::to_string(remote.size() + 1), model, std::move(url), revision_json, processing}));
    if(!next) return {};
    remote.push_back(std::move(*next));
  }
  if(!remote.empty()) {
    remote.push_back(std::move(*fingerprint));
    fingerprint = digest(Json::array({local_id, model, revision_json, processing, std::move(remote)}));
    if(!fingerprint) return {};
  }
  return EmbeddingIdentity{std::string(local_id), std::move(model), std::move(revision), std::move(processing), std::move(*fingerprint)};
}
inline std::optional<Fault> close_read(sqlite::Database db) {
  auto code = sqlite3_exec(db.get(), "COMMIT", nullptr, nullptr, nullptr);
  if(code != SQLITE_OK) return Fault{Stage::close, code};
  auto* raw = db.release();
  if((code = sqlite3_close(raw)) != SQLITE_OK) {
    sqlite3_close_v2(raw);
    return Fault{Stage::close, code};
  }
  return {};
}
}
// Provider roster observation does not read generation contents, embedding
// vectors or migration reports. It needs only the committed binding.
inline Outcome providers(std::string root, p::Descriptor directory) {
  p::Descriptor memory(::openat(directory.get(), "memory", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
  if(!memory.valid()) return Fault{Stage::catalogue, 0, errno};
  auto catalog_file = detail::regular(memory.get(), "archive.sqlite3");
  if(!catalog_file.valid()) return Fault{Stage::catalogue};
  auto opened = detail::open_read(root + "/memory/archive.sqlite3", Stage::catalogue);
  if(auto* fault = std::get_if<Fault>(&opened)) return *fault;
  auto db = std::get<sqlite::Database>(std::move(opened));
  auto binding = detail::committed(db.get());
  if(auto* fault = std::get_if<Fault>(&binding)) return *fault;
  if(!detail::same_entry(directory.get(), "memory", memory.get()) || !detail::same_entry(memory.get(), "archive.sqlite3", catalog_file.get()))
    return Fault{Stage::catalogue, 0, ESTALE};
  if(auto fault = detail::close_read(std::move(db))) return *fault;
  for(auto* fd : {&catalog_file, &memory, &directory})
    if(auto error = fd->close()) return Fault{Stage::close, 0, error};
  return ProviderSnapshot{std::get<std::string>(std::move(binding))};
}
// The supplied root descriptor is a scoped capability from the exact
// host or offline runtime lease. The committed catalogue read transaction and
// shared generation-reader lock both stay alive through the snapshot.
inline Outcome inspect(std::string root, p::Descriptor directory, config::RuntimeConfig config) {
  p::Descriptor memory(::openat(directory.get(), "memory", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
  if(!memory.valid()) return Fault{Stage::catalogue, 0, errno};
  auto catalog_file = detail::regular(memory.get(), "archive.sqlite3");
  if(!catalog_file.valid()) return Fault{Stage::catalogue};
  auto catalogue = detail::open_read(root + "/memory/archive.sqlite3", Stage::catalogue);
  if(auto* fault = std::get_if<Fault>(&catalogue)) return *fault;
  auto db = std::get<sqlite::Database>(std::move(catalogue));
  auto binding = detail::committed(db.get());
  if(auto* fault = std::get_if<Fault>(&binding)) return *fault;
  auto generation = std::get<std::string>(std::move(binding));
  p::Descriptor generations(::openat(memory.get(), "generations", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
  if(!generations.valid()) return Fault{Stage::generation, 0, errno};
  p::Descriptor selected(::openat(generations.get(), generation.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
  if(!selected.valid()) return Fault{Stage::generation, 0, errno};
  auto readers = detail::regular(selected.get(), "readers.lock");
  if(!readers.valid()) return Fault{Stage::readers};
  if(::flock(readers.get(), LOCK_SH | LOCK_NB)) return Fault{Stage::readers, 0, errno};
  auto source = detail::regular(selected.get(), "memory.sqlite3");
  if(!source.valid()) return Fault{Stage::generation};
  auto opened = detail::open_read(root + "/memory/generations/" + generation + "/memory.sqlite3", Stage::generation);
  if(auto* fault = std::get_if<Fault>(&opened)) return *fault;
  auto data = std::get<sqlite::Database>(std::move(opened));
  auto counts = detail::inventory(data.get());
  if(auto* fault = std::get_if<Fault>(&counts)) return *fault;
  auto journal = detail::migration(memory.get());
  if(auto* fault = std::get_if<Fault>(&journal)) return *fault;
  auto identity = detail::identity(std::move(config));
  if(!identity) return Fault{Stage::identity};
  if(!detail::same_entry(directory.get(), "memory", memory.get()) || !detail::same_entry(memory.get(), "archive.sqlite3", catalog_file.get()) ||
     !detail::same_entry(memory.get(), "generations", generations.get()) || !detail::same_entry(generations.get(), generation.c_str(), selected.get()) ||
     !detail::same_entry(selected.get(), "readers.lock", readers.get()) || !detail::same_entry(selected.get(), "memory.sqlite3", source.get()))
    return Fault{Stage::generation, 0, ESTALE};
  if(auto fault = detail::close_read(std::move(data))) return *fault;
  if(auto fault = detail::close_read(std::move(db))) return *fault;
  for(auto* fd : {&source, &readers, &selected, &generations, &catalog_file, &memory, &directory})
    if(auto error = fd->close()) return Fault{Stage::close, 0, error};
  return Snapshot{std::move(generation), std::get<Inventory>(std::move(counts)), std::move(*identity), std::get<std::string>(std::move(journal))};
}
}
