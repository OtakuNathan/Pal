#include "pal_native/archive_outbox.hpp"
#include "pal_native/archive_reference.hpp"
#include <cstdlib>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <openssl/sha.h>
#include <source_location>
#include <unistd.h>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Archive outbox driver must compile without exceptions
#endif
using namespace pal::native_v1::persistence::archive_outbox;
namespace fs = std::filesystem;
void check(bool value, std::source_location where = std::source_location::current()) {
    if (!value) {
        std::cerr << "archive outbox contract failed at line " << where.line() << '\n';
        std::abort();
    }
}
std::string fingerprint(std::string_view value) {
    unsigned char digest[SHA256_DIGEST_LENGTH];
    check(SHA256(reinterpret_cast<unsigned char const*>(value.data()), value.size(), digest) !=
          nullptr);
    std::string result;
    for (auto byte : digest) {
        result.push_back("0123456789abcdef"[byte >> 4]);
        result.push_back("0123456789abcdef"[byte & 15]);
    }
    return result;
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
    fs::path directory() const {
        return fs::path(root) / "data/core/history-outbox";
    }
};
int main() {
    {
        namespace reference = pal::native_v1::persistence::archive_reference;
        Fixture prepared_fixture;
        Owner receiver(prepared_fixture.root, true);
        using Json = nlohmann::ordered_json;
        auto rows = Json::array({{{"type", "message"},
                                  {"role", "user"},
                                  {"turn_id", "turn"},
                                  {"message_id", "message"},
                                  {"timestamp", "2000-01-01T00:00:00+00:00"},
                                  {"text", "visible"},
                                  {"redacted", false}}});
        auto request = reference::Request{"reference", "incarnation", "stamp", "America/New_York",
                                          prepared_fixture.root + "/data/conversation-history"};
        auto prepared = reference::prepare(request, rows);
        check(prepared.code == reference::Code::ok && prepared.batch.has_value());
        auto header = Json::parse(prepared.header, nullptr, false);
        check(header["record_count"] == 1 &&
              header["ranges"][0]["path"] == request.directory + "/1999-12-31.jsonl");
        check(inventory(prepared_fixture.root).names.empty());
        check(receiver.stage_prepared({*prepared.batch, true}).extent == Extent::committed);
        check(receiver.stage_prepared({*prepared.batch, true}).extent == Extent::committed);
        auto names = inventory(prepared_fixture.root).names;
        check(names.size() == 1);
        auto stored =
            Json::parse(receiver.read(names.front()).records.front().plaintext, nullptr, false);
        check(stored["records"][0]["archive_op_id"] == "reference" &&
              stored["records"][0]["conversation_id"] == "incarnation");
        auto reset = reference::prepare_reset({"reset-opaque", "incarnation", "UTC"}, rows);
        check(reset.code == reference::Code::ok && reset.batch.has_value() &&
              reset.legacy_rows.empty());
        check(receiver.stage_prepared({*reset.batch, true}).extent == Extent::committed);
        check(receiver.stage_prepared({*reset.batch, true}).extent == Extent::committed);
        auto reset_record = Json::parse(
            receiver.read(fingerprint("reset-opaque") + ".json").records.front().plaintext, nullptr,
            false);
        check(reset_record["kind"] == "reset" &&
              reset_record["source_incarnation"] == "incarnation" &&
              !reset_record.contains("source_stamp") &&
              reset_record["records"][0]["archive_op_id"] == "reset-opaque");
        request.timezone = "Invalid/Zone";
        check(reference::prepare(request, rows).code == reference::Code::invalid_zone);
        rows[0]["timestamp"] = 2;
        auto legacy_reset = reference::prepare_reset({"reset-legacy", "incarnation", "UTC"}, rows);
        check(legacy_reset.code == reference::Code::legacy_comparison && !legacy_reset.batch &&
              !legacy_reset.legacy_rows.empty());
        check(reference::prepare(request, std::move(rows)).code ==
              reference::Code::legacy_comparison);
    }
    Fixture fixture;
    auto empty = inventory(fixture.root);
    check(empty.receipt.code == Code::ok && empty.names.empty() &&
          !fs::exists(fixture.directory()));
    Owner invalid(fixture.root, {1, 2});
    check(invalid.status().code == Code::invalid &&
          invalid.read_all().receipt.code == Code::invalid);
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
    check(read.receipt.code == Code::ok && read.records.size() == 1 &&
          read.records.front().plaintext == "{\"body\":\"private fixture\"}");
    Owner wrong(fixture.root, std::vector<unsigned char>(32, 1));
    check(wrong.read(name).receipt.code == Code::authentication &&
          wrong.read_all().records.empty());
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
    check(exists({fixture.root, name}).code == Code::missing &&
          owner.read(name).receipt.code == Code::missing);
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
              {{"2000-01-01", base1.boundary,
                "b640e840b19d378660b32fb51ae18d67dccb4a8596a29e7bd72c1b2ae5928f41", "first\n"},
               {"2000-01-02", base2.boundary,
                "480c2336b410f1ad5f8bf1b28944490255804b65350c527787e74ebdd511e3a4", "second\n"}}};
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
    check(interrupted.stage == TaskStage::publish &&
          interrupted.ranges.stage == range::BatchStage::cursor &&
          interrupted.ranges.joined.size() == 1 &&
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
    check(completed.stage == TaskStage::complete && completed.outbox.extent == Extent::committed &&
          completed.ranges.joined.size() == 2 && completed.ranges.joined[0].written == 0 &&
          completed.ranges.joined[1].written == 0);
    check(ledger.read_all().records.empty());
    for (auto day : {"2000-01-01", "2000-01-02"}) {
        std::ifstream in(fs::path(tasks.root) / "data/conversation-history" /
                         (std::string(day) + ".jsonl"));
        std::string content{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        check(content == (day == std::string_view("2000-01-01") ? "first\n" : "second\n"));
    }
    Fixture daily;
    Owner daily_owner(daily.root, std::vector<unsigned char>(32, 0));
    std::string daily_raw =
        R"({"operation_id":"daily","state":"committed","range_version":1,"range_task_version":1,"timezone":"UTC"})";
    check(daily_owner.write({"daily", daily_raw, 123}).extent == Extent::committed);
    auto day_base = range::probe({daily.root, "2001-01-01"}).boundary;
    DailyTask date_task{"daily", daily_raw, "2001-01-02T00:00:00+00:00",
                        "UTC",   124,       {{"2001-01-01", day_base, "{\"text\":\"hello\"}\n"}}};
    auto wrong_zone = date_task;
    wrong_zone.timezone = "Europe/Paris";
    check(daily_owner.complete_daily(std::move(wrong_zone)).receipt.stage == TaskStage::admission);
    auto cursor = fs::path(daily.root) / "data/core/history-archive-cursors/2001-01-01.json";
    check(fs::create_directories(cursor, ec) && !ec);
    auto failed = daily_owner.complete_daily(date_task);
    check(failed.receipt.stage == TaskStage::publish && failed.proofs.size() == 1 &&
          failed.proofs[0].base == day_base);
    date_task.expected = daily_owner.read_all().records.front().plaintext;
    date_task.recorded_at = "2001-01-04T00:00:00+00:00";
    date_task.partitions.front().fresh_base.reset();
    auto changed_body = date_task;
    changed_body.partitions.front().rows = "{\"text\":\"different\"}\n";
    check(daily_owner.complete_daily(std::move(changed_body)).receipt.stage ==
          TaskStage::admission);
    check(fs::remove(cursor, ec) && !ec);
    auto done = daily_owner.complete_daily(std::move(date_task));
    check(done.receipt.stage == TaskStage::complete && done.proofs.size() == 1 &&
          done.proofs[0].digest == failed.proofs[0].digest &&
          done.receipt.ranges.joined[0].written == 0);
    std::ifstream daily_file(fs::path(daily.root) / "data/conversation-history/2001-01-01.jsonl");
    std::string daily_content{std::istreambuf_iterator<char>(daily_file),
                              std::istreambuf_iterator<char>()};
    // New daily headers must hash to the same bytes as the portable writer.
    check(
        daily_content ==
        "{\"date\":\"2001-01-01\",\"kind\":\"daily_dialogue\",\"recorded_at\":\"2001-01-02T00:00:00+00:00\","
        "\"redaction\":\"recognizable_credentials\",\"schema_version\":2,\"timezone\":\"UTC\",\"type\":\"header\"}\n{\"text\":\"hello\"}\n");
    check(daily_owner.read_all().records.empty());
    Fixture calendar;
    Owner calendar_owner(calendar.root, std::vector<unsigned char>(32, 0));
    std::string row_a =
        R"({"conversation_id":"inc","message_id":"a","text":{"huge":1267650600228229401496703205376,"escaped":"a\n\"b"},"timestamp":"2002-01-01T12:00:00Z","type":"message"})";
    std::string row_b =
        R"({"conversation_id":"inc","message_id":"b","text":["{[]}",null],"timestamp":"2002-01-02T12:00:00Z","type":"message"})";
    std::string row_c =
        R"({"conversation_id":"inc","message_id":"c","text":"last","timestamp":"2002-01-01T13:00:00Z","type":"message"})";
    std::string prefix =
        R"({"operation_id":"calendar","state":"committed","source_incarnation":"inc","range_version":1,"range_task_version":1,"timezone":"UTC","records":[)";
    auto calendar_raw = prefix + row_a + "," + row_b + "," + row_c + "]}";
    check(calendar_owner.write({"calendar", calendar_raw, 123}).extent == Extent::committed);
    CalendarTask calendar_task{"calendar", fingerprint(calendar_raw)};
    // A versioned task cannot publish without the actual adopted layout.
    check(calendar_owner.complete_calendar(calendar_task).receipt.stage == TaskStage::admission);
    {
        std::ofstream out(fs::path(calendar.root) / "data/core/history-layout.json");
        out << R"({"schema_version":1,"phase":"done"})";
    }
    auto wrong_calendar_zone = calendar_raw;
    auto zone_pos = wrong_calendar_zone.find("\"timezone\":\"UTC\"");
    wrong_calendar_zone.replace(zone_pos, std::string("\"timezone\":\"UTC\"").size(),
                                "\"timezone\":\"No/Such/Zone\"");
    check(calendar_owner.write({"calendar", wrong_calendar_zone, 123}).extent == Extent::committed);
    auto zone_refusal =
        calendar_owner.complete_calendar({"calendar", fingerprint(wrong_calendar_zone)});
    check(zone_refusal.receipt.stage == TaskStage::calendar &&
          zone_refusal.receipt.outbox.code == Code::invalid_timezone);
    check(calendar_owner.write({"calendar", calendar_raw, 123}).extent == Extent::committed);
    auto duplicate = prefix + row_a + "," + row_b + "," + row_a + "]}";
    check(calendar_owner.write({"calendar", duplicate, 123}).extent == Extent::committed);
    auto duplicate_task = calendar_task;
    duplicate_task.expected_digest = fingerprint(duplicate);
    check(calendar_owner.complete_calendar(std::move(duplicate_task)).receipt.stage ==
          TaskStage::admission);
    check(calendar_owner.write({"calendar", calendar_raw, 123}).extent == Extent::committed);
    auto bad_source = calendar_raw;
    auto source_pos = bad_source.find("\"conversation_id\":\"inc\"");
    check(source_pos != std::string::npos);
    bad_source.replace(source_pos, std::string("\"conversation_id\":\"inc\"").size(),
                       "\"conversation_id\":\"other\"");
    check(calendar_owner.write({"calendar", bad_source, 123}).extent == Extent::committed);
    auto bad_source_task = calendar_task;
    bad_source_task.expected_digest = fingerprint(bad_source);
    check(calendar_owner.complete_calendar(std::move(bad_source_task)).receipt.stage ==
          TaskStage::admission);
    check(calendar_owner.write({"calendar", calendar_raw, 123}).extent == Extent::committed);
    check(calendar_owner.read_all().records.front().plaintext == calendar_raw);
    check(!fs::exists(fs::path(calendar.root) / "data/conversation-history"));
    auto calendar_result = calendar_owner.complete_calendar(std::move(calendar_task));
    check(calendar_result.receipt.stage == TaskStage::complete &&
          calendar_result.proofs.size() == 2);
    for (auto day : {"2002-01-01", "2002-01-02"}) {
        std::ifstream in(fs::path(calendar.root) / "data/conversation-history" /
                         (std::string(day) + ".jsonl"));
        std::string header, content;
        std::getline(in, header);
        content.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        check(content ==
              (day == std::string_view("2002-01-01") ? row_a + "\n" + row_c + "\n" : row_b + "\n"));
    }
    auto empty_raw = prefix + "]}";
    check(calendar_owner.write({"calendar", empty_raw, 123}).extent == Extent::committed);
    auto empty_task = calendar_owner.complete_calendar({"calendar", fingerprint(empty_raw)});
    check(empty_task.receipt.stage == TaskStage::complete && empty_task.proofs.empty() &&
          calendar_owner.read_all().records.empty());
    Fixture authority;
    Owner authority_owner(authority.root, std::vector<unsigned char>(32, 0));
    std::string prepared_raw =
        R"({"kind":"compact","operation_id":"auth","state":"prepared","source_incarnation":"inc","timezone":"UTC","range_version":1,"range_task_version":1,"records":[{"type":"message","conversation_id":"inc","message_id":"row","timestamp":"2003-01-01T00:00:00+00:00","opaque":{"integer":1267650600228229401496703205376,"flag":NaN}}]})";
    check(authority_owner.write({"auth", prepared_raw, 123}).extent == Extent::committed);
    auto checkpoint = Checkpoint{"inc", {}, {"auth"}};
    auto classified = authority_owner.classify(checkpoint);
    namespace ar = pal::native_v1::persistence::archive;
    check(classified.receipt.code == Code::ok && classified.entries.size() == 1);
    auto descriptor = classified.entries.front();
    check(descriptor.mode == Mode::calendar && descriptor.state == ar::State::prepared &&
          descriptor.disposition == ar::Disposition::publish && !descriptor.cold_payload &&
          descriptor.digest == fingerprint(prepared_raw));
    ExpectedRecord expected{descriptor.name, descriptor.digest};
    check(authority_owner.promote({expected, Checkpoint{"inc", {}, {}}, 124}).receipt.code ==
          Code::invalid);
    check(authority_owner.promote({expected, Checkpoint{"inc", {{"inc", "row"}}, {"auth"}}, 124})
              .receipt.code == Code::invalid);
    check(authority_owner.read(descriptor.name).records.front().plaintext == prepared_raw);
    auto invalid_raw =
        R"({"kind":"compact","operation_id":"bad","state":"prepared","source_incarnation":"inc","timezone":"UTC","records":[{"type":"message","conversation_id":"inc","message_id":"bad","opaque":[1,,2]}]})";
    check(authority_owner.write({"bad", invalid_raw, 123}).extent == Extent::committed);
    auto invalid_plan = authority_owner.classify(checkpoint);
    check(invalid_plan.receipt.code == Code::invalid && invalid_plan.entries.empty());
    auto bad_name = inventory(authority.root);
    for (auto const& n : bad_name.names)
        if (n != descriptor.name)
            check(retire({authority.root, n}).extent == Extent::committed);
    auto promoted = authority_owner.promote({expected, checkpoint, 124});
    check(promoted.receipt.extent == Extent::committed && promoted.receipt.code == Code::ok);
    auto committed_raw = prepared_raw;
    auto state_pos = committed_raw.find("\"state\":\"prepared\"");
    committed_raw.replace(state_pos, std::string("\"state\":\"prepared\"").size(),
                          "\"state\":\"committed\"");
    check(promoted.digest == fingerprint(committed_raw) &&
          authority_owner.read(descriptor.name).records.front().plaintext == committed_raw);
    check(authority_owner.promote({expected, checkpoint, 124}).receipt.code == Code::stale);
    check(authority_owner.retire_expected(expected).code == Code::stale);
    auto promoted_plan = authority_owner.classify(Checkpoint{"inc", {}, {}});
    check(promoted_plan.receipt.code == Code::ok &&
          promoted_plan.entries.front().state == ar::State::committed &&
          promoted_plan.entries.front().disposition == ar::Disposition::publish);
    {
        std::ofstream out(fs::path(authority.root) / "data/core/history-layout.json");
        out << R"({"schema_version":1,"phase":"done"})";
    }
    auto auth_complete = authority_owner.complete_calendar({"auth", promoted.digest});
    check(auth_complete.receipt.stage == TaskStage::complete &&
          authority_owner.read_all().records.empty());
    Fixture stage_fixture;
    Owner staged(stage_fixture.root, std::vector<unsigned char>(32, 0));
    std::string authored_stage =
        R"({"kind":"compact","operation_id":"stage","source_incarnation":"inc","timezone":"UTC","records":[{"type":"message","conversation_id":"inc","message_id":"row","opaque":{"integer":1267650600228229401496703205376}}]})";
    check(staged.stage({"stage", authored_stage, 123, true}).extent == Extent::committed);
    auto stored_stage = staged.read_all().records.front();
    check(stored_stage.plaintext ==
          authored_stage.substr(0, authored_stage.size() - 1) + ",\"state\":\"prepared\"}");
    auto marker = fs::path(stage_fixture.root) / "data/core/history-layout.json";
    {
        std::ofstream out(marker);
        out << R"({"schema_version":1,"phase":"done"})";
    }
    check(staged.stage({"stage", authored_stage, 124, true}).extent == Extent::committed);
    check(staged.read(stored_stage.name).records.front().plaintext == stored_stage.plaintext);
    auto changed_stage = authored_stage;
    auto message_pos = changed_stage.find("\"message_id\":\"row\"");
    changed_stage.replace(message_pos, std::string("\"message_id\":\"row\"").size(),
                          "\"message_id\":\"different\"");
    check(staged.stage({"stage", std::move(changed_stage), 124, true}).code == Code::conflict);
    std::string reset_stage =
        R"({"kind":"reset","operation_id":"reset","source_incarnation":"inc","timezone":"UTC","target_incarnation":null,"records":[{"type":"message","conversation_id":"inc","message_id":"reset-row","opaque":"unchanged"}]})";
    check(staged.stage({"reset", reset_stage, 123, true}).extent == Extent::committed);
    auto staged_plan = staged.classify(Checkpoint{"inc", {}, {}});
    auto reset_entry =
        std::ranges::find(staged_plan.entries, std::string("reset"), &Pending::operation);
    check(reset_entry != staged_plan.entries.end() && reset_entry->mode == Mode::calendar);
    auto reset_name = reset_entry->name;
    auto reset_raw = staged.read(reset_name).records.front().plaintext;
    check(reset_raw.find("\"range_task_version\":1") != std::string::npos);
    check(staged.set_reset_target({"reset", "inc", 124}).code == Code::invalid);
    check(staged.set_reset_target({"reset", "next", 124}).extent == Extent::committed);
    auto expected_reset = reset_raw;
    auto target_pos = expected_reset.find("\"target_incarnation\":null");
    expected_reset.replace(target_pos, std::string("\"target_incarnation\":null").size(),
                           "\"target_incarnation\":\"next\"");
    check(staged.read(reset_name).records.front().plaintext == expected_reset);
    check(staged.set_reset_target({"reset", "next", 125}).extent == Extent::committed);
    check(staged.read(reset_name).records.front().plaintext == expected_reset);
    auto target_plan = staged.classify(Checkpoint{"next", {}, {}});
    auto target_entry =
        std::ranges::find(target_plan.entries, std::string("reset"), &Pending::operation);
    check(target_entry != target_plan.entries.end() &&
          target_entry->disposition == ar::Disposition::publish);
    auto reset_commit = staged.promote({{reset_name, target_entry->digest}, {"next", {}, {}}, 125});
    check(reset_commit.receipt.extent == Extent::committed);
    check(staged.set_reset_target({"reset", "wrong", 126}).code == Code::conflict);
    check(staged.set_reset_target({"reset", "next", 126}).extent == Extent::committed);
    auto forged = authored_stage.substr(0, authored_stage.size() - 1) + ",\"range_plan\":null}";
    check(staged.stage({"stage", std::move(forged), 125, true}).code == Code::invalid);
    {
        std::ofstream out(marker);
        out << "{";
    }
    auto bad_layout = authored_stage;
    auto op_pos = bad_layout.find("\"operation_id\":\"stage\"");
    bad_layout.replace(op_pos, std::string("\"operation_id\":\"stage\"").size(),
                       "\"operation_id\":\"bad-layout\"");
    check(staged.stage({"bad-layout", std::move(bad_layout), 125, true}).code == Code::invalid);
    check(inventory(stage_fixture.root).names.size() == 2);
    {
        Fixture reconcile;
        Owner ledger(reconcile.root, std::vector<unsigned char>(32, 0));
        check(fs::create_directories(fs::path(reconcile.root) / "data/core", ec) || !ec);
        {
            std::ofstream layout(fs::path(reconcile.root) / "data/core/history-layout.json");
            layout << R"({"schema_version":1,"phase":"done"})";
        }
        auto authored = [](std::string operation, std::string identity) {
            nlohmann::ordered_json row = {{"type", "message"},
                                          {"conversation_id", "inc"},
                                          {"message_id", std::move(identity)},
                                          {"timestamp", "2000-01-01T12:00:00+00:00"},
                                          {"text", "historical record"}};
            return nlohmann::ordered_json{
                {"kind", "compact"},
                {"operation_id", std::move(operation)},
                {"source_incarnation", "inc"},
                {"timezone", "UTC"},
                {"records", nlohmann::ordered_json::array({std::move(row)})}}
                .dump();
        };
        check(ledger.stage({"a", authored("a", "one"), 123, true}).extent == Extent::committed);
        check(ledger.stage({"b", authored("b", "two"), 123, true}).extent == Extent::committed);
        auto joined = ledger.reconcile_current({{"inc", {}, {"a", "b"}}, true});
        check(joined.stage == ReconcileStage::complete && joined.joined.size() == 2 &&
              joined.legacy.entries.empty());
        for (auto const& entry : joined.joined)
            check(entry.receipt.stage == TaskStage::complete);
        check(ledger.read_all().records.empty());
        // A delayed staged source requires a positive archived identity proof.
        check(ledger.stage({"late", authored("late", "one"), 123, true}).extent ==
              Extent::committed);
        check(ledger.reconcile_current({{"next", {}, {}}, true}).stage == ReconcileStage::complete);
        check(ledger.read_all().records.empty());
        check(ledger.stage({"missing", authored("missing", "absent"), 123, true}).extent ==
              Extent::committed);
        auto refused = ledger.reconcile_current({{"next", {}, {}}, true});
        check(refused.stage == ReconcileStage::membership && !refused.membership.covered &&
              ledger.read_all().records.size() == 1);
    }
    return 0;
}
