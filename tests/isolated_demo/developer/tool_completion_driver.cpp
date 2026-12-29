#include "concurrent_probe.hpp"
#include "tool_completion.hpp"
#include <barrier>
#include <cassert>
#include <cstddef>
#include <thread>
#include <vector>
using Join = pal::native_v1::detail::ToolCompletion;
using Arrival = Join::Arrival;
void check_order(bool reply_first) {
    Join join;
    assert(!join.send_returned() && !join.ready());
    for (int n = 0; n != 2; ++n) {
        auto first = reply_first ? join.replied() : join.submitted();
        assert(first == (n == 0 ? Arrival::waiting : Arrival::duplicate));
        assert(!join.send_returned() && !join.ready());
    }
    auto last = reply_first ? join.submitted() : join.replied();
    assert(last == Arrival::send);
    assert(join.replied() == Arrival::duplicate && join.submitted() == Arrival::duplicate);
    assert(!join.ready());
    assert(join.send_returned() && join.ready());
    assert(!join.send_returned() && join.ready());
    assert(join.replied() == Arrival::duplicate && join.submitted() == Arrival::duplicate);
}
struct Row {
    Join join;
    std::size_t request{}, result{};
    Arrival submit{}, reply{};
};
int main() {
    check_order(true);
    check_order(false);
    std::vector<Row> rows(8192);
    std::barrier rendezvous(2);
    auto producer = [batch = rows.data(), count = rows.size(),
                     sync = &rendezvous](std::size_t index) {
        const bool reply = index == 1;
        for (std::size_t n = 0; n < count; ++n) {
            if (n % 32 == 0)
                sync->arrive_and_wait();
            auto* row = batch + n;
            if (reply)
                row->result = 2 * n + 1;
            else
                row->request = n + 1;
            auto a = reply ? row->join.replied() : row->join.submitted();
            if (reply)
                row->reply = a;
            else
                row->submit = a;
            if (a == Arrival::send) {
                assert(row->request == n + 1 && row->result == 2 * n + 1);
                assert(row->join.send_returned());
            }
        }
    };
    pal::native_v1::fixture::concurrent_probe<2>(
        producer, [batch = rows.data(), count = rows.size()] {
            for (std::size_t n = 0; n < count; ++n) {
                while (!batch[n].join.ready())
                    std::this_thread::yield();
                assert(batch[n].request == n + 1 && batch[n].result == 2 * n + 1);
            }
        });
    for (auto row = rows.begin(); row != rows.end(); ++row) {
        assert((row->submit == Arrival::send && row->reply == Arrival::waiting) ||
               (row->reply == Arrival::send && row->submit == Arrival::waiting));
    }
}
