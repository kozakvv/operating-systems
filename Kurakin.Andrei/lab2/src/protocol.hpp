#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>
#include <sys/types.h>

namespace chat {

constexpr std::uint32_t kMagic = 0x43483136U;
constexpr std::uint32_t kVersion = 2;
constexpr std::size_t kTextSize = 1025;
constexpr int kWaitMillis = 5000;
constexpr int kPollMillis = 200;

enum class MessageKind : std::uint32_t {
    Hello = 1,
    Welcome = 2,
    Chat = 3,
    Forward = 4,
    Bye = 5,
};

enum class Audience : std::uint32_t { Global = 1, Private = 2 };

constexpr int kEveryone = -1;
constexpr int kHost = 0;
constexpr int kClient = 1;

struct WireMessage {
    std::uint32_t magic = kMagic;
    std::uint32_t version = kVersion;
    MessageKind kind = MessageKind::Chat;
    Audience audience = Audience::Global;
    std::int32_t recipient = kEveryone;
    std::int32_t sender_pid = 0;
    std::int64_t sent_millis = 0;
    std::int32_t forwarded_from = 0;
    std::uint64_t serial = 0;
    char text[kTextSize] = {};
};

static_assert(std::is_trivially_copyable_v<WireMessage>);
static_assert(sizeof(WireMessage) < 4096);

std::int64_t NowMillis();
WireMessage MakeMessage(MessageKind kind, Audience audience, pid_t sender,
                        std::string_view text, int recipient = kEveryone);
std::string MessageText(const WireMessage& message);
void Validate(const WireMessage& message);
bool VisibleTo(const WireMessage& message, int role, pid_t host_pid, pid_t client_pid);
bool MatchesConfirmation(const WireMessage& sent, const WireMessage& received);
std::string ErrnoMessage(const std::string& operation);
void Log(const std::string& description);
std::string TransportName();

}
