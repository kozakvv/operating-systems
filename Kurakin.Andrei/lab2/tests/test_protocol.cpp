#include "protocol.hpp"

#include <algorithm>
#include <cstring>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

void Check(bool condition, const char* description) {
    if (!condition) {
        throw std::runtime_error(description);
    }
}

void Reject(const std::function<void()>& action, const char* description) {
    bool rejected = false;
    try {
        action();
    } catch (const std::exception&) {
        rejected = true;
    }
    Check(rejected, description);
}

void Run() {
    using namespace chat;
    const pid_t host = 101;
    const pid_t client = 202;
    auto global = MakeMessage(MessageKind::Chat, Audience::Global, client,
                              "Hello", kEveryone);
    global.serial = 7;
    Validate(global);
    Check(VisibleTo(global, kHost, host, client), "Global invisible to host");
    Check(VisibleTo(global, kClient, host, client), "Global invisible to client");
    Check(MatchesConfirmation(global, global), "Equal confirmation rejected");

    auto to_host = MakeMessage(MessageKind::Chat, Audience::Private, client,
                               "Secret", kHost);
    auto to_client = MakeMessage(MessageKind::Chat, Audience::Private, host,
                                 "Secret", kClient);
    auto self_host = MakeMessage(MessageKind::Chat, Audience::Private, host,
                                 "Private local host", kHost);
    auto self_client = MakeMessage(MessageKind::Chat, Audience::Private, client,
                                   "Private local client", kClient);
    Check(VisibleTo(to_host, kHost, host, client), "Host cannot see private message");
    Check(VisibleTo(to_host, kClient, host, client), "Sender cannot see own private message");
    Check(VisibleTo(to_client, kHost, host, client), "Host cannot see sent message");
    Check(VisibleTo(to_client, kClient, host, client), "Client cannot see private message");
    Check(!VisibleTo(self_host, kClient, host, client), "Host-private leaked to client");
    Check(!VisibleTo(self_client, kHost, host, client), "Client-private leaked to host");

    auto confirmed = global;
    confirmed.serial += 1;
    Check(!MatchesConfirmation(global, confirmed), "Wrong serial accepted");
    confirmed = global;
    confirmed.sent_millis += 1;
    Check(!MatchesConfirmation(global, confirmed), "Wrong timestamp accepted");
    confirmed = global;
    confirmed.recipient = kClient;
    Check(!MatchesConfirmation(global, confirmed), "Wrong recipient accepted");
    confirmed = global;
    confirmed.text[0] = 'X';
    Check(!MatchesConfirmation(global, confirmed), "Wrong text accepted");

    auto unicode = MakeMessage(MessageKind::Chat, Audience::Global, client,
                               std::string("Hello ") + "\xf0\x9f\x98\x80");
    Validate(unicode);
    for (const auto& invalid : {std::string("\xc0\xaf", 2),
                                std::string("\xed\xa0\x80", 3),
                                std::string("\xf4\x90\x80\x80", 4),
                                std::string("\xf0\x9f", 2)}) {
        Reject([&] {
            MakeMessage(MessageKind::Chat, Audience::Global, client, invalid);
        }, "Invalid UTF-8 was accepted");
    }
    for (const auto& blank : {std::string(), std::string("  \t\n  "),
                               std::string("\xc2\xa0", 2)}) {
        Reject([&] {
            MakeMessage(MessageKind::Chat, Audience::Global, client, blank);
        }, "Blank message was accepted");
    }
    Reject([&] {
        MakeMessage(MessageKind::Chat, Audience::Global, client,
                    std::string(kTextSize, 'A'));
    }, "Oversized message was accepted");
    Reject([&] {
        MakeMessage(MessageKind::Chat, Audience::Private, client, "bad", 9);
    }, "Invalid private destination accepted");
    Reject([&] {
        MakeMessage(MessageKind::Chat, Audience::Global, client, "bad", kHost);
    }, "Recipient attached to global message");
    global.version = 1;
    Reject([&] { Validate(global); }, "Wrong protocol version accepted");
    global.version = kVersion;
    global.serial = 0;
    Reject([&] { Validate(global); }, "Zero serial accepted");
    global.serial = 1;
    std::memset(global.text, 'A', sizeof(global.text));
    Reject([&] { Validate(global); }, "Unterminated packet accepted");
    std::cout << "PASS protocol: recipients, visibility, acknowledgements, UTF-8, invalid packets" << std::endl;
}

}

int main() {
    try {
        Run();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL protocol: " << error.what() << std::endl;
        return 1;
    }
}
