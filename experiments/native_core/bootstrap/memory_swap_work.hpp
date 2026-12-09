#pragma once
#include "../history/memory_swap_index_runner.hpp"
#include "../history/memory_swap_status_reader.hpp"
#include "pal_native/resident.hpp"
#include <functional>
#include <variant>

struct uv_loop_s;
namespace pal::native_v1::bootstrap {
namespace swap_work {
struct Start {
  std::string root, id;
  std::unique_ptr<memory::index_refresh::Operation> facet;
  std::optional<memory::swap::RecoverySelection> recovery{};
};
struct Scan {
  std::string root;
};
struct Next {
  memory::swap_runner::Batch batch;
};
struct Interrupt {
  memory::swap_runner::Batch batch;
};
struct Pause {
  std::string root, id;
};
using Command = std::variant<Start, Next, Interrupt, Pause, Scan>;
struct Receipt {
  memory::swap_runner::Result result;
  std::optional<memory::l3_inventory::Outcome> status;
  int work_error = 0;
};
using Done = std::function<void(Receipt)>;
// One FF/libuv work receipt. The owning caller keeps the exact job slot
// until this receipt joins, then decides whether to dispatch another
// batch, pause or retire. Never runs a second resident event loop.
Enqueue submit(uv_loop_s&, Command, Done) noexcept;
}
}
