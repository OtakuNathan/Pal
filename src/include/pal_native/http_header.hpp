#pragma once
#include <string>
namespace pal::native_v1::http {
struct Header {
    std::string name, value;
    friend bool operator==(Header, Header) = default;
};
}
