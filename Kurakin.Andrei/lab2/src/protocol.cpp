#include "protocol.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <iostream>
#include <mutex>
#include <stdexcept>

namespace chat {
namespace {
std::mutex log_mutex;

bool ValidUtf8(std::string_view input) {
    std::size_t index = 0;
    while (index < input.size()) {
        const unsigned char first = static_cast<unsigned char>(input[index]);
        if (first <= 0x7f) {
            ++index;
            continue;
        }
        unsigned length = 0;
        std::uint32_t value = 0;
        std::uint32_t minimum = 0;
        if (first >= 0xc2 && first <= 0xdf) {
            length = 2;
            minimum = 0x80;
            value = first & 0x1f;
        } else if (first >= 0xe0 && first <= 0xef) {
            length = 3;
            minimum = 0x800;
            value = first & 0x0f;
        } else if (first >= 0xf0 && first <= 0xf4) {
            length = 4;
            minimum = 0x10000;
            value = first & 0x07;
        } else {
            return false;
        }
        if (input.size() - index < length) {
            return false;
        }
        for (unsigned offset = 1; offset < length; ++offset) {
            const unsigned char next = static_cast<unsigned char>(input[index + offset]);
            if ((next & 0xc0) != 0x80) {
                return false;
            }
            value = (value << 6) | (next & 0x3f);
        }
        if (value < minimum || (value >= 0xd800 && value <= 0xdfff) ||
            value > 0x10ffff) {
            return false;
        }
        index += length;
    }
    return true;
}

bool ContainsVisibleText(std::string_view text) {
    std::size_t index = 0;
    while (index < text.size()) {
        const unsigned char ch = static_cast<unsigned char>(text[index]);
        if (ch < 0x80) {
            if (ch > 0x20 && ch != 0x7f) {
                return true;
            }
            ++index;
        } else if (index + 2 < text.size() &&
                   static_cast<unsigned char>(text[index]) == 0xe3 &&
                   static_cast<unsigned char>(text[index + 1]) == 0x80 &&
                   static_cast<unsigned char>(text[index + 2]) == 0x80) {
            index += 3;
        } else if (index + 1 < text.size() &&
                   static_cast<unsigned char>(text[index]) == 0xc2 &&
                   static_cast<unsigned char>(text[index + 1]) == 0xa0) {
            index += 2;
        } else {
            return true;
        }
    }
    return false;
}
}

std::int64_t NowMillis() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

WireMessage MakeMessage(MessageKind kind, Audience audience, pid_t sender,
                        std::string_view text, int recipient) {
    if (text.size() >= kTextSize) {
        throw std::invalid_argument("Message exceeds 1024 UTF-8 bytes");
    }
    WireMessage message{};
    message.kind = kind;
    message.audience = audience;
    message.recipient = recipient;
    message.sender_pid = static_cast<std::int32_t>(sender);
    message.sent_millis = NowMillis();
    message.serial = kind == MessageKind::Chat || kind == MessageKind::Forward ? 1 : 0;
    std::copy(text.begin(), text.end(), message.text);
    Validate(message);
    return message;
}

std::string MessageText(const WireMessage& message) {
    const auto* end = static_cast<const char*>(
        std::memchr(message.text, '\0', sizeof(message.text)));
    if (end == nullptr) {
        throw std::runtime_error("Message has no null terminator");
    }
    return std::string(message.text, end);
}

void Validate(const WireMessage& message) {
    if (message.magic != kMagic || message.version != kVersion ||
        message.kind < MessageKind::Hello || message.kind > MessageKind::Bye ||
        (message.audience != Audience::Global && message.audience != Audience::Private) ||
        message.sender_pid <= 0) {
        throw std::runtime_error("Invalid IPC message header");
    }
    if ((message.audience == Audience::Global && message.recipient != kEveryone) ||
        (message.audience == Audience::Private &&
         message.recipient != kHost && message.recipient != kClient)) {
        throw std::runtime_error("Invalid message recipient");
    }
    const std::string text = MessageText(message);
    if (!ValidUtf8(text)) {
        throw std::runtime_error("Invalid UTF-8 message");
    }
    if ((message.kind == MessageKind::Chat || message.kind == MessageKind::Forward) &&
        (!ContainsVisibleText(text) || message.serial == 0)) {
        throw std::runtime_error("Empty message or invalid sequence number");
    }
    if (message.kind == MessageKind::Forward && message.forwarded_from <= 0) {
        throw std::runtime_error("Missing original message sender");
    }
}

bool VisibleTo(const WireMessage& message, int role, pid_t host_pid, pid_t client_pid) {
    if (role != kHost && role != kClient) {
        return false;
    }
    if (message.audience == Audience::Global) {
        return true;
    }
    return message.recipient == role ||
           message.sender_pid == (role == kHost ? host_pid : client_pid);
}

bool MatchesConfirmation(const WireMessage& sent, const WireMessage& received) {
    return sent.kind == received.kind &&
           sent.audience == received.audience &&
           sent.recipient == received.recipient &&
           sent.sender_pid == received.sender_pid &&
           sent.forwarded_from == received.forwarded_from &&
           sent.serial == received.serial &&
           sent.sent_millis == received.sent_millis &&
           MessageText(sent) == MessageText(received);
}

std::string ErrnoMessage(const std::string& operation) {
    const int error = errno;
    return operation + ": " + std::string(std::strerror(error));
}

void Log(const std::string& description) {
    std::lock_guard<std::mutex> lock(log_mutex);
    std::cerr << "[chat " << NowMillis() << "] " << description << std::endl;
}

std::string TransportName() {
#ifdef CHAT_TRANSPORT_NAME
    return CHAT_TRANSPORT_NAME;
#else
    return "unknown";
#endif
}

}
