#pragma once
#include <map>
#include <set>
#include <string>
#include <variant>
#include <vector>

namespace pal::native_v1::config::plugin_dependency {
// Detached manifest declarations and current membership facts. This planner
// neither imports a plugin, claims a mount nor authorizes an invocation.
struct Node {
    std::string id;
    std::vector<std::string> plugins, ports;
    bool retained = false; // attached generation or owned cleanup debt
};
struct Topological {
    bool attached_only = false;
};
struct Dependents {
    std::string id;
    bool transitive, attached_only;
};
struct Blocked {
    std::string id;
    std::vector<std::string> available_ports;
};
using Action = std::variant<Topological, Dependents, Blocked>;
struct Query {
    std::vector<Node> nodes;
    Action action;
};
enum class Code { ok, invalid, cycle };
struct Missing {
    std::string plugin, dependency;
};
struct Reply {
    Code code = Code::ok;
    std::string diagnostic; // declaration identity only
    std::vector<std::string> values;
    std::vector<Missing> missing;
};
inline Reply plan(Query query) {
    std::map<std::string, Node> nodes;
    for (auto& node : query.nodes) {
        if (node.id.empty() || nodes.contains(node.id))
            return {Code::invalid, std::move(node.id)};
        auto id = node.id;
        nodes.emplace(std::move(id), std::move(node));
    }
    Reply result;
    if (auto* order = std::get_if<Topological>(&query.action)) {
        // Preserve the legacy deterministic DFS order (sorted roots, declared
        // dependency order), without recursive C++ stack growth.
        struct Frame {
            std::string id;
            std::size_t next = 0;
        };
        enum class Mark { visiting, visited };
        std::map<std::string, Mark> marks;
        std::vector<Frame> stack;
        for (auto const& [id, node] : nodes) {
            if ((order->attached_only && !node.retained) || marks.contains(id))
                continue;
            marks.emplace(id, Mark::visiting);
            stack.push_back({id});
            while (!stack.empty()) {
                auto& top = stack.back();
                auto const& row = nodes.find(top.id)->second;
                if (top.next == row.plugins.size()) {
                    marks.find(top.id)->second = Mark::visited;
                    result.values.push_back(std::move(top.id));
                    stack.pop_back();
                    continue;
                }
                auto const& required = row.plugins[top.next++];
                auto dependency = nodes.find(required);
                if (dependency == nodes.end()) {
                    result.missing.push_back({row.id, required});
                    continue;
                }
                if (order->attached_only && !dependency->second.retained)
                    continue;
                auto marked = marks.find(required);
                if (marked != marks.end()) {
                    if (marked->second == Mark::visiting)
                        return {Code::cycle, required};
                    continue;
                }
                marks.emplace(required, Mark::visiting);
                stack.push_back({required});
            }
        }
        return result;
    }
    if (auto* dependents = std::get_if<Dependents>(&query.action)) {
        std::map<std::string, std::vector<std::string>> reverse;
        for (auto const& [id, node] : nodes)
            for (auto const& required : node.plugins)
                reverse[required].push_back(id);
        // Traverse detached intermediates as before, but remember visited
        // vertices independently of result membership. Cycles cannot loop.
        std::set<std::string> visited{dependents->id}, selected;
        std::vector<std::string> frontier{dependents->id};
        for (std::size_t at = 0; at < frontier.size(); ++at) {
            auto found = reverse.find(frontier[at]);
            if (found == reverse.end())
                continue;
            for (auto const& candidate : found->second) {
                if (!visited.emplace(candidate).second)
                    continue;
                if (!dependents->attached_only || nodes.find(candidate)->second.retained)
                    selected.emplace(candidate);
                if (dependents->transitive)
                    frontier.push_back(candidate);
            }
        }
        result.values.assign(selected.begin(), selected.end());
        return result;
    }
    auto blocked = std::get<Blocked>(std::move(query.action));
    auto node = nodes.find(blocked.id);
    if (node == nodes.end()) {
        result.values.push_back("manifest");
        return result;
    }
    std::set<std::string> available(blocked.available_ports.begin(), blocked.available_ports.end()),
        emitted;
    for (auto const& required : node->second.plugins)
        if (!nodes.contains(required) && emitted.emplace(required).second)
            result.values.push_back(required);
    for (auto const& required : node->second.ports)
        if (!available.contains(required) && emitted.emplace(required).second)
            result.values.push_back(required);
    return result;
}
}
