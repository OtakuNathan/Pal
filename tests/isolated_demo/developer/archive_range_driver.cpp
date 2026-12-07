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
  if(!value) {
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
  fs::path file(std::string day) const { return fs::path(root) / "data/conversation-history" / (day + ".jsonl"); }
};
std::string bytes(fs::path path) {
  std::ifstream stream(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}
int main() {
  Fixture fixture;
  constexpr auto day = "2000-01-01";
  std::string a = "first\n", b = "second\n";
  auto empty = probe({fixture.root, day});
  check(empty.code == Code::ok && !empty.boundary.stamp && empty.boundary.complete && !fs::exists(fixture.file(day)));
  Publish first{fixture.root, day, empty.boundary, "b640e840b19d378660b32fb51ae18d67dccb4a8596a29e7bd72c1b2ae5928f41", a};
  // Invalid digest cannot create a directory or file.
  auto wrong = first;
  wrong.digest.assign(64, '0');
  check(publish(wrong).code == Code::invalid && !fs::exists(fixture.file(day)));
  auto done = publish(first);
  check(done.code == Code::ok && done.extent == Extent::committed && done.written == a.size() && bytes(fixture.file(day)) == a);
  auto retry = publish(first);
  check(retry.code == Code::ok && retry.extent == Extent::committed && retry.written == 0 && bytes(fixture.file(day)) == a);
  auto base = probe({fixture.root, day});
  check(base.code == Code::ok && base.boundary == done.boundary);
  Publish second{fixture.root, day, base.boundary, "480c2336b410f1ad5f8bf1b28944490255804b65350c527787e74ebdd511e3a4", b};
  {
    std::ofstream stream(fixture.file(day), std::ios::app | std::ios::binary);
    stream.write(b.data(), 3);
  }
  auto partial = probe({fixture.root, day});
  check(partial.code == Code::ok && !partial.boundary.complete);
  auto repaired = publish(second);
  check(repaired.code == Code::ok && repaired.extent == Extent::committed && repaired.written == b.size() - 3 && bytes(fixture.file(day)) == a + b);
  retry = publish(second);
  check(retry.code == Code::ok && retry.written == 0 && bytes(fixture.file(day)) == a + b);
  auto old_receipt = publish(first); // A later range is not discarded or adopted.
  check(old_receipt.code == Code::ok && old_receipt.extent == Extent::committed && old_receipt.written == 0 && bytes(fixture.file(day)) == a + b);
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
  return 0;
}
