#include "conn.hpp"
#include "protocol.hpp"

#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <poll.h>
#include <stdexcept>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace chat {
namespace {
void VerifyFifo(int fd) {
    struct stat info{};
    if (fstat(fd, &info) != 0 || !S_ISFIFO(info.st_mode) ||
        info.st_uid != getuid() || (info.st_mode & 0777) != 0600) {
        throw std::runtime_error("Invalid FIFO endpoint");
    }
}
}

Conn::Conn(pid_t host_pid, bool is_host)
    : host_pid_(host_pid), is_host_(is_host),
      up_name_("/tmp/chat_fifo_" + std::to_string(host_pid) + "_up"),
      down_name_("/tmp/chat_fifo_" + std::to_string(host_pid) + "_down") {
    if (is_host_) {
        unlink(up_name_.c_str());
        unlink(down_name_.c_str());
        if (mkfifo(up_name_.c_str(), 0600) != 0) {
            throw std::runtime_error(ErrnoMessage("mkfifo up"));
        }
        if (mkfifo(down_name_.c_str(), 0600) != 0) {
            unlink(up_name_.c_str());
            throw std::runtime_error(ErrnoMessage("mkfifo down"));
        }
    }
    const std::string name = is_host_ ? up_name_ : down_name_;
    rx_ = open(name.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (rx_ == -1) {
        if (is_host_) {
            unlink(up_name_.c_str());
            unlink(down_name_.c_str());
        }
        throw std::runtime_error(ErrnoMessage("open FIFO receive " + name));
    }
    try {
        VerifyFifo(rx_);
    } catch (...) {
        close(rx_);
        rx_ = -1;
        if (is_host_) {
            unlink(up_name_.c_str());
            unlink(down_name_.c_str());
        }
        throw;
    }
}

Conn::~Conn() {
    if (rx_ != -1) {
        close(rx_);
    }
    if (tx_ != -1) {
        close(tx_);
    }
    if (is_host_) {
        unlink(up_name_.c_str());
        unlink(down_name_.c_str());
    }
}

pid_t Conn::PeerPid() const {
    return 0;
}

void Conn::Connect(std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    const std::string name = is_host_ ? down_name_ : up_name_;
    while (std::chrono::steady_clock::now() < deadline) {
        tx_ = open(name.c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
        if (tx_ != -1) {
            VerifyFifo(tx_);
            return;
        }
        if (errno != ENXIO && errno != ENOENT && errno != EINTR) {
            throw std::runtime_error(ErrnoMessage("open FIFO send " + name));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    throw std::runtime_error("5-second FIFO connect timeout");
}

WaitResult Conn::WaitReadable(int timeout_millis) const {
    pollfd descriptor{rx_, static_cast<short>(POLLIN | POLLHUP), 0};
    const int result = poll(&descriptor, 1, timeout_millis);
    if (result == 0 || (result < 0 && errno == EINTR)) {
        return WaitResult::Timeout;
    }
    if (result < 0) {
        throw std::runtime_error(ErrnoMessage("poll FIFO"));
    }
    if (descriptor.revents & (POLLNVAL | POLLERR)) {
        throw std::runtime_error("FIFO poll error");
    }
    if (descriptor.revents & POLLIN) {
        return WaitResult::Ready;
    }


    if (descriptor.revents & POLLHUP) {
        return received_any_ ? WaitResult::Closed : WaitResult::Timeout;
    }
    return WaitResult::Timeout;
}

void Conn::Read(void* buffer, std::size_t count) {
    auto* bytes = static_cast<char*>(buffer);
    std::size_t total = 0;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(kWaitMillis);
    while (total < count && std::chrono::steady_clock::now() < deadline) {
        const ssize_t result = read(rx_, bytes + total, count - total);
        if (result > 0) {
            total += static_cast<std::size_t>(result);
            continue;
        }
        if (result == 0) {
            throw std::runtime_error("FIFO peer disconnected");
        }
        if (errno != EAGAIN && errno != EINTR) {
            throw std::runtime_error(ErrnoMessage("read FIFO"));
        }
        pollfd descriptor{rx_, POLLIN, 0};
        poll(&descriptor, 1, 100);
    }
    if (total != count) {
        throw std::runtime_error("5-second FIFO read timeout; partial frame");
    }
    received_any_ = true;
}

void Conn::Write(const void* buffer, std::size_t count) {

    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(kWaitMillis);
    while (std::chrono::steady_clock::now() < deadline) {
        const ssize_t written = write(tx_, buffer, count);
        if (written == static_cast<ssize_t>(count)) {
            return;
        }
        if (written >= 0) {
            throw std::runtime_error("Partial FIFO frame write");
        }
        if (errno != EAGAIN && errno != EINTR) {
            throw std::runtime_error(ErrnoMessage("write FIFO"));
        }
        pollfd descriptor{tx_, POLLOUT, 0};
        poll(&descriptor, 1, 100);
    }
    throw std::runtime_error("5-second FIFO write timeout");
}

}
