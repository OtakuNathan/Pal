#pragma once
#include "pal_native/model_host_values.hpp"
#include <cerrno>
#include <cstdlib>
#include <cstdio>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace pal::native_v1::model::human_debug {
// Explicit, opt-in diagnostics of the semantic human request. Never log
// HTTP headers, access descriptors, opaque replay carriers or owner metadata.
// These file effects run on the existing FF model lane, not the resident loop.
inline PromptDebugCode append(std::string text) {
    auto refused = []() {
        std::fputs("native private prompt debug log write failed\n", stderr);
        return PromptDebugCode::write_failed;
    };
    auto configured = std::getenv("PAL_LOG_ROOT");
    std::string directory = configured && *configured ? configured : "/tmp/pal";
    if (directory.starts_with("~/")) {
        auto home = std::getenv("HOME");
        if (!home || !*home)
            return refused();
        directory = std::string(home) + directory.substr(1);
    }
    if (directory.empty() || directory.front() != '/')
        return refused();
    if (::mkdir(directory.c_str(), 0700) && errno != EEXIST)
        return refused();
    int parent = ::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (parent < 0)
        return refused();
    struct stat info{};
    if (::fstat(parent, &info) || info.st_uid != ::geteuid() || (info.st_mode & 0022)) {
        ::close(parent);
        return refused();
    }
    int fd = ::openat(parent, "pal.log",
                      O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
    int parent_close = ::close(parent);
    if (fd < 0)
        return refused();
    bool ok = !parent_close && !::fstat(fd, &info) && S_ISREG(info.st_mode) &&
              info.st_uid == ::geteuid() && info.st_nlink == 1 && !(info.st_mode & 0077);
    // Each record is one append operation. Independent FF file work and
    // Model diagnostics may append concurrently; never interleave a
    // retried partial record with another successful record.
    if (ok && !text.empty()) {
        ssize_t count;
        do {
            count = ::write(fd, text.data(), text.size());
        } while (count < 0 && errno == EINTR);
        ok = count >= 0 && static_cast<std::size_t>(count) == text.size();
    }
    if (::close(fd))
        ok = false;
    if (!ok)
        return refused();
    return PromptDebugCode::ok;
}
inline PromptDebugCode request(ir::RequestRef value, std::string id) {
    auto encoded = ir::encode_request(*value);
    if (std::holds_alternative<ir::Error>(encoded)) {
        std::fputs("native prompt debug semantic encoding failed\n", stderr);
        return PromptDebugCode::encoding_failed;
    }
    auto body = std::get<ir::Json>(std::move(encoded));
    for (auto& message : body["messages"]) {
        message.erase("metadata");
        message.erase("replay");
        for (auto& part : message["parts"]) {
            if (part["kind"] == "image")
                part.erase("source");
        }
    }
    body.erase("metadata");
    body["response_id"] = std::move(id);
    return append("=== PAL PROMPT DEBUG ===\n" + body.dump() + "\n=== END PAL PROMPT DEBUG ===\n");
}
// Local egress acceptance is not a physical transport or human-read receipt.
enum class ReplyAcceptance { outbox, stream };
inline PromptDebugCode reply(std::string turn, std::string text, ReplyAcceptance acceptance) {
    ir::Json body{{"turn_id", std::move(turn)},
                  {"text", std::move(text)},
                  {"delivery", acceptance == ReplyAcceptance::outbox ? "local_outbox_accepted"
                                                                     : "local_stream_accepted"}};
    return append("=== PAL REPLY ===\n" + body.dump() + "\n=== END PAL REPLY ===\n");
}
inline PromptDebugCode opaque_outcome(OpaqueDebugOutcome value, Extent extent, std::string id) {
    // Opaque output, marker, diagnostics and replay data never enter this record.
    std::string_view outcome = "unavailable";
    switch (value) {
    case OpaqueDebugOutcome::proposal:
        outcome = "proposal";
        break;
    case OpaqueDebugOutcome::refused:
        outcome = "refused";
        break;
    case OpaqueDebugOutcome::cancelled:
        outcome = "cancelled";
        break;
    case OpaqueDebugOutcome::unavailable:
        break;
    }
    ir::Json body{{"response_id", std::move(id)},
                  {"submission_extent", static_cast<int>(extent)},
                  {"opaque_outcome", outcome}};
    return append("=== PAL LLM OUTCOME ===\n" + body.dump() + "\n=== END PAL LLM OUTCOME ===\n");
}
inline PromptDebugCode outcome(ir::ResponseRef value, Extent extent, std::string id) {
    ir::Json body{{"response_id", std::move(id)}, {"submission_extent", static_cast<int>(extent)}};
    if (value) {
        body["finish_reason"] = static_cast<int>(value->finish_reason);
        std::string text;
        for (auto const& part : value->message.parts)
            if (auto* content = std::get_if<ir::Text>(&part))
                text += content->text;
        body["text"] = std::move(text);
    }
    return append("=== PAL LLM OUTCOME ===\n" + body.dump() + "\n=== END PAL LLM OUTCOME ===\n");
}
}
