#pragma once
#include "l3_inventory.hpp"
#include "memory_swap_store.hpp"

namespace pal::native_v1::memory::l3_inventory {
// Local status uses the same durable job decoder and one read transaction
// for the row, head and provider. No migration owner is started.
inline Outcome swap_status(std::string root, p::Descriptor directory, SwapStatusQuery query) {
  if(!catalogue::detail::identifier(query.job_id)) return Fault{Stage::swap_job, SQLITE_MISUSE};
  p::Descriptor memory(::openat(directory.get(), "memory", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
  if(!memory.valid()) return Fault{Stage::catalogue, 0, errno};
  auto catalog_file = detail::regular(memory.get(), "archive.sqlite3");
  if(!catalog_file.valid()) return Fault{Stage::catalogue};
  auto opened = detail::open_read(root + "/memory/archive.sqlite3", Stage::catalogue);
  if(auto* fault = std::get_if<Fault>(&opened)) return *fault;
  auto db = std::get<sqlite::Database>(std::move(opened));
  auto binding = detail::committed(db.get());
  if(auto* fault = std::get_if<Fault>(&binding)) return *fault;
  auto loaded = swap::detail::read_job(db.get(), std::move(query.job_id), true);
  if(auto* error = std::get_if<int>(&loaded)) return Fault{Stage::swap_job, *error};
  auto job = std::get<std::optional<swap::detail::Job>>(std::move(loaded));
  if(!job) return Fault{Stage::swap_job, SQLITE_NOTFOUND};
  // The configuration response uses bounded MsgPack scalars. Refuse
  // out-of-range integer lexemes instead of silently rounding them.
  struct ExactNumbers final : ir::JsonTokenSink {
    bool refused = false;
    bool null() override { return true; }
    bool boolean(bool) override { return true; }
    bool number_integer(number_integer_t) override { return true; }
    bool number_unsigned(number_unsigned_t) override { return true; }
    bool number_float(number_float_t, string_t const& lexical) override {
      refused = lexical.find_first_of(".eE") == lexical.npos;
      return !refused;
    }
    bool string(string_t&) override { return true; }
    bool start_object(std::size_t) override { return true; }
    bool key(string_t&) override { return true; }
    bool end_object() override { return true; }
    bool start_array(std::size_t) override { return true; }
    bool end_array() override { return true; }
    ir::Status error() const noexcept override {
      if(refused) return ir::Error{ir::ErrorKind::schema, "memory job number exceeds local presentation range"};
      return {};
    }
  } exact;
  if(!std::holds_alternative<ir::JsonObjectMembers>(ir::split_json_object_strict(job->original)) || ir::scan_json(job->original, exact))
    return Fault{Stage::swap_job, SQLITE_CORRUPT};
  auto generation = std::get<std::string>(std::move(binding));
  auto activated = generation == job->candidate;
  auto failed = !job->value["error"].get_ref<std::string const&>().empty();
  if(!detail::same_entry(directory.get(), "memory", memory.get()) || !detail::same_entry(memory.get(), "archive.sqlite3", catalog_file.get()))
    return Fault{Stage::catalogue, 0, ESTALE};
  if(auto fault = detail::close_read(std::move(db))) return *fault;
  for(auto* fd : {&catalog_file, &memory, &directory})
    if(auto error = fd->close()) return Fault{Stage::close, 0, error};
  return SwapStatusSnapshot{std::move(job->original), std::move(generation), "sqlite_vec_l3", activated, failed};
}
}
