#include "pal_native/archive_outbox.hpp"
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <source_location>
#include <unistd.h>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Archive outbox driver must compile without exceptions
#endif
using namespace pal::native_v1::persistence::archive_outbox;
namespace fs = std::filesystem;
void check(bool value, std::source_location where = std::source_location::current()) {
  if(!value) {
    std::cerr << "archive outbox contract failed at line " << where.line() << '\n';
    std::abort();
  }
}
struct Fixture {
  std::string root;
  Fixture() {
    char pattern[] = "/tmp/pal-archive-outbox-XXXXXX";
    auto* value = ::mkdtemp(pattern);
    check(value);
    root = value;
  }
  ~Fixture() {
    std::error_code ec;
    fs::remove_all(root, ec);
  }
  fs::path directory() const { return fs::path(root) / "data/core/history-outbox"; }
};
int main() {
  Fixture fixture;
  auto empty = inventory(fixture.root);
  check(empty.receipt.code == Code::ok && empty.names.empty() && !fs::exists(fixture.directory()));
  Owner invalid(fixture.root, {1, 2});
  check(invalid.status().code == Code::invalid && invalid.read_all().receipt.code == Code::invalid);
  Owner owner(fixture.root, std::vector<unsigned char>(32, 0));
  check(owner.status().code == Code::ok && owner.read_all().records.empty());
  auto first = owner.write({"archive-1", "{\"body\":\"private fixture\"}", 123});
  check(first.code == Code::ok && first.extent == Extent::committed);
  auto names = inventory(fixture.root);
  check(names.receipt.code == Code::ok && names.names.size() == 1);
  auto name = names.names.front();
  check(exists({fixture.root, name}).code == Code::ok);
  auto on_disk = fixture.directory() / name;
  std::ifstream disk(on_disk, std::ios::binary);
  std::string raw{std::istreambuf_iterator<char>(disk), std::istreambuf_iterator<char>()};
  check(raw.find("private fixture") == raw.npos);
  auto read = owner.read(name);
  check(read.receipt.code == Code::ok && read.records.size() == 1 && read.records.front().plaintext == "{\"body\":\"private fixture\"}");
  Owner wrong(fixture.root, std::vector<unsigned char>(32, 1));
  check(wrong.read(name).receipt.code == Code::authentication && wrong.read_all().records.empty());
  check(owner.write({"archive-1", "{\"state\":\"pending\"}", 124}).extent == Extent::committed);
  check(owner.read_all().records.front().plaintext == "{\"state\":\"pending\"}");
  check(synchronize(fixture.root).extent == Extent::committed);
  // Malformed extra record blocks the entire inventory instead of returning
  // a partial authenticated set to the reconciliation authorizer.
  {
    std::ofstream out(fixture.directory() / "bad.json");
    out << "{}";
  }
  check(inventory(fixture.root).names.size() == 2);
  auto refused = owner.read_all();
  check(refused.receipt.code == Code::invalid && refused.records.empty());
  std::error_code ec;
  fs::remove(fixture.directory() / "bad.json", ec);
  check(!ec && retire({fixture.root, name}).extent == Extent::committed);
  check(exists({fixture.root, name}).code == Code::missing && owner.read(name).receipt.code == Code::missing);
  check(inventory(fixture.root).names.empty());
  namespace range = pal::native_v1::persistence::archive_range;
  Fixture tasks;
  Owner ledger(tasks.root, std::vector<unsigned char>(32, 0));
  std::string raw_task =
      R"({"operation_id":"task","state":"committed","range_version":1,"range_task_version":1,"opaque":{"huge":1267650600228229401496703205376,"text":"escaped \" string"}})";
  auto prepared = raw_task;
  prepared.replace(prepared.find("committed"), 9, "prepared");
  auto base1 = range::probe({tasks.root, "2000-01-01"});
  auto base2 = range::probe({tasks.root, "2000-01-02"});
  check(base1.code == range::Code::ok && base2.code == range::Code::ok);
  Task task{"task",
            prepared,
            "2000-01-03T00:00:00+00:00",
            124,
            {{"2000-01-01", base1.boundary, "b640e840b19d378660b32fb51ae18d67dccb4a8596a29e7bd72c1b2ae5928f41", "first\n"},
             {"2000-01-02", base2.boundary, "480c2336b410f1ad5f8bf1b28944490255804b65350c527787e74ebdd511e3a4", "second\n"}}};
  check(ledger.write({"task", prepared, 123}).extent == Extent::committed);
  check(ledger.complete(task).stage == TaskStage::admission);
  check(ledger.write({"task", raw_task, 123}).extent == Extent::committed);
  check(ledger.complete(task).outbox.code == Code::stale);
  task.expected = raw_task;
  auto bad = task;
  bad.partitions[1].digest = std::string(64, 'a');
  auto invalid_task = ledger.complete(std::move(bad));
  check(invalid_task.stage == TaskStage::validation && invalid_task.ranges.index == 1);
  check(ledger.read_all().records.front().plaintext == raw_task);
  auto obstruction = fs::path(tasks.root) / "data/core/history-archive-cursors/2000-01-02.json";
  check(fs::create_directories(obstruction, ec) && !ec);
  auto interrupted = ledger.complete(task);
  check(interrupted.stage == TaskStage::publish && interrupted.ranges.stage == range::BatchStage::cursor && interrupted.ranges.joined.size() == 1 &&
        interrupted.ranges.refusal.extent == range::Extent::committed);
  auto pending = ledger.read_all();
  check(pending.records.size() == 1);
  auto persisted = pending.records.front().plaintext;
  check(persisted.starts_with(raw_task.substr(0, raw_task.size() - 1) + ",\"range_plan\":"));
  check(ledger.complete(task).outbox.code == Code::stale);
  task.expected = persisted;
  auto altered = task;
  altered.recorded_at += "x";
  check(ledger.complete(std::move(altered)).stage == TaskStage::admission);
  check(fs::remove(obstruction, ec) && !ec);
  auto completed = ledger.complete(std::move(task));
  check(completed.stage == TaskStage::complete && completed.outbox.extent == Extent::committed && completed.ranges.joined.size() == 2 &&
        completed.ranges.joined[0].written == 0 && completed.ranges.joined[1].written == 0);
  check(ledger.read_all().records.empty());
  for(auto day : {"2000-01-01", "2000-01-02"}) {
    std::ifstream in(fs::path(tasks.root) / "data/conversation-history" / (std::string(day) + ".jsonl"));
    std::string content{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    check(content == (day == std::string_view("2000-01-01") ? "first\n" : "second\n"));
  }
  Fixture daily;
  Owner daily_owner(daily.root, std::vector<unsigned char>(32, 0));
  std::string daily_raw = R"({"operation_id":"daily","state":"committed","range_version":1,"range_task_version":1,"timezone":"UTC"})";
  check(daily_owner.write({"daily", daily_raw, 123}).extent == Extent::committed);
  auto day_base = range::probe({daily.root, "2001-01-01"}).boundary;
  DailyTask date_task{"daily", daily_raw, "2001-01-02T00:00:00+00:00", "UTC", 124, {{"2001-01-01", day_base, "{\"text\":\"hello\"}\n"}}};
  auto wrong_zone = date_task;
  wrong_zone.timezone = "Europe/Paris";
  check(daily_owner.complete_daily(std::move(wrong_zone)).receipt.stage == TaskStage::admission);
  auto cursor = fs::path(daily.root) / "data/core/history-archive-cursors/2001-01-01.json";
  check(fs::create_directories(cursor, ec) && !ec);
  auto failed = daily_owner.complete_daily(date_task);
  check(failed.receipt.stage == TaskStage::publish && failed.proofs.size() == 1 && failed.proofs[0].base == day_base);
  date_task.expected = daily_owner.read_all().records.front().plaintext;
  date_task.recorded_at = "2001-01-04T00:00:00+00:00";
  date_task.partitions.front().fresh_base.reset();
  auto changed_body = date_task;
  changed_body.partitions.front().rows = "{\"text\":\"different\"}\n";
  check(daily_owner.complete_daily(std::move(changed_body)).receipt.stage == TaskStage::admission);
  check(fs::remove(cursor, ec) && !ec);
  auto done = daily_owner.complete_daily(std::move(date_task));
  check(done.receipt.stage == TaskStage::complete && done.proofs.size() == 1 && done.proofs[0].digest == failed.proofs[0].digest &&
        done.receipt.ranges.joined[0].written == 0);
  std::ifstream daily_file(fs::path(daily.root) / "data/conversation-history/2001-01-01.jsonl");
  std::string daily_content{std::istreambuf_iterator<char>(daily_file), std::istreambuf_iterator<char>()};
  check(daily_content ==
        "{\"date\":\"2001-01-01\",\"kind\":\"daily_dialogue\",\"recorded_at\":\"2001-01-02T00:00:00+00:00\",\"redaction\":\"recognizable_credentials\","
        "\"schema_version\":2,\"timezone\":\"UTC\",\"type\":\"header\"}\n{\"text\":\"hello\"}\n");
  check(daily_owner.read_all().records.empty());
  return 0;
}
