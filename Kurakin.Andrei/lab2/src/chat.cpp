#include "chat.hpp"
#include "process.hpp"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <pthread.h>
#include <stdexcept>
#include <sys/stat.h>
#include <string>
#include <sys/file.h>
#include <time.h>
#include <unistd.h>

namespace chat {
namespace {

volatile sig_atomic_t requested_stop = 0;

extern "C" void StopSignalHandler(int) {
    requested_stop = 1;
}

void Show(const EventCallback& callback, const Event& event) {
    if (event.type != EventType::Message) {
        Log(event.description);
    }
    if (callback) {
        callback(event);
    }
}

Event Status(std::string description) {
    Event event;
    event.type = EventType::Status;
    event.description = std::move(description);
    return event;
}

Event Fatal(std::string description) {
    Event event;
    event.type = EventType::Fatal;
    event.description = std::move(description);
    return event;
}

Event Connection(bool connected) {
    Event event;
    event.type = EventType::Connection;
    event.connected = connected;
    event.description = connected ? "Connected" : "Disconnected";
    return event;
}

Event Chat(const WireMessage& message) {
    Event event;
    event.type = EventType::Message;
    event.message = message;
    return event;
}

std::string SlotPath(pid_t host_pid) {
    return "/tmp/chat_slot_" + std::to_string(host_pid) + ".lock";
}

class ClientSlot {
public:
    explicit ClientSlot(pid_t host_pid) {
        const std::string path = SlotPath(host_pid);
        descriptor_ = open(path.c_str(), O_RDWR | O_CLOEXEC | O_NOFOLLOW);
        if (descriptor_ == -1) {
            throw std::runtime_error(ErrnoMessage("Open host admission lock"));
        }
        struct stat info{};
        if (fstat(descriptor_, &info) != 0 || !S_ISREG(info.st_mode) ||
            info.st_uid != getuid() || (info.st_mode & 0777) != 0600) {
            close(descriptor_);
            descriptor_ = -1;
            throw std::runtime_error("Invalid host admission lock");
        }
        if (flock(descriptor_, LOCK_EX | LOCK_NB) != 0) {
            const int error = errno;
            close(descriptor_);
            descriptor_ = -1;
            if (error == EWOULDBLOCK) {
                throw std::runtime_error("Host already has its one permitted client");
            }
            errno = error;
            throw std::runtime_error(ErrnoMessage("flock admission lock"));
        }
    }

    ClientSlot(const ClientSlot&) = delete;
    ClientSlot& operator=(const ClientSlot&) = delete;
    ~ClientSlot() {
        if (descriptor_ >= 0) {
            close(descriptor_);
        }
    }

private:
    int descriptor_ = -1;
};

int IdleSeconds() {
    const char* override_value = std::getenv("CHAT_TEST_IDLE_SECONDS");
    if (!override_value) {
        return 60;
    }
    try {
        const int seconds = std::stoi(override_value);
        return seconds > 0 && seconds <= 60 ? seconds : 60;
    } catch (const std::exception&) {
        return 60;
    }
}

}

void BlockHandshakeSignal() {
    sigset_t blocked;
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGUSR1);
    const int result = pthread_sigmask(SIG_BLOCK, &blocked, nullptr);
    if (result != 0) {
        throw std::runtime_error("pthread_sigmask failed: " +
                                 std::to_string(result));
    }
}

void InstallStopHandlers() {
    struct sigaction action{};
    action.sa_handler = StopSignalHandler;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGINT, &action, nullptr) != 0 ||
        sigaction(SIGTERM, &action, nullptr) != 0) {
        throw std::runtime_error(ErrnoMessage("sigaction"));
    }
    struct sigaction ignore_pipe{};
    ignore_pipe.sa_handler = SIG_IGN;
    sigemptyset(&ignore_pipe.sa_mask);
    if (sigaction(SIGPIPE, &ignore_pipe, nullptr) != 0) {
        throw std::runtime_error(ErrnoMessage("sigaction SIGPIPE"));
    }
}

bool TerminationRequested() {
    return requested_stop != 0;
}

