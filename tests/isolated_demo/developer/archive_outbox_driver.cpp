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
  return 0;
}
