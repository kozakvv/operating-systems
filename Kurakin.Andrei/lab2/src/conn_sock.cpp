#include "conn.hpp"
#include "protocol.hpp"

#include <cerrno>
#include <chrono>
#include <cstring>
#include <poll.h>
#include <stdexcept>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace chat {
namespace {

pid_t VerifiedPeer(int descriptor) {
    ucred credentials{};
    socklen_t size = sizeof(credentials);
    if (getsockopt(descriptor, SOL_SOCKET, SO_PEERCRED,
                   &credentials, &size) != 0) {
        throw std::runtime_error(ErrnoMessage("SO_PEERCRED"));
    }
    if (size != sizeof(credentials) || credentials.uid != getuid() ||
        credentials.pid <= 0) {
        throw std::runtime_error("Invalid UNIX socket peer credentials");
    }
    return credentials.pid;
}


sockaddr_un SocketAddress(const std::string& path) {
    sockaddr_un result{};
    result.sun_family = AF_UNIX;
    if (path.size() >= sizeof(result.sun_path)) {
        throw std::runtime_error("UNIX socket path too long");
    }
    std::memcpy(result.sun_path, path.c_str(), path.size() + 1);
    return result;
}

}

Conn::Conn(pid_t host_pid, bool is_host)
    : host_pid_(host_pid), is_host_(is_host),
      up_name_("/tmp/chat_sock_" + std::to_string(host_pid) + ".sock") {
    if (is_host_) {
        listen_ = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (listen_ == -1) {
            throw std::runtime_error(ErrnoMessage("socket listen"));
        }
        unlink(up_name_.c_str());
        const sockaddr_un address = SocketAddress(up_name_);
        if (bind(listen_, reinterpret_cast<const sockaddr*>(&address),
                 sizeof(address)) != 0 ||
            chmod(up_name_.c_str(), 0600) != 0 || listen(listen_, 1) != 0) {
            const auto error = ErrnoMessage("bind/listen UNIX socket");
            close(listen_);
            listen_ = -1;
            unlink(up_name_.c_str());
            throw std::runtime_error(error);
        }
    } else {
        rx_ = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (rx_ == -1) {
            throw std::runtime_error(ErrnoMessage("socket client"));
        }
        tx_ = rx_;
    }
}

Conn::~Conn() {
    if (rx_ != -1) {
        close(rx_);
    }
    if (listen_ != -1) {
        close(listen_);
    }
    if (is_host_) {
        unlink(up_name_.c_str());
    }
}

pid_t Conn::PeerPid() const {
    return peer_pid_;
}

void Conn::Connect(std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    if (is_host_) {
        while (std::chrono::steady_clock::now() < deadline) {
            rx_ = accept4(listen_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
            if (rx_ >= 0) {
                tx_ = rx_;
                peer_pid_ = VerifiedPeer(rx_);
                return;
            }
            if (errno != EAGAIN && errno != EINTR) {
                throw std::runtime_error(ErrnoMessage("accept4"));
            }
            pollfd descriptor{listen_, POLLIN, 0};
            poll(&descriptor, 1, 100);
        }
        throw std::runtime_error("5-second UNIX socket accept timeout");
    }
    const sockaddr_un address = SocketAddress(up_name_);
    struct stat info{};
    if (lstat(up_name_.c_str(), &info) != 0 || !S_ISSOCK(info.st_mode) ||
        info.st_uid != getuid() || (info.st_mode & 0777) != 0600) {
        throw std::runtime_error("Invalid UNIX socket endpoint");
    }
    while (std::chrono::steady_clock::now() < deadline) {
        if (connect(rx_, reinterpret_cast<const sockaddr*>(&address),
                    sizeof(address)) == 0 || errno == EISCONN) {
            peer_pid_ = VerifiedPeer(rx_);
            return;
        }
        if (errno == EINPROGRESS || errno == EALREADY) {
            pollfd descriptor{rx_, POLLOUT, 0};
            const int result = poll(&descriptor, 1, 100);
            if (result > 0) {
                int error = 0;
                socklen_t size = sizeof(error);
                if (getsockopt(rx_, SOL_SOCKET, SO_ERROR, &error, &size) == 0 &&
                    error == 0) {
                    peer_pid_ = VerifiedPeer(rx_);
                    return;
                }
                if (error != 0 && error != ENOENT && error != ECONNREFUSED) {
                    throw std::runtime_error("Socket connect SO_ERROR=" +
                                             std::to_string(error));
                }
            }
        } else if (errno != ENOENT && errno != ECONNREFUSED && errno != EINTR) {
            throw std::runtime_error(ErrnoMessage("connect UNIX socket"));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    throw std::runtime_error("5-second UNIX socket connect timeout");
}

WaitResult Conn::WaitReadable(int timeout_millis) const {
    pollfd descriptor{rx_, static_cast<short>(POLLIN | POLLHUP | POLLRDHUP), 0};
    const int result = poll(&descriptor, 1, timeout_millis);
    if (result == 0 || (result < 0 && errno == EINTR)) {
        return WaitResult::Timeout;
    }
    if (result < 0) {
        throw std::runtime_error(ErrnoMessage("poll socket"));
    }
    if (descriptor.revents & (POLLERR | POLLNVAL)) {
        throw std::runtime_error("Socket error / disconnected");
    }
    if (descriptor.revents & POLLIN) {
        return WaitResult::Ready;
    }
    return (descriptor.revents & (POLLHUP | POLLRDHUP)) ?
               WaitResult::Closed : WaitResult::Timeout;
}

void Conn::Read(void* buffer, std::size_t count) {
    auto* bytes = static_cast<char*>(buffer);
    std::size_t received = 0;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(kWaitMillis);
    while (received < count && std::chrono::steady_clock::now() < deadline) {
        const ssize_t result = recv(rx_, bytes + received, count - received, 0);
        if (result > 0) {
            received += static_cast<std::size_t>(result);
            continue;
        }
        if (result == 0) {
            throw std::runtime_error("Socket peer disconnected while reading");
        }
        if (errno != EAGAIN && errno != EINTR) {
            throw std::runtime_error(ErrnoMessage("recv"));
        }
        pollfd descriptor{rx_, POLLIN, 0};
        poll(&descriptor, 1, 100);
    }
    if (received != count) {
        throw std::runtime_error("5-second socket read timeout; partial frame");
    }
}

void Conn::Write(const void* buffer, std::size_t count) {
    const auto* bytes = static_cast<const char*>(buffer);
    std::size_t sent = 0;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(kWaitMillis);
    while (sent < count && std::chrono::steady_clock::now() < deadline) {
        const ssize_t result = send(tx_, bytes + sent, count - sent, MSG_NOSIGNAL);
        if (result > 0) {
            sent += static_cast<std::size_t>(result);
            continue;
        }
        if (result < 0 && errno != EAGAIN && errno != EINTR) {
            throw std::runtime_error(ErrnoMessage("send"));
        }
        pollfd descriptor{tx_, POLLOUT, 0};
        poll(&descriptor, 1, 100);
    }
    if (sent != count) {
        throw std::runtime_error("5-second socket write timeout");
    }
}

}
