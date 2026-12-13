#include "../bootstrap/review_image.hpp"
#include "sqlite_documents.hpp"
namespace {
using namespace pal::native_v1;
using namespace bootstrap;
namespace l3 = memory::l3_inventory;
namespace db = l3::detail;
using persistence::Descriptor;
constexpr auto directory_flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW;
template <class Read> ReviewBindingProof inspect(ReviewProviderSelection input, Read read) noexcept {
  ReviewBindingProof refused{ReviewBindingCode::refused, input.provider, input.generation, {}, false, "Physical Memory repository binding unavailable"};
  ReviewBindingProof unknown{ReviewBindingCode::unconfirmed, input.provider, input.generation, {}, false, "Physical Memory binding observation unconfirmed"};
  if(input.provider != "sqlite_vec_l3" || input.root.empty() || input.root.find('\0') != std::string::npos ||
     (!input.generation.empty() && !db::generation_name(input.generation)))
    return refused;
  auto observe = [&] { return l3::providers(input.root, Descriptor(::open(input.root.c_str(), directory_flags))); };
  auto first = observe();
  auto* selected = std::get_if<l3::ProviderSnapshot>(&first);
  if(!selected) return unknown;
  if(input.generation.empty()) {
    if(selected->provider == input.provider) return refused;
    return {ReviewBindingCode::complete, input.provider, {}, {}, false, {}};
  }
  if(selected->provider != input.provider || selected->generation != input.generation) return refused;
  Descriptor root(::open(input.root.c_str(), directory_flags));
  Descriptor memory(::openat(root.get(), "memory", directory_flags));
  Descriptor generations(::openat(memory.get(), "generations", directory_flags));
  Descriptor directory(::openat(generations.get(), input.generation.c_str(), directory_flags));
  if(!directory.valid()) return unknown;
  auto readers = db::regular(directory.get(), "readers.lock");
  if(!readers.valid() || ::flock(readers.get(), LOCK_SH | LOCK_NB)) return unknown;
  auto source = db::regular(directory.get(), "memory.sqlite3");
  if(!source.valid()) return unknown;
  auto opened = db::open_read(input.root + "/memory/generations/" + input.generation + "/memory.sqlite3", l3::Stage::generation);
  auto* connection = std::get_if<sqlite::Database>(&opened);
  if(!connection) return unknown;
  constexpr auto schema = "SELECT 1 FROM memory_facts LIMIT 0; SELECT 1 FROM memory_cases LIMIT 0; SELECT 1 FROM memory_batch_receipts LIMIT 0;";
  if(sqlite3_exec(connection->get(), schema, nullptr, nullptr, nullptr) != SQLITE_OK) return unknown;
  auto valid = read(connection->get());
  if(db::close_read(std::move(*connection)) || !valid) return unknown;
  auto second = observe();
  auto* current = std::get_if<l3::ProviderSnapshot>(&second);
  if(!current || !db::same_entry(root.get(), "memory", memory.get()) || !db::same_entry(memory.get(), "generations", generations.get()) ||
     !db::same_entry(generations.get(), input.generation.c_str(), directory.get()) || !db::same_entry(directory.get(), "readers.lock", readers.get()) ||
     !db::same_entry(directory.get(), "memory.sqlite3", source.get()))
    return unknown;
  for(auto* file : {&source, &readers, &directory, &generations, &memory, &root})
    if(file->close()) return unknown;
  if(current->provider != input.provider || current->generation != input.generation) return refused;
  return {ReviewBindingCode::complete, input.provider, input.generation, input.generation, true, {}};
}
ReviewBindingProof binding(ReviewProviderSelection input) noexcept {
  return inspect(std::move(input), [](sqlite3*) noexcept { return true; });
}
memory::recall::FacetReply exact(ReviewProviderSelection input, memory::recall::Query query) noexcept {
  memory::recall::FacetReply refused{false, input.provider, {}, {}, "Memory recall binding unavailable"};
  if(query.provider != input.provider || input.generation.empty() || query.mem_ref.empty()) return refused;
  std::optional<memory::recall::FacetReply> reply;
  auto proof = inspect(input, [&](sqlite3* data) noexcept {
    auto opened = db::open_read(input.root + "/memory/archive.sqlite3", l3::Stage::catalogue);
    auto* catalog = std::get_if<sqlite::Database>(&opened);
    if(!catalog) return false;
    auto head = db::committed_binding(catalog->get());
    auto* active = std::get_if<l3::ProviderSnapshot>(&head);
    if(active && active->generation == input.generation && active->provider == input.provider)
      reply = memory::documents::exact(data, catalog->get(), input.generation, std::move(query));
    return !db::close_read(std::move(*catalog)) && reply.has_value();
  });
  if(proof.code != ReviewBindingCode::complete || !proof.ready || !reply) return refused;
  return std::move(*reply);
}
constexpr ReviewImageV1 image{sizeof(ReviewImageV1), binding, exact};
}
extern "C" __attribute__((visibility("default"))) pal::native_v1::bootstrap::ReviewImageV1 const* pal_review_image_v1() noexcept { return &image; }