HostService::HostService(EventCallback callback)
    : callback_(std::move(callback)), host_pid_(getpid()) {
    channel_ = std::make_shared<Channel>(host_pid_, true);
    const std::string path = SlotPath(host_pid_);
    const int descriptor = open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW,
                                0600);
    if (descriptor == -1) {
        throw std::runtime_error(ErrnoMessage("Create host admission lock"));
    }
    struct stat info{};
    if (fstat(descriptor, &info) != 0 || !S_ISREG(info.st_mode) ||
        info.st_uid != getuid() || (info.st_mode & 0777) != 0600) {
        close(descriptor);
        throw std::runtime_error("Invalid host admission lock");
    }
    close(descriptor);
}

HostService::~HostService() {
    Stop();
}

void HostService::Publish(const Event& event) const {
    Show(callback_, event);
}

void HostService::Start() {
    worker_ = std::thread(&HostService::Run, this);
}

void HostService::Stop() {
    stop_.store(true);
    {
        std::lock_guard<std::mutex> writer(write_mutex_);
        if (connected_.load()) {
            std::shared_ptr<Channel> channel;
            {
                std::lock_guard<std::mutex> state(channel_mutex_);
                channel = channel_;
            }
            if (channel) {
                try {
                    const WireMessage bye = MakeMessage(
                        MessageKind::Bye, Audience::Global, host_pid_, "Host left");
                    channel->Send(&bye, sizeof(bye));
                } catch (const std::exception& error) {
                    Log(std::string("Host shutdown notification: ") + error.what());
                }
            }
        }
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    connected_.store(false);
    std::lock_guard<std::mutex> state(channel_mutex_);
    channel_.reset();
    unlink(SlotPath(host_pid_).c_str());
}

bool HostService::Dispatch(WireMessage message) {
    std::lock_guard<std::mutex> writer(write_mutex_);
    if (!connected_.load()) {
        Publish(Status("Cannot send: client is not connected"));
        return false;
    }
    std::shared_ptr<Channel> channel;
    {
        std::lock_guard<std::mutex> state(channel_mutex_);
        channel = channel_;
    }
    if (!channel) {
        Publish(Status("Cannot send: channel is no longer available"));
        return false;
    }
    message.serial = ++counter_;
    try {
        Validate(message);
        const bool local_only = message.audience == Audience::Private &&
                                message.recipient == kHost;
        if (!local_only) {
            channel->Send(&message, sizeof(message));
        }
        Publish(Chat(message));
        return true;
    } catch (const std::exception& error) {
        write_failed_.store(true);
        Publish(Fatal(std::string("Send failed; disconnecting: ") + error.what()));
        return false;
    }
}

bool HostService::Send(std::string_view text, Audience audience) {
    return SendTo(text, audience == Audience::Global ? kEveryone : kClient);
}

bool HostService::SendTo(std::string_view text, int recipient) {
    try {
        const Audience audience = recipient == kEveryone ? Audience::Global : Audience::Private;
        return Dispatch(MakeMessage(MessageKind::Chat, audience, host_pid_, text, recipient));
    } catch (const std::exception& error) {
        Publish(Status(error.what()));
        return false;
    }
}

bool HostService::Enqueue(WireMessage message) {
    if (!connected_.load()) {
        Publish(Status("Not connected"));
        return false;
    }
    std::lock_guard<std::mutex> guard(queue_mutex_);
    if (outgoing_.size() >= 64) {
        Publish(Status("Outgoing queue full"));
        return false;
    }
    outgoing_.push_back({std::move(message), std::chrono::steady_clock::now() +
                                              std::chrono::milliseconds(kWaitMillis)});
    return true;
}

bool HostService::QueueSendTo(std::string_view text, int recipient) {
    try {
        const Audience audience = recipient == kEveryone ? Audience::Global : Audience::Private;
        return Enqueue(MakeMessage(MessageKind::Chat, audience, host_pid_, text, recipient));
    } catch (const std::exception& error) {
        Publish(Status(error.what()));
        return false;
    }
}

bool HostService::QueueForwardTo(const WireMessage& original, int recipient) {
    if (original.kind != MessageKind::Chat ||
        original.sender_pid != client_pid_.load()) {
        Publish(Status("Only client messages can be forwarded"));
        return false;
    }
    WireMessage message = original;
    message.kind = MessageKind::Forward;
    message.audience = recipient == kEveryone ? Audience::Global : Audience::Private;
    message.recipient = recipient;
    message.sender_pid = host_pid_;
    message.forwarded_from = original.sender_pid;
    message.sent_millis = NowMillis();
    return Enqueue(message);
}

bool HostService::ForwardLast(Audience audience) {
    WireMessage original;
    {
        std::lock_guard<std::mutex> lock(latest_mutex_);
        if (!have_latest_) {
            Publish(Status("Cannot forward: no client message received yet"));
            return false;
        }
        original = latest_client_;
    }
    return Forward(original, audience);
}

bool HostService::Forward(const WireMessage& original, Audience audience) {
    return ForwardTo(original, audience == Audience::Global ? kEveryone : kClient);
}

bool HostService::ForwardTo(const WireMessage& original, int recipient) {
    if (original.kind != MessageKind::Chat ||
        original.sender_pid != client_pid_.load()) {
        Publish(Status("Only messages from the active client can be forwarded"));
        return false;
    }
    WireMessage forwarded = original;
    forwarded.kind = MessageKind::Forward;
    forwarded.audience = recipient == kEveryone ? Audience::Global : Audience::Private;
    forwarded.recipient = recipient;
    forwarded.sender_pid = host_pid_;
    forwarded.forwarded_from = original.sender_pid;
    forwarded.sent_millis = NowMillis();
    return Dispatch(forwarded);
}

void HostService::Run() {
    Publish(Status("Host ready: pid=" + std::to_string(host_pid_) +
                   " transport=" + TransportName() + " waiting for SIGUSR1"));
    const int inactivity_seconds = IdleSeconds();
    try {
        sigset_t handshake_set;
        sigemptyset(&handshake_set);
        sigaddset(&handshake_set, SIGUSR1);
        while (!stop_.load()) {
            siginfo_t info{};
            timespec interval{0, 200000000};

            const int signal = sigtimedwait(&handshake_set, &info, &interval);
            if (signal < 0) {
                if (errno == EAGAIN || errno == EINTR) {
                    continue;
                }
                throw std::runtime_error(ErrnoMessage("sigtimedwait"));
            }
            if (signal != SIGUSR1 || info.si_pid <= 0) {
                continue;
            }
            const pid_t candidate = info.si_pid;
            if (info.si_uid != getuid() || candidate == host_pid_) {
                continue;
            }
            Publish(Status("SIGUSR1 handshake received from pid=" +
                           std::to_string(candidate)));
            std::shared_ptr<Channel> channel;
            {
                std::lock_guard<std::mutex> state(channel_mutex_);
                channel = channel_;
            }
            if (!channel) {
                break;
            }
            try {
                ProcessHandle client_handle(candidate);
                channel->Connect();
                if (!client_handle.Alive() ||
                    (channel->PeerPid() > 0 && channel->PeerPid() != candidate)) {
                    throw std::runtime_error("Invalid client process identity");
                }
                const auto handshake_deadline = std::chrono::steady_clock::now() +
                                                std::chrono::milliseconds(kWaitMillis);
                bool received_hello = false;
                while (!stop_.load() &&
                       std::chrono::steady_clock::now() < handshake_deadline) {
                    WireMessage hello{};
                    const WaitResult result = channel->Receive(
                        &hello, sizeof(hello), kPollMillis);
                    if (result == WaitResult::Closed) {
                        throw std::runtime_error("Client disconnected during Hello");
                    }
                    if (result == WaitResult::Timeout) {
                        if (!client_handle.Alive()) {
                            throw std::runtime_error("Client closed during handshake");
                        }
                        continue;
                    }
                    Validate(hello);
                    if (hello.kind == MessageKind::Hello &&
                        hello.sender_pid == candidate) {
                        received_hello = true;
                        break;
                    }
                    Publish(Status("Unexpected message during handshake ignored"));
                }
                if (!received_hello) {
                    throw std::runtime_error("5-second timeout waiting for client Hello");
                }
                const WireMessage welcome = MakeMessage(
                    MessageKind::Welcome, Audience::Global, host_pid_, "Welcome");
                channel->Send(&welcome, sizeof(welcome));
                client_pid_.store(candidate);
                connected_.store(true);
                Publish(Connection(true));
                Publish(Status("Client connected: pid=" + std::to_string(candidate)));
                auto last_activity = std::chrono::steady_clock::now();
                std::uint64_t last_client_serial = 0;
                while (!stop_.load()) {
                    if (write_failed_.load()) {
                        throw std::runtime_error("Outgoing connection failed");
                    }
                    Outgoing queued{};
                    bool have_queued = false;
                    {
                        std::lock_guard<std::mutex> guard(queue_mutex_);
                        if (!outgoing_.empty()) {
                            queued = std::move(outgoing_.front());
                            outgoing_.pop_front();
                            have_queued = true;
                        }
                    }
                    if (have_queued) {
                        if (std::chrono::steady_clock::now() >= queued.deadline ||
                            !Dispatch(std::move(queued.message))) {
                            throw std::runtime_error("Outgoing message timeout");
                        }
                    }
                    WireMessage message{};
                    const WaitResult result = channel->Receive(
                        &message, sizeof(message), have_queued ? 0 : kPollMillis);
                    if (result == WaitResult::Closed) {
                        Publish(Status("Client channel disconnected"));
                        break;
                    }
                    if (result == WaitResult::Ready) {
                        Validate(message);
                        if (message.sender_pid != candidate) {
                            Publish(Status("Ignored message with unexpected sender PID"));
                            continue;
                        }
                        if (message.kind == MessageKind::Bye) {
                            Publish(Status("Client left normally"));
                            break;
                        }
                        if (message.kind == MessageKind::Chat) {
                            if (message.serial <= last_client_serial) {
                                Publish(Status("Duplicate or out-of-order client message ignored"));
                                continue;
                            }
                            last_client_serial = message.serial;
                            last_activity = std::chrono::steady_clock::now();
                            {
                                std::lock_guard<std::mutex> lock(latest_mutex_);
                                latest_client_ = message;
                                have_latest_ = true;
                            }
                            if (VisibleTo(message, kHost, host_pid_, candidate)) {
                                Publish(Chat(message));
                            }
                            {
                                std::lock_guard<std::mutex> writer(write_mutex_);
                                channel->Send(&message, sizeof(message));
                            }
                        } else {
                            Publish(Status("Unexpected client packet ignored"));
                        }
                    }
                    if (std::chrono::steady_clock::now() - last_activity >=
                        std::chrono::seconds(inactivity_seconds)) {
                        if (client_handle.Alive()) {
                            client_handle.Signal(SIGKILL);
                        }
                        Publish(Status("Client inactive for " +
                                       std::to_string(inactivity_seconds) +
                                       " seconds; SIGKILL sent to pid=" +
                                       std::to_string(candidate)));
                        break;
                    }
                }
            } catch (const std::exception& error) {
                Publish(Status(std::string("Client session error: ") + error.what()));
            }
            if (connected_.exchange(false)) {
                Publish(Connection(false));
            }
            client_pid_.store(0);
            {
                std::lock_guard<std::mutex> guard(queue_mutex_);
                outgoing_.clear();
            }
            {
                std::lock_guard<std::mutex> writer(write_mutex_);
                std::lock_guard<std::mutex> state(channel_mutex_);
                channel_.reset();
            }
            channel.reset();
            if (!stop_.load()) {
                write_failed_.store(false);
                auto next = std::make_shared<Channel>(host_pid_, true);
                {
                    std::lock_guard<std::mutex> state(channel_mutex_);
                    channel_ = std::move(next);
                }
                {
                    std::lock_guard<std::mutex> lock(latest_mutex_);
                    have_latest_ = false;
                }
                Publish(Status("Host ready for next one-to-one session"));
            }
        }
    } catch (const std::exception& error) {
        Publish(Fatal(std::string("Host failure: ") + error.what()));
    }
    Publish(Status("Host stopped"));
}

ClientService::ClientService(pid_t host_pid, EventCallback callback)
    : host_pid_(host_pid), callback_(std::move(callback)) {
    if (host_pid_ <= 1) {
        throw std::invalid_argument("Host PID must be greater than one");
    }
}

ClientService::~ClientService() {
    Stop();
}

void ClientService::Publish(const Event& event) const {
    Show(callback_, event);
}

void ClientService::Start() {
    worker_ = std::thread(&ClientService::Run, this);
}

void ClientService::Stop() {
    stop_.store(true);
    {
        std::lock_guard<std::mutex> writer(write_mutex_);
        if (connected_.load()) {
            std::shared_ptr<Channel> channel;
            {
                std::lock_guard<std::mutex> state(channel_mutex_);
                channel = channel_;
            }
            if (channel) {
                try {
                    const WireMessage bye = MakeMessage(
                        MessageKind::Bye, Audience::Global, getpid(), "Client left");
                    channel->Send(&bye, sizeof(bye));
                } catch (const std::exception& error) {
                    Log(std::string("Client shutdown notification: ") + error.what());
                }
            }
        }
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    connected_.store(false);
    std::lock_guard<std::mutex> state(channel_mutex_);
    channel_.reset();
}

bool ClientService::Dispatch(WireMessage message) {
    std::lock_guard<std::mutex> writer(write_mutex_);
    if (!connected_.load()) {
        Publish(Status("Cannot send: client is not yet connected"));
        return false;
    }
    std::shared_ptr<Channel> channel;
    {
        std::lock_guard<std::mutex> state(channel_mutex_);
        channel = channel_;
    }
    if (!channel) {
        Publish(Status("Cannot send: client channel unavailable"));
        return false;
    }
    message.serial = ++counter_;
    try {
        Validate(message);
        {
            std::lock_guard<std::mutex> lock(pending_mutex_);
            pending_.emplace(message.serial, Pending{
                message, std::chrono::steady_clock::now() +
                         std::chrono::milliseconds(kWaitMillis)});
        }
        try {
            channel->Send(&message, sizeof(message));
        } catch (...) {
            std::lock_guard<std::mutex> lock(pending_mutex_);
            pending_.erase(message.serial);
            throw;
        }
        return true;
    } catch (const std::exception& error) {
        failed_.store(true);
        Publish(Fatal(std::string("Client send failed: ") + error.what()));
        stop_.store(true);
        return false;
    }
}

bool ClientService::Enqueue(WireMessage message) {
    if (!connected_.load() || stop_.load()) {
        Publish(Status("Not connected"));
        return false;
    }
    std::lock_guard<std::mutex> guard(queue_mutex_);
    if (outgoing_.size() >= 64) {
        Publish(Status("Outgoing queue full"));
        return false;
    }
    outgoing_.push_back({std::move(message), std::chrono::steady_clock::now() +
                                              std::chrono::milliseconds(kWaitMillis)});
    return true;
}

bool ClientService::QueueSendTo(std::string_view text, int recipient) {
    try {
        const Audience audience = recipient == kEveryone ? Audience::Global : Audience::Private;
        return Enqueue(MakeMessage(MessageKind::Chat, audience, getpid(), text, recipient));
    } catch (const std::exception& error) {
        Publish(Status(error.what()));
        return false;
    }
}

bool ClientService::Send(std::string_view text, Audience audience) {
    return SendTo(text, audience == Audience::Global ? kEveryone : kHost);
}

bool ClientService::SendTo(std::string_view text, int recipient) {
    try {
        const Audience audience = recipient == kEveryone ? Audience::Global : Audience::Private;
        return Dispatch(MakeMessage(MessageKind::Chat, audience, getpid(), text, recipient));
    } catch (const std::exception& error) {
        Publish(Status(error.what()));
        return false;
    }
}

void ClientService::Run() {
    Publish(Status("Client pid=" + std::to_string(getpid()) +
                   " connecting to host pid=" + std::to_string(host_pid_) +
                   " via " + TransportName()));
    try {
        if (kill(host_pid_, 0) != 0 && errno == ESRCH) {
            throw std::runtime_error("Host PID is not running");
        }
        ProcessHandle host_handle(host_pid_);
        if (!host_handle.Alive()) {
            throw std::runtime_error("Host PID is not running");
        }
        ClientSlot admission(host_pid_);
        host_handle.Signal(SIGUSR1);
        Publish(Status("SIGUSR1 sent to host"));
        auto channel = std::make_shared<Channel>(host_pid_, false);
        {
            std::lock_guard<std::mutex> state(channel_mutex_);
            channel_ = channel;
        }
        channel->Connect();
        if (!host_handle.Alive() ||
            (channel->PeerPid() > 0 && channel->PeerPid() != host_pid_)) {
            throw std::runtime_error("Invalid host process identity");
        }
        const WireMessage hello = MakeMessage(
            MessageKind::Hello, Audience::Global, getpid(), "Client hello");
        channel->Send(&hello, sizeof(hello));
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(kWaitMillis);
        bool welcomed = false;
        while (!stop_.load() && std::chrono::steady_clock::now() < deadline) {
            WireMessage response{};
            const WaitResult result = channel->Receive(
                &response, sizeof(response), kPollMillis);
            if (result == WaitResult::Closed) {
                throw std::runtime_error("Host closed channel during handshake");
            }
            if (result == WaitResult::Timeout) {
                continue;
            }
            Validate(response);
            if (response.kind == MessageKind::Welcome &&
                response.sender_pid == host_pid_) {
                welcomed = true;
                break;
            }
        }
        if (!welcomed && !stop_.load()) {
            throw std::runtime_error("5-second timeout waiting for host Welcome");
        }
        if (!stop_.load()) {
            connected_.store(true);
            Publish(Connection(true));
            Publish(Status("Client connected to host"));
        }
        while (!stop_.load()) {
            Outgoing queued{};
            bool have_queued = false;
            {
                std::lock_guard<std::mutex> guard(queue_mutex_);
                if (!outgoing_.empty()) {
                    queued = std::move(outgoing_.front());
                    outgoing_.pop_front();
                    have_queued = true;
                }
            }
            if (have_queued) {
                if (std::chrono::steady_clock::now() >= queued.deadline ||
                    !Dispatch(std::move(queued.message))) {
                    throw std::runtime_error("Outgoing message timeout");
                }
            }
            WireMessage message{};
            const WaitResult result = channel->Receive(
                &message, sizeof(message), have_queued ? 0 : kPollMillis);
            if (result == WaitResult::Closed) {
                throw std::runtime_error("Host disconnected");
            }
            if (result == WaitResult::Ready) {
                Validate(message);
                if (message.sender_pid == getpid() && message.kind == MessageKind::Chat) {
                    bool confirmed = false;
                    {
                        std::lock_guard<std::mutex> lock(pending_mutex_);
                        const auto found = pending_.find(message.serial);
                        if (found != pending_.end()) {
                            if (!MatchesConfirmation(found->second.message, message)) {
                                throw std::runtime_error("Invalid delivery confirmation");
                            }
                            pending_.erase(found);
                            confirmed = true;
                        }
                    }
                    if (confirmed && VisibleTo(message, kClient, host_pid_, getpid())) {
                        Publish(Chat(message));
                    }
                } else if (message.sender_pid == host_pid_) {
                    if (message.kind == MessageKind::Bye) {
                        Publish(Status("Host closed the session"));
                        break;
                    }
                    if ((message.kind == MessageKind::Chat ||
                         message.kind == MessageKind::Forward) &&
                        VisibleTo(message, kClient, host_pid_, getpid())) {
                        Publish(Chat(message));
                    }
                } else {
                    throw std::runtime_error("Unexpected sender on host channel");
                }
            }
            {
                std::lock_guard<std::mutex> lock(pending_mutex_);
                const auto now = std::chrono::steady_clock::now();
                for (const auto& entry : pending_) {
                    if (now >= entry.second.deadline) {
                        throw std::runtime_error("Delivery confirmation timeout");
                    }
                }
            }
            if (!host_handle.Alive()) {
                throw std::runtime_error("Host process is no longer running");
            }
        }
    } catch (const std::exception& error) {
        if (!stop_.load()) {
            failed_.store(true);
            Publish(Fatal(std::string("Client failure: ") + error.what()));
        }
    }
    if (connected_.exchange(false)) {
        Publish(Connection(false));
    }
    finished_.store(true);
    Publish(Status("Client stopped"));
}

}
