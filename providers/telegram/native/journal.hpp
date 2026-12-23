#pragma once
#define SM_DEF "telegram_journal.inc"
#include <jacquard/machine.hpp>
namespace tg {
struct Journal final : jacquard::TelegramJournal::Machine<Journal> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, Journal&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
    bool closed() const {
        return state() == State::Closed;
    }
};
static_assert(Journal::validate_rulebook());
} // namespace tg
#include <utility/concurrent_queues.h>
#include <pthread.h>
namespace tg {
class ReceiptWriter {
    struct Job {
        std::string file, bytes;
    };
    flux_foundry::spsc_queue<Job, 2> jobs;
    flux_foundry::spsc_queue<bool, 2> results;
    pthread_t thread{};
    int wake[2]{-1, -1};
    CURLM* multi{};
    static bool save(Job job) noexcept {
        auto tmp = job.file + ".new";
        int f = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (f < 0)
            return false;
        bool ok =
            write(f, job.bytes.data(), job.bytes.size()) == ssize_t(job.bytes.size()) && !fsync(f);
        if (close(f) || !ok || rename(tmp.c_str(), job.file.c_str()))
            return false;
        int d = open(getenv("PAL_PLUGIN_STATE"), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (d < 0)
            return false;
        ok = !fsync(d);
        close(d);
        return ok;
    }
    void work() {
        char byte;
        for (;;) {
            auto n = read(wake[0], &byte, 1);
            if (n < 0 && errno == EINTR)
                continue;
            if (n != 1)
                return;
            auto j = jobs.try_pop();
            if (!j || !results.try_emplace(save(std::move(j.get())))) {
                fprintf(stderr, "journal queue invariant failed\n");
                return;
            }
            if (curl_multi_wakeup(multi) != CURLM_OK)
                fprintf(stderr, "journal wakeup delayed\n");
        }
    }

  public:
    bool start(CURLM* m) {
        if (pipe(wake))
            return false;
        multi = m;
        if (pthread_create(
                &thread, nullptr,
                [](void* p) -> void* {
                    static_cast<ReceiptWriter*>(p)->work();
                    return nullptr;
                },
                this)) {
            close(wake[0]);
            close(wake[1]);
            multi = nullptr;
            return false;
        }
        return true;
    }
    ~ReceiptWriter() {
        if (multi) {
            close(wake[1]);
            pthread_join(thread, nullptr);
            close(wake[0]);
        }
    }
    bool submit(std::string file, std::string bytes) {
        if (!jobs.try_emplace(Job{std::move(file), std::move(bytes)}))
            return false;
        ssize_t n;
        do {
            n = write(wake[1], "!", 1);
        } while (n < 0 && errno == EINTR);
        return n == 1;
    }
    std::optional<bool> take() {
        auto done = results.try_pop();
        if (!done)
            return {};
        return done.get();
    }
};
}
