#include "pal_native/archive_range.hpp"
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <source_location>
#include <unistd.h>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Archive range driver must be exception-disabled
#endif
using namespace pal::native_v1::persistence::archive_range;
namespace fs = std::filesystem;
void check(bool value, std::source_location where = std::source_location::current()) {
    if (!value) {
        std::cerr << "archive range contract failed at line " << where.line() << '\n';
        std::abort();
    }
}
struct Fixture {
    std::string root;
    Fixture() {
        char pattern[] = "/tmp/pal-archive-range-XXXXXX";
        auto* result = ::mkdtemp(pattern);
        check(result != nullptr);
        root = result;
    }
    ~Fixture() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    fs::path file(std::string day) const {
        return fs::path(root) / "data/conversation-history" / (day + ".jsonl");
    }
};
std::string bytes(fs::path path) {
    std::ifstream stream(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}
int main() {
    {
        Fixture proof;
        auto query = MembershipQuery{proof.root, {{"2000-01-01", {{"source", "id"}}}}};
        check(verify_membership(query).receipt.code == Code::ok &&
              !verify_membership(query).covered);
        check(!fs::exists(fs::path(proof.root) / "data"));
        std::error_code error;
        fs::create_directories(proof.file("2000-01-01").parent_path(), error);
        check(!error);
        {
            std::ofstream stream(proof.file("2000-01-01"), std::ios::binary);
            stream
                << R"({"type":"header","kind":"daily_dialogue","schema_version":2,"date":"2000-01-01"})"
                << '\n'
                << R"({"type":"message","conversation_id":"source","message_id":"id"})" << '\n'
                << R"({"type":"message","conversation_id":"source","message_id":"tail"})";
        }
        auto found = verify_membership(query);
        check(found.receipt.code == Code::ok && found.covered &&
              found.receipt.extent == Extent::not_applied);
        check(!verify_membership({proof.root, {{"2000-01-01", {{"source", "tail"}}}}}).covered);
        check(verify_membership({proof.root, {{"../bad", {{"source", "id"}}}}}).receipt.code ==
              Code::invalid);
        {
            std::ofstream stream(proof.file("2000-01-01"), std::ios::app | std::ios::binary);
            stream << "\ninvalid\n";
        }
        check(verify_membership(query).receipt.code == Code::invalid);
    }
    Fixture fixture;
    constexpr auto day = "2000-01-01";
    std::string a = "first\n", b = "second\n";
    auto empty = probe({fixture.root, day});
    check(empty.code == Code::ok && !empty.boundary.stamp && empty.boundary.complete &&
          !fs::exists(fixture.file(day)));
    Publish first{fixture.root, day, empty.boundary,
                  "b640e840b19d378660b32fb51ae18d67dccb4a8596a29e7bd72c1b2ae5928f41", a};
    // Invalid digest cannot create a directory or file.
    auto wrong = first;
    wrong.digest.assign(64, '0');
    check(publish(wrong).code == Code::invalid && !fs::exists(fixture.file(day)));
    auto done = publish(first);
    check(done.code == Code::ok && done.extent == Extent::committed && done.written == a.size() &&
          bytes(fixture.file(day)) == a);
    auto retry = publish(first);
    check(retry.code == Code::ok && retry.extent == Extent::committed && retry.written == 0 &&
          bytes(fixture.file(day)) == a);
    auto base = probe({fixture.root, day});
    check(base.code == Code::ok && base.boundary == done.boundary);
    Publish second{fixture.root, day, base.boundary,
                   "480c2336b410f1ad5f8bf1b28944490255804b65350c527787e74ebdd511e3a4", b};
    {
        std::ofstream stream(fixture.file(day), std::ios::app | std::ios::binary);
        stream.write(b.data(), 3);
    }
    auto partial = probe({fixture.root, day});
    check(partial.code == Code::ok && !partial.boundary.complete);
    auto repaired = publish(second);
    check(repaired.code == Code::ok && repaired.extent == Extent::committed &&
          repaired.written == b.size() - 3 && bytes(fixture.file(day)) == a + b);
    retry = publish(second);
    check(retry.code == Code::ok && retry.written == 0 && bytes(fixture.file(day)) == a + b);
    auto old_receipt = publish(first); // A later range is not discarded or adopted.
    check(old_receipt.code == Code::ok && old_receipt.extent == Extent::committed &&
          old_receipt.written == 0 && bytes(fixture.file(day)) == a + b);
    const auto third_base = probe({fixture.root, day});
    Publish third{fixture.root, day, third_base.boundary, first.digest, a};
    {
        std::ofstream stream(fixture.file(day), std::ios::app | std::ios::binary);
        stream << "wrong";
    }
    auto evidence = bytes(fixture.file(day));
    check(publish(third).code == Code::conflict && bytes(fixture.file(day)) == evidence);
    auto invalid_name = third;
    invalid_name.day = "../other";
    check(publish(invalid_name).code == Code::invalid);
    // Unrelated existing prefix on a fresh file is not overwritten.
    auto other = probe({fixture.root, "undated"});
    check(other.code == Code::ok && !other.boundary.stamp);
    auto newfile = first;
    newfile.day = "undated";
    newfile.base = other.boundary;
    {
        std::ofstream stream(fixture.file("undated"), std::ios::binary);
        stream << "xxx";
    }
    check(publish(newfile).code == Code::conflict && bytes(fixture.file("undated")) == "xxx");
    std::error_code ec;
    fs::remove(fixture.file("undated"), ec);
    auto link = fixture.file("undated");
    fs::create_symlink(fixture.file(day), link, ec);
    check(!ec && publish(newfile).code == Code::io && bytes(fixture.file(day)) == evidence);
    // Complete native batch: validate all content before any file effect.
    Fixture batches;
    auto base1 = probe_cursor({batches.root, "2001-01-01"});
    auto base2 = probe_cursor({batches.root, "2001-01-02"});
    check(base1.known && base2.known && base1.receipt.code == Code::ok &&
          base2.receipt.code == Code::ok);
    PublishBatch batch{batches.root,
                       {{"2001-01-01", base1.receipt.boundary, first.digest, a},
                        {"2001-01-02", base2.receipt.boundary, second.digest, b}}};
    auto invalid = batch;
    invalid.partitions[1].digest.assign(64, '0');
    auto refused_batch = publish_batch(std::move(invalid));
    check(refused_batch.stage == BatchStage::validation && refused_batch.index == 1 &&
          refused_batch.joined.empty() && !fs::exists(batches.file("2001-01-01")));
    invalid = batch;
    invalid.partitions[1].day = invalid.partitions[0].day;
    check(publish_batch(std::move(invalid)).stage == BatchStage::validation);
    auto obstruction = fs::path(batches.root) / "data/core/history-archive-cursors/2001-01-02.json";
    fs::create_directories(obstruction, ec);
    check(!ec);
    auto joined = publish_batch(batch);
    check(joined.stage == BatchStage::cursor && joined.index == 1 && joined.joined.size() == 1 &&
          joined.refusal.extent == Extent::committed);
    check(bytes(batches.file("2001-01-01")) == a && bytes(batches.file("2001-01-02")) == b);
    check(probe_cursor({batches.root, "2001-01-01"}).known);
    fs::remove(obstruction, ec);
    check(!ec);
    joined = publish_batch(batch);
    check(joined.stage == BatchStage::complete && joined.index == 2 && joined.joined.size() == 2 &&
          joined.joined[0].written == 0 && joined.joined[1].written == 0);
    check(probe_cursor({batches.root, "2001-01-02"}).known);
    // The low-level fixture body is intentionally not JSONL; only an exact
    // existing cursor can admit it without historical validation.
    check(prepare_boundary({batches.root, "2001-01-02"}).code == Code::ok);
    {
        std::ofstream stream(batches.file("2001-01-01"), std::ios::app | std::ios::binary);
        stream << "external data\n";
    }
    auto changed = probe_cursor({batches.root, "2001-01-01"});
    check(changed.receipt.code == Code::ok && !changed.known);
    {
        std::ofstream stream(obstruction, std::ios::binary);
        stream << "invalid cursor";
    }
    check(probe_cursor({batches.root, "2001-01-02"}).receipt.code == Code::invalid);
    // Warm cursor reuse is structural, not a historical row scan.
    auto known = prepare_boundary({batches.root, "2001-01-02"});
    check(known.code == Code::invalid); // corrupt cursor above must refuse
    check(prepare_boundary({batches.root, "2001-01-01"}).code ==
          Code::invalid); // changed invalid history
    Fixture cold;
    check(prepare_boundary({cold.root, "2004-01-01"}).code == Code::ok);
    fs::create_directories(cold.file("2004-01-01").parent_path(), ec);
    check(!ec);
    std::string header =
        R"({"type":"header","schema_version":2,"kind":"daily_dialogue","date":"2004-01-01"})";
    std::string row =
        R"({"type":"message","conversation_id":"inc","message_id":"row","opaque":{"huge":1267650600228229401496703205376,"data":")" +
        std::string(70000, 'x') + R"(","number":NaN}})";
    auto write_cold = [&](std::string content) {
        std::ofstream out(cold.file("2004-01-01"), std::ios::binary);
        out << content;
    };
    std::string valid = header + "\n" + row + "\n";
    write_cold(valid);
    auto adopted = prepare_boundary({cold.root, "2004-01-01"});
    check(adopted.code == Code::ok && adopted.boundary.stamp->size == valid.size() &&
          bytes(cold.file("2004-01-01")) == valid);
    write_cold(valid + "{");
    check(prepare_boundary({cold.root, "2004-01-01"}).code == Code::incomplete);
    write_cold(valid + R"({"type":"message","conversation_id":[],"message_id":"invalid"})" + "\n");
    check(prepare_boundary({cold.root, "2004-01-01"}).code == Code::invalid);
    write_cold(valid +
               R"({"type":"message","conversation_id":"inc","message_id":"bad","nested":[1,,2]})" +
               "\n");
    check(prepare_boundary({cold.root, "2004-01-01"}).code == Code::invalid);
    write_cold(R"({"type":"header","schema_version":2,"kind":"daily_dialogue","date":"wrong"})" +
               std::string("\n"));
    check(prepare_boundary({cold.root, "2004-01-01"}).code == Code::invalid);
    return 0;
}
