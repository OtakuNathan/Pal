#include "runtime_key.hpp"
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <source_location>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Runtime key driver must compile without exceptions
#endif
using namespace pal::native_v1::persistence;
namespace keys = pal::native_v1::persistence::runtime_key;
namespace fs = std::filesystem;
void check(bool value, std::source_location where = std::source_location::current()) {
    if (!value) {
        std::cerr << "runtime key contract failed at line " << where.line() << '\n';
        std::abort();
    }
}
struct Fixture {
    fs::path root;
    Fixture() {
        char pattern[] = "/tmp/pal-runtime-key-XXXXXX";
        auto* path = ::mkdtemp(pattern);
        check(path != nullptr);
        root = path;
    }
    ~Fixture() {
        std::error_code error;
        fs::remove_all(root, error);
    }
    fs::path secret() const {
        return root / "data/security/runtime_state.key";
    }
};
std::string bytes(fs::path path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
void same_proof(keys::Result first, keys::Result second) {
    check(first.failure.ok() && second.failure.ok() && first.key && second.key);
    auto a = first.key->derive(prefix("private-runtime-key-fixture"));
    auto b = second.key->derive(prefix("private-runtime-key-fixture"));
    check(a.failure.ok() && b.failure.ok() && equal_hash(a.value, b.value));
}
int main() {
    Fixture fixture;
    auto absent = fixture.root / "absent";
    auto empty = keys::resolve(absent.string(), keys::Policy::inspect_empty_journal);
    check(empty.failure.ok() && !empty.key && !fs::exists(absent));
    auto missing = keys::resolve(absent.string(), keys::Policy::require_existing);
    check(missing.failure.code == Code::authentication && !missing.key && !fs::exists(absent));
    auto first = keys::resolve(fixture.root.string(), keys::Policy::create_if_pristine);
    check(first.failure.ok() && first.key && fs::exists(fixture.secret()));
    auto original = bytes(fixture.secret());
    check(original.size() == 44);
    struct stat info{};
    check(::stat(fixture.secret().c_str(), &info) == 0 && (info.st_mode & 0777) == 0600);
    check(::stat(fixture.secret().parent_path().c_str(), &info) == 0 &&
          (info.st_mode & 0777) == 0700);
    same_proof(std::move(first),
               keys::resolve(fixture.root.string(), keys::Policy::create_if_pristine));
    check(bytes(fixture.secret()) == original);
    same_proof(keys::resolve(fixture.root.string(), keys::Policy::require_existing),
               keys::resolve(fixture.root.string(), keys::Policy::create_if_pristine));
    check(std::distance(fs::directory_iterator(fixture.secret().parent_path()),
                        fs::directory_iterator()) == 1);
    Fixture portable;
    std::error_code error;
    fs::create_directories(portable.secret().parent_path(), error);
    check(!error);
    {
        std::ofstream out(portable.secret());
        out << std::string(43, 'A') << "=\n";
    }
    auto imported = keys::resolve(portable.root.string(), keys::Policy::require_existing);
    check(imported.failure.ok() && imported.key);
    auto expected = Key(Hash{}).derive(prefix("private-runtime-key-fixture"));
    auto actual = imported.key->derive(prefix("private-runtime-key-fixture"));
    check(expected.failure.ok() && actual.failure.ok() && equal_hash(expected.value, actual.value));
    {
        std::ofstream out(portable.secret());
        out << "not a valid key";
    }
    auto malformed = keys::resolve(portable.root.string(), keys::Policy::create_if_pristine);
    check(malformed.failure.code == Code::authentication && !malformed.key &&
          bytes(portable.secret()) == "not a valid key");
    for (auto name : {"resident_state.v2.head", "resident_checkpoint.json",
                      "resident_journal.jsonl", "history-outbox/pending.json"}) {
        Fixture damaged;
        auto evidence = damaged.root / "data/core" / name;
        fs::create_directories(evidence.parent_path(), error);
        check(!error);
        {
            std::ofstream out(evidence);
            out << "private persisted evidence";
        }
        auto refused = keys::resolve(damaged.root.string(), keys::Policy::create_if_pristine);
        check(refused.failure.code == Code::authentication && !refused.key &&
              !fs::exists(damaged.secret()));
        check(bytes(evidence) == "private persisted evidence");
    }
    Fixture racing;
    // Two independent native creators race the same atomic hard-link name.
    int channels[2][2]{};
    pid_t processes[2]{};
    for (unsigned i = 0; i < 2; ++i) {
        check(::pipe(channels[i]) == 0);
        processes[i] = ::fork();
        check(processes[i] >= 0);
        if (!processes[i]) {
            ::close(channels[i][0]);
            auto key = keys::resolve(racing.root.string(), keys::Policy::create_if_pristine);
            if (!key.failure.ok() || !key.key)
                _exit(1);
            auto proof = key.key->derive(prefix("private-runtime-key-race"));
            if (!proof.failure.ok())
                _exit(2);
            auto written = ::write(channels[i][1], proof.value.data(), proof.value.size());
            _exit(written == static_cast<ssize_t>(proof.value.size()) ? 0 : 3);
        }
        ::close(channels[i][1]);
    }
    Hash proofs[2]{};
    for (unsigned i = 0; i < 2; ++i) {
        auto n = ::read(channels[i][0], proofs[i].data(), proofs[i].size());
        ::close(channels[i][0]);
        int status = 0;
        check(::waitpid(processes[i], &status, 0) == processes[i] && WIFEXITED(status) &&
              WEXITSTATUS(status) == 0);
        check(n == static_cast<ssize_t>(proofs[i].size()));
    }
    check(equal_hash(proofs[0], proofs[1]));
    auto winner = keys::resolve(racing.root.string(), keys::Policy::require_existing);
    check(winner.failure.ok() && winner.key);
    auto proof = winner.key->derive(prefix("private-runtime-key-race"));
    check(proof.failure.ok() && equal_hash(proof.value, proofs[0]));
    check(std::distance(fs::directory_iterator(racing.secret().parent_path()),
                        fs::directory_iterator()) == 1);
    return 0;
}
