#pragma once
#include "../include/pal_native/command_port.hpp"
#include <memory>
#include <functional>
#include <vector>
#include <string>
namespace pal::native_v1::memory::mutation {
enum class Action : unsigned { commit, correct, check_forget, purge };
enum class Evidence : unsigned { returned, not_started, unconfirmed, applied };
struct Request {
    Action action;
    std::string provider, payload;
};
struct Reply {
    Evidence evidence = Evidence::unconfirmed;
    std::string provider, status, document, hit, metadata;
};
using Operation = port::Command<Reply, Request>;
struct Tombstones {
    Evidence evidence;
    std::vector<std::string> rows;
};
struct Binding {
    std::string root, provider, generation;
    port::Owner<Operation> operation;
    std::function<Tombstones(std::string)> forget;
};
}
