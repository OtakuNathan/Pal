#pragma once
#include <string>
namespace pal::native_v1::security {
struct SecretRef {
    std::string service, account;
};
struct SecretStoreSetup {
    std::string root, username, hostname;
    friend bool operator==(SecretStoreSetup, SecretStoreSetup) = default;
};
struct SecretIo;
}
