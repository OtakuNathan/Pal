#include "turn_table.hpp"
#include <chrono>
#include <iostream>
#include <cstdlib>
using namespace pal::native_v1::history;
namespace ir = pal::native_v1::ir;
int main() {
    for (auto n : {100, 10000}) {
        TurnTable table;
        ir::Json messages = ir::Json::array();
        for (int i = 0; i < n; ++i) {
            ir::Message m;
            m.message_id = "m" + std::to_string(i);
            m.parts.emplace_back(ir::Text{"prefix"});
            messages.push_back(std::get<ir::Json>(ir::encode_message(&m)));
        }
        auto data = ir::Json{{"turn_id", "r"},
                             {"state", "active"},
                             {"revision", 0},
                             {"metadata", ir::Json::object()},
                             {"messages", std::move(messages)}}
                        .dump();
        auto p = table.prepare(TableChange::append, {{std::move(data)}});
        if (!p.outcome || !table.publish(p.ticket))
            std::abort();
        auto send = [&](int i) {
            ir::Message m;
            m.role = ir::Role::assistant;
            m.message_id = "draft";
            m.parts.emplace_back(ir::Text{std::to_string(i)});
            auto sealed = ir::NativeValues::seal_messages({std::move(m)});
            auto result = table.stream_assistant_value("r", &(std::get<ir::MessageBatch>(sealed)));
            if (!result.outcome)
                std::abort();
            return result;
        };
        auto first = send(0);
        auto prefix = std::get<VisibleMessages>(table.project_messages("r", first.token)).base;
        constexpr int samples = 50000;
        auto start = std::chrono::steady_clock::now();
        TableLookup last;
        for (int i = 1; i <= samples; ++i)
            last = send(i);
        auto elapsed =
            std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start)
                .count();
        auto view = std::get<VisibleMessages>(table.project_messages("r", last.token));
        if (view.base != prefix || view.prefix_count != static_cast<std::size_t>(n))
            std::abort();
        std::cout << "prefix=" << n << " updates=" << samples << " mean_us=" << elapsed / samples
                  << " stable_batch=1\n";
    }
}
