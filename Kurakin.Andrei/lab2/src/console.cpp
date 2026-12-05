#include "console.hpp"

#include <cerrno>
#include <chrono>
#include <iostream>
#include <mutex>
#include <poll.h>
#include <unistd.h>

namespace chat {
namespace {
std::mutex output_mutex;
}

void PrintEvent(const Event& event, pid_t own_pid) {
    std::lock_guard<std::mutex> guard(output_mutex);
    if (event.type == EventType::Message) {
        const auto& message = event.message;
        const std::string from = message.sender_pid == own_pid ?
                                     "ME" : "PEER";
        std::cout << "CHAT time=" << message.sent_millis
                  << " from=" << from
                  << " scope=" << (message.audience == Audience::Global ?
                                       "GLOBAL" : "PRIVATE")
                  << " to=" << (message.recipient == kEveryone ? "EVERYONE" :
                                    message.recipient == kHost ? "HOST" : "CLIENT")
                  << " forwarded=" << message.forwarded_from
                  << " text=" << MessageText(message) << std::endl;
    } else {
        std::cout << (event.type == EventType::Fatal ? "FATAL " : "STATUS ")
                  << event.description << std::endl;
    }
}

void RunConsoleLoop(const std::function<void(const std::string&)>& action,
                    const std::function<bool()>& finished) {
    {
        std::lock_guard<std::mutex> guard(output_mutex);
        std::cout << "Commands: g <text> (global), p <text> (private), "
                  << "ph <text> (to Host), pc <text> (to Client), "
                  << "ag/aph/apc <text> (asynchronous), "
                  << "f / fp (host forwards last client message), q (exit)"
                  << std::endl;
    }
    bool input_active = true;
    std::string pending;
    while (!TerminationRequested() && !finished()) {
        if (!input_active) {
            usleep(100000);
            continue;
        }
        pollfd descriptor{STDIN_FILENO, POLLIN, 0};
        const int poll_result = poll(&descriptor, 1, 100);
        if (poll_result < 0 && errno == EINTR) {
            continue;
        }
        if (poll_result < 0) {
            Log(ErrnoMessage("poll stdin"));
            break;
        }
        if (poll_result == 0) {
            continue;
        }
        char buffer[1024];
        const ssize_t count = read(STDIN_FILENO, buffer, sizeof(buffer));
        if (count == 0) {
            input_active = false;
            continue;
        }
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            Log(ErrnoMessage("read stdin"));
            break;
        }
        pending.append(buffer, static_cast<std::size_t>(count));
        std::size_t newline;
        while ((newline = pending.find('\n')) != std::string::npos) {
            std::string command = pending.substr(0, newline);
            pending.erase(0, newline + 1);
            if (!command.empty() && command.back() == '\r') {
                command.pop_back();
            }
            if (command == "q" || command == "quit") {
                return;
            }
            action(command);
        }
        if (pending.size() > 8192) {
            Log("Console input line too long; discarded");
            pending.clear();
        }
    }
}

}
