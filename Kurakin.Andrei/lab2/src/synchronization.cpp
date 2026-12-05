#include "synchronization.hpp"
#include "protocol.hpp"

#include <cerrno>
#include <chrono>
#include <ctime>
#include <fcntl.h>
#include <stdexcept>
#include <thread>

namespace chat {
namespace {

sem_t* OpenSemaphore(const std::string& name, bool create) {
    if (create) {

        sem_unlink(name.c_str());
        sem_t* result = sem_open(name.c_str(), O_CREAT | O_EXCL, 0600, 0);
        if (result == SEM_FAILED) {
            throw std::runtime_error(ErrnoMessage("sem_open create " + name));
        }
        return result;
    }
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(kWaitMillis);
    while (std::chrono::steady_clock::now() < deadline) {
        sem_t* result = sem_open(name.c_str(), 0);
        if (result != SEM_FAILED) {
            return result;
        }
        if (errno != ENOENT && errno != EINTR) {
            throw std::runtime_error(ErrnoMessage("sem_open " + name));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    throw std::runtime_error("5-second timeout opening semaphore " + name);
}


void WaitForCompleteMessage(sem_t* semaphore) {
    timespec deadline{};
    if (clock_gettime(CLOCK_REALTIME, &deadline) != 0) {
        throw std::runtime_error(ErrnoMessage("clock_gettime"));
    }
    deadline.tv_sec += 5;
    while (sem_timedwait(semaphore, &deadline) != 0) {
        if (errno == EINTR) {
            continue;
        }
        if (errno == ETIMEDOUT) {
            throw std::runtime_error("5-second semaphore timeout; message incomplete");
        }
        throw std::runtime_error(ErrnoMessage("sem_timedwait"));
    }
}

}

NamedSemaphores::NamedSemaphores(pid_t host_pid, bool is_host)
    : is_host_(is_host),
      up_name_("/chat_sem_" + std::to_string(host_pid) + "_up"),
      down_name_("/chat_sem_" + std::to_string(host_pid) + "_down") {
    up_ = OpenSemaphore(up_name_, is_host_);
    try {
        down_ = OpenSemaphore(down_name_, is_host_);
    } catch (...) {
        sem_close(up_);
        up_ = SEM_FAILED;
        if (is_host_) {
            sem_unlink(up_name_.c_str());
        }
        throw;
    }
}

NamedSemaphores::~NamedSemaphores() {
    if (up_ != SEM_FAILED) {
        sem_close(up_);
    }
    if (down_ != SEM_FAILED) {
        sem_close(down_);
    }
    if (is_host_) {
        sem_unlink(up_name_.c_str());
        sem_unlink(down_name_.c_str());
    }
}

Channel::Channel(pid_t host_pid, bool is_host)
    : conn_(host_pid, is_host), semaphores_(host_pid, is_host) {}

void Channel::Connect(std::chrono::milliseconds timeout) {
    conn_.Connect(timeout);
}

WaitResult Channel::Receive(void* message, std::size_t size, int timeout_millis) {


    WaitResult result = conn_.WaitReadable(timeout_millis);
    if (result != WaitResult::Ready) {
        return result;
    }


    WaitForCompleteMessage(semaphores_.Rx());
    conn_.Read(message, size);
    return WaitResult::Ready;
}

void Channel::Send(const void* message, std::size_t size) {
    conn_.Write(message, size);
    if (sem_post(semaphores_.Tx()) != 0) {
        throw std::runtime_error(ErrnoMessage("sem_post complete message"));
    }
}

}
