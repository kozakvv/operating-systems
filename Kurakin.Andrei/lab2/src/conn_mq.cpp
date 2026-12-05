#include "conn.hpp"
#include "protocol.hpp"

#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <mqueue.h>
#include <poll.h>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>
#include <thread>

namespace chat {

Conn::Conn(pid_t host_pid, bool is_host)
    : host_pid_(host_pid), is_host_(is_host),
      up_name_("/chat_mq_" + std::to_string(host_pid) + "_up"),
      down_name_("/chat_mq_" + std::to_string(host_pid) + "_down") {
    if (is_host_) {
        mq_unlink(up_name_.c_str());
        mq_unlink(down_name_.c_str());
    }
    mq_attr attributes{};
    attributes.mq_maxmsg = 10;
    attributes.mq_msgsize = static_cast<long>(sizeof(WireMessage));
    const int flags = O_RDWR | O_NONBLOCK | (is_host_ ? O_CREAT | O_EXCL : 0);
    const auto opening = [&](const std::string& name) -> mqd_t {
        if (is_host_) {
            return mq_open(name.c_str(), flags, 0600, &attributes);
        }
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(kWaitMillis);
        while (std::chrono::steady_clock::now() < deadline) {
            mqd_t handle = mq_open(name.c_str(), flags);
            if (handle != static_cast<mqd_t>(-1)) {
                return handle;
            }
            if (errno != ENOENT && errno != EINTR) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        return static_cast<mqd_t>(-1);
    };
    const std::string receive_name = is_host_ ? up_name_ : down_name_;
    const std::string send_name = is_host_ ? down_name_ : up_name_;
    rx_ = static_cast<int>(opening(receive_name));
    if (rx_ == -1) {
        throw std::runtime_error(ErrnoMessage("mq_open " + receive_name));
    }
    try {
        auto validate_queue = [&](int descriptor) {
            mq_attr actual{};
            struct stat info{};
            if (mq_getattr(static_cast<mqd_t>(descriptor), &actual) != 0 ||
                fstat(descriptor, &info) != 0 ||
                actual.mq_msgsize != static_cast<long>(sizeof(WireMessage)) ||
                actual.mq_maxmsg != 10 || info.st_uid != getuid() ||
                (info.st_mode & 0777) != 0600) {
                throw std::runtime_error("Invalid message queue");
            }
        };
        validate_queue(rx_);
    } catch (...) {
        mq_close(static_cast<mqd_t>(rx_));
        rx_ = -1;
        if (is_host_) {
            mq_unlink(up_name_.c_str());
            mq_unlink(down_name_.c_str());
        }
        throw;
    }
    tx_ = static_cast<int>(opening(send_name));
    if (tx_ == -1) {
        mq_close(static_cast<mqd_t>(rx_));
        rx_ = -1;
        if (is_host_) {
            mq_unlink(up_name_.c_str());
            mq_unlink(down_name_.c_str());
        }
        throw std::runtime_error(ErrnoMessage("mq_open " + send_name));
    }
    mq_attr actual{};
    struct stat info{};
    if (mq_getattr(static_cast<mqd_t>(tx_), &actual) != 0 ||
        fstat(tx_, &info) != 0 ||
        actual.mq_msgsize != static_cast<long>(sizeof(WireMessage)) ||
        actual.mq_maxmsg != 10 || info.st_uid != getuid() ||
        (info.st_mode & 0777) != 0600) {
        mq_close(static_cast<mqd_t>(rx_));
        mq_close(static_cast<mqd_t>(tx_));
        rx_ = -1;
        tx_ = -1;
        if (is_host_) {
            mq_unlink(up_name_.c_str());
            mq_unlink(down_name_.c_str());
        }
        throw std::runtime_error("Invalid message queue");
    }
}

Conn::~Conn() {
    if (rx_ != -1) {
        mq_close(static_cast<mqd_t>(rx_));
    }
    if (tx_ != -1) {
        mq_close(static_cast<mqd_t>(tx_));
    }
    if (is_host_) {
        mq_unlink(up_name_.c_str());
        mq_unlink(down_name_.c_str());
    }
}

pid_t Conn::PeerPid() const {
    return 0;
}

void Conn::Connect(std::chrono::milliseconds timeout) {
    static_cast<void>(timeout);
}

WaitResult Conn::WaitReadable(int timeout_millis) const {
    pollfd descriptor{rx_, POLLIN, 0};
    const int result = poll(&descriptor, 1, timeout_millis);
    if (result == 0 || (result < 0 && errno == EINTR)) {
        return WaitResult::Timeout;
    }
    if (result < 0) {
        throw std::runtime_error(ErrnoMessage("poll mq"));
    }
    if (descriptor.revents & (POLLNVAL | POLLERR)) {
        throw std::runtime_error("Message queue poll failure");
    }
    return (descriptor.revents & POLLIN) ? WaitResult::Ready : WaitResult::Timeout;
}

void Conn::Read(void* buffer, std::size_t count) {
    const ssize_t bytes = mq_receive(static_cast<mqd_t>(rx_),
                                     static_cast<char*>(buffer), count, nullptr);
    if (bytes < 0) {
        throw std::runtime_error(ErrnoMessage("mq_receive"));
    }
    if (static_cast<std::size_t>(bytes) != count) {
        throw std::runtime_error("Unexpected message queue frame length");
    }
}

void Conn::Write(const void* buffer, std::size_t count) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(kWaitMillis);
    while (std::chrono::steady_clock::now() < deadline) {
        if (mq_send(static_cast<mqd_t>(tx_), static_cast<const char*>(buffer),
                    count, 0) == 0) {
            return;
        }
        if (errno != EAGAIN && errno != EINTR) {
            throw std::runtime_error(ErrnoMessage("mq_send"));
        }
        pollfd descriptor{tx_, POLLOUT, 0};
        const int result = poll(&descriptor, 1, 100);
        if (result < 0 && errno != EINTR) {
            throw std::runtime_error(ErrnoMessage("poll mq writable"));
        }
    }
    throw std::runtime_error("5-second mq_send timeout; connection aborted");
}

}
