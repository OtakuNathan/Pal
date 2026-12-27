#pragma once

#include <cstdio>
#include <string>

// Minimal assertion harness: the developer corpus must build and run with the same
// compiler and no third-party test dependency.
namespace demo_test {

inline int& failures() {
    static int count = 0;
    return count;
}

inline void require(bool condition, std::string const& what) {
    if (!condition) {
        ++failures();
        std::fprintf(stderr, "FAIL %s\n", what.c_str());
    }
}

inline void require_equal(std::string const& actual, std::string const& expected,
                          std::string const& what) {
    if (actual != expected) {
        ++failures();
        std::fprintf(stderr, "FAIL %s\n  expected: %s\n  actual:   %s\n", what.c_str(),
                     expected.c_str(), actual.c_str());
    }
}

inline void require_contains(std::string const& haystack, std::string const& needle,
                             std::string const& what) {
    if (haystack.find(needle) == std::string::npos) {
        ++failures();
        std::fprintf(stderr, "FAIL %s\n  missing: %s\n  in: %s\n", what.c_str(), needle.c_str(),
                     haystack.c_str());
    }
}

inline int finish() {
    if (failures() == 0) {
        std::printf("ok\n");
        return 0;
    }
    std::fprintf(stderr, "%d check(s) failed\n", failures());
    return 1;
}

} // namespace demo_test
