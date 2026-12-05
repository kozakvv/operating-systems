#pragma once

#include "protocol.hpp"
#include "synchronization.hpp"

#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <sys/types.h>

namespace chat {

enum class EventType { Status, Message, Fatal, Connection };

struct Event {
    EventType type = EventType::Status;
    std::string description;
    WireMessage message{};
    bool connected = false;
};

using EventCallback = std::function<void(const Event&)>;

void BlockHandshakeSignal();
void InstallStopHandlers();
bool TerminationRequested();

class HostService {
public:
    explicit HostService(EventCallback callback);
    ~HostService();
    HostService(const HostService&) = delete;
    HostService& operator=(const HostService&) = delete;

    void Start();
    void Stop();
    bool Send(std::string_view text, Audience audience);
    bool SendTo(std::string_view text, int recipient);
    bool QueueSendTo(std::string_view text, int recipient);
    bool QueueForwardTo(const WireMessage& original, int recipient);
    bool ForwardLast(Audience audience);
    bool Forward(const WireMessage& original, Audience audience);
    bool ForwardTo(const WireMessage& original, int recipient);
    pid_t Pid() const { return host_pid_; }
    bool Connected() const { return connected_.load(); }

private:
    struct Outgoing {
        WireMessage message;
        std::chrono::steady_clock::time_point deadline;
    };
    void Run();
    void Publish(const Event& event) const;
    bool Dispatch(WireMessage message);
    bool Enqueue(WireMessage message);

    EventCallback callback_;
    const pid_t host_pid_;
    std::thread worker_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> connected_{false};
    std::atomic<pid_t> client_pid_{0};
    std::atomic<std::uint64_t> counter_{0};
    std::atomic<bool> write_failed_{false};
    std::mutex channel_mutex_;
    std::shared_ptr<Channel> channel_;
    std::mutex write_mutex_;
    std::mutex queue_mutex_;
    std::deque<Outgoing> outgoing_;
    std::mutex latest_mutex_;
    WireMessage latest_client_{};
    bool have_latest_ = false;
};

class ClientService {
public:
    ClientService(pid_t host_pid, EventCallback callback);
    ~ClientService();
    ClientService(const ClientService&) = delete;
    ClientService& operator=(const ClientService&) = delete;

    void Start();
    void Stop();
    bool Send(std::string_view text, Audience audience);
    bool SendTo(std::string_view text, int recipient);
    bool QueueSendTo(std::string_view text, int recipient);
    bool Connected() const { return connected_.load(); }
    bool Finished() const { return finished_.load(); }
    bool HadFailure() const { return failed_.load(); }

private:
    struct Outgoing {
        WireMessage message;
        std::chrono::steady_clock::time_point deadline;
    };
    struct Pending {
        WireMessage message;
        std::chrono::steady_clock::time_point deadline;
    };
    void Run();
    void Publish(const Event& event) const;
    bool Dispatch(WireMessage message);
    bool Enqueue(WireMessage message);

    const pid_t host_pid_;
    EventCallback callback_;
    std::thread worker_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> connected_{false};
    std::atomic<bool> finished_{false};
    std::atomic<bool> failed_{false};
    std::atomic<std::uint64_t> counter_{0};
    std::mutex channel_mutex_;
    std::shared_ptr<Channel> channel_;
    std::mutex write_mutex_;
    std::mutex queue_mutex_;
    std::deque<Outgoing> outgoing_;
    std::mutex pending_mutex_;
    std::map<std::uint64_t, Pending> pending_;
};

}
