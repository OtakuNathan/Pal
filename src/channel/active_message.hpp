#pragma once
#include <string>
namespace pal::native_v1::channel {
struct ActiveMessage {
    std::string turn, endpoint, id, text;
};
enum class MessageAdmission {
    accepted,
    unavailable,
    missing,
    disabled,
    peer_reply,
    unsupported,
    busy,
    invalid,
    uncertain
};
}
