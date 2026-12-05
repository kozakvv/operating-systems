#pragma once

#include "conn.hpp"

#include <chrono>
#include <cstddef>
#include <memory>
#include <semaphore.h>
#include <string>
#include <sys/types.h>

namespace chat {


class NamedSemaphores {
public:
    NamedSemaphores(pid_t host_pid, bool is_host);
    ~NamedSemaphores();
    NamedSemaphores(const NamedSemaphores&) = delete;
    NamedSemaphores& operator=(const NamedSemaphores&) = delete;

    sem_t* Rx() const { return is_host_ ? up_ : down_; }
    sem_t* Tx() const { return is_host_ ? down_ : up_; }

private:
    bool is_host_;
    sem_t* up_ = SEM_FAILED;
    sem_t* down_ = SEM_FAILED;
    std::string up_name_;
    std::string down_name_;
};

class Channel {
public:
    Channel(pid_t host_pid, bool is_host);
    void Connect(std::chrono::milliseconds timeout = std::chrono::milliseconds(5000));
    WaitResult Receive(void* message, std::size_t size, int timeout_millis = 200);
    void Send(const void* message, std::size_t size);
    pid_t PeerPid() const { return conn_.PeerPid(); }

private:
    Conn conn_;
    NamedSemaphores semaphores_;
};

}
