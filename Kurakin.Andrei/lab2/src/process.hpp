#pragma once

#include "protocol.hpp"

#include <cerrno>
#include <poll.h>
#include <signal.h>
#include <stdexcept>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

namespace chat {

class ProcessHandle {
public:
    explicit ProcessHandle(pid_t pid) : pid_(pid) {
        descriptor_ = static_cast<int>(syscall(SYS_pidfd_open, pid, 0));
        if (descriptor_ < 0) {
            throw std::runtime_error(ErrnoMessage("pidfd_open"));
        }
    }

    ~ProcessHandle() {
        if (descriptor_ >= 0) {
            close(descriptor_);
        }
    }

    ProcessHandle(const ProcessHandle&) = delete;
    ProcessHandle& operator=(const ProcessHandle&) = delete;

    bool Alive() const {
        pollfd event{descriptor_, POLLIN, 0};
        int result;
        do {
            result = poll(&event, 1, 0);
        } while (result < 0 && errno == EINTR);
        if (result < 0) {
            throw std::runtime_error(ErrnoMessage("poll pidfd"));
        }
        return result == 0;
    }

    void Signal(int sig) const {
        if (syscall(SYS_pidfd_send_signal, descriptor_, sig, nullptr, 0) != 0) {
            throw std::runtime_error(ErrnoMessage("pidfd_send_signal " +
                                                   std::to_string(pid_)));
        }
    }

private:
    pid_t pid_;
    int descriptor_ = -1;
};

}
