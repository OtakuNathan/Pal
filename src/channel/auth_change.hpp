#pragma once
#include <string>
#include <variant>
namespace pal::native_v1::channel {
struct AuthPatch {
    std::string metadata;
};
struct AuthUndo {
    std::string binding, previous, installed, stamp;
};
using AuthChange = std::variant<AuthPatch, AuthUndo>;
}
