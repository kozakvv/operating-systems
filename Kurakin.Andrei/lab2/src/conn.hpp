#pragma once

#include <chrono>
#include <cstddef>
#include <string>
#include <sys/types.h>

namespace chat {

enum class WaitResult { Ready, Timeout, Closed };



class Conn {
public:
    Conn(pid_t host_pid, bool is_host);
    Conn(const Conn&) = delete;
    Conn& operator=(const Conn&) = delete;
    ~Conn();

    void Connect(std::chrono::milliseconds timeout);
    WaitResult WaitReadable(int timeout_millis) const;
    void Read(void* buffer, std::size_t count);
    void Write(const void* buffer, std::size_t count);
    pid_t PeerPid() const;

private:
    pid_t host_pid_;
    bool is_host_;
    int rx_ = -1;
    int tx_ = -1;
    int listen_ = -1;
    bool received_any_ = false;
    pid_t peer_pid_ = 0;
    std::string up_name_;
    std::string down_name_;
};

}
