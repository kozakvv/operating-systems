#pragma once

#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace chat_test {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using Milliseconds = std::chrono::milliseconds;

inline void Require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

inline fs::path Root() {
    return fs::read_symlink("/proc/self/exe").parent_path();
}

inline std::string Executable(const std::string& name) {
    return (Root() / name).string();
}

inline void SetCloseOnExec(int descriptor) {
    const int old_flags = fcntl(descriptor, F_GETFD);
    if (old_flags < 0 || fcntl(descriptor, F_SETFD, old_flags | FD_CLOEXEC) < 0) {
        throw std::runtime_error("fcntl(FD_CLOEXEC): " +
                                 std::string(std::strerror(errno)));
    }
}

class Process {
public:
    explicit Process(
        const std::vector<std::string>& arguments,
        const std::vector<std::pair<std::string, std::string>>& environment = {}) {
        Require(!arguments.empty(), "Empty process command");
        int input[2] = {-1, -1};
        int output[2] = {-1, -1};
        if (pipe(input) != 0) {
            throw std::runtime_error("pipe(stdin) failed");
        }
        if (pipe(output) != 0) {
            close(input[0]);
            close(input[1]);
            throw std::runtime_error("pipe(stdout) failed");
        }
        try {
            for (int descriptor : {input[0], input[1], output[0], output[1]}) {
                SetCloseOnExec(descriptor);
            }
        } catch (...) {
            close(input[0]);
            close(input[1]);
            close(output[0]);
            close(output[1]);
            throw;
        }
        pid_ = fork();
        if (pid_ == -1) {
            close(input[0]);
            close(input[1]);
            close(output[0]);
            close(output[1]);
            throw std::runtime_error("fork failed");
        }
        if (pid_ == 0) {
            if (dup2(input[0], STDIN_FILENO) == -1 ||
                dup2(output[1], STDOUT_FILENO) == -1 ||
                dup2(output[1], STDERR_FILENO) == -1) {
                _exit(127);
            }
            close(input[0]);
            close(input[1]);
            close(output[0]);
            close(output[1]);
            for (const auto& item : environment) {
                if (setenv(item.first.c_str(), item.second.c_str(), 1) != 0) {
                    _exit(127);
                }
            }
            std::vector<char*> argv;
            argv.reserve(arguments.size() + 1);
            for (const auto& argument : arguments) {
                argv.push_back(const_cast<char*>(argument.c_str()));
            }
            argv.push_back(nullptr);
            execv(argv.front(), argv.data());
            _exit(127);
        }
        close(input[0]);
        close(output[1]);
        input_ = input[1];
        output_ = output[0];
        reader_ = std::thread([this]() { ReadOutput(); });
    }

    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;

    ~Process() {
        Stop();
    }

    pid_t Pid() const {
        return pid_;
    }

    void Send(const std::string& command) {
        Require(!PollExit(), "Process " + std::to_string(pid_) +
                                 " exited before command: " + command);
        std::lock_guard<std::mutex> lock(send_mutex_);
        const std::string line = command + "\n";
        std::size_t written = 0;
        while (written < line.size()) {
            const ssize_t count = write(input_, line.data() + written,
                                        line.size() - written);
            if (count > 0) {
                written += static_cast<std::size_t>(count);
            } else if (count == -1 && errno == EINTR) {
                continue;
            } else {
                throw std::runtime_error("Cannot send command to pid=" +
                                         std::to_string(pid_) + ": " +
                                         std::strerror(errno));
            }
        }
    }

    std::size_t Expect(const std::string& substring, Milliseconds timeout =
                           Milliseconds(7000), std::size_t since = 0) {
        const auto deadline = Clock::now() + timeout;
        std::unique_lock<std::mutex> lock(lines_mutex_);
        for (;;) {
            for (std::size_t index = since; index < lines_.size(); ++index) {
                if (lines_[index].find(substring) != std::string::npos) {
                    return index;
                }
            }
            if (lines_cv_.wait_until(lock, deadline) == std::cv_status::timeout) {
                std::string output = "Expected '" + substring + "' from pid=" +
                                     std::to_string(pid_) + "; received:\n";
                for (const auto& line : lines_) {
                    output += line + "\n";
                }
                throw std::runtime_error(output);
            }
        }
    }

    std::string Line(std::size_t index) const {
        std::lock_guard<std::mutex> lock(lines_mutex_);
        Require(index < lines_.size(), "Log line index out of range");
        return lines_[index];
    }

    std::vector<std::string> Lines() const {
        std::lock_guard<std::mutex> lock(lines_mutex_);
        return lines_;
    }

    bool WaitExit(Milliseconds timeout) {
        const auto deadline = Clock::now() + timeout;
        while (Clock::now() < deadline) {
            if (PollExit()) {
                return true;
            }
            std::this_thread::sleep_for(Milliseconds(20));
        }
        return PollExit();
    }

    int ExitCode() {
        Require(PollExit(), "Process has not exited");
        if (WIFEXITED(exit_status_)) {
            return WEXITSTATUS(exit_status_);
        }
        if (WIFSIGNALED(exit_status_)) {
            return -WTERMSIG(exit_status_);
        }
        throw std::runtime_error("Unexpected process exit status");
    }

    void Stop() noexcept {
        if (stopped_) {
            return;
        }
        stopped_ = true;
        if (pid_ > 0 && !PollExit()) {
            try {
                const std::string quit = "q\n";
                std::size_t written_total = 0;
                while (written_total < quit.size()) {
                    const ssize_t written = ::write(input_, quit.data() + written_total,
                                                    quit.size() - written_total);
                    if (written > 0) {
                        written_total += static_cast<std::size_t>(written);
                    } else if (written < 0 && errno == EINTR) {
                        continue;
                    } else {
                        break;
                    }
                }
            } catch (...) {
            }
            if (!WaitExit(Milliseconds(4000))) {
                kill(pid_, SIGTERM);
                if (!WaitExit(Milliseconds(2000))) {
                    kill(pid_, SIGKILL);
                    static_cast<void>(WaitExit(Milliseconds(2000)));
                }
            }
        }
        if (pid_ > 0 && !reaped_) {
            kill(pid_, SIGKILL);
            int status = 0;
            while (waitpid(pid_, &status, 0) == -1 && errno == EINTR) {
            }
            exit_status_ = status;
            reaped_ = true;
        }
        if (input_ >= 0) {
            close(input_);
            input_ = -1;
        }
        if (reader_.joinable()) {
            reader_.join();
        }
        if (output_ >= 0) {
            close(output_);
            output_ = -1;
        }
    }

private:
    bool PollExit() noexcept {
        if (reaped_) {
            return true;
        }
        if (pid_ <= 0) {
            return false;
        }
        int status = 0;
        const pid_t result = waitpid(pid_, &status, WNOHANG);
        if (result == pid_) {
            exit_status_ = status;
            reaped_ = true;
            return true;
        }
        return false;
    }

    void PushLine(std::string text) {
        std::lock_guard<std::mutex> lock(lines_mutex_);
        lines_.push_back(std::move(text));
        lines_cv_.notify_all();
    }

    void ReadOutput() {
        char buffer[4096];
        std::string pending;
        for (;;) {
            const ssize_t count = read(output_, buffer, sizeof(buffer));
            if (count > 0) {
                pending.append(buffer, static_cast<std::size_t>(count));
                std::size_t position = 0;
                while ((position = pending.find('\n')) != std::string::npos) {
                    std::string line = pending.substr(0, position);
                    if (!line.empty() && line.back() == '\r') {
                        line.pop_back();
                    }
                    PushLine(std::move(line));
                    pending.erase(0, position + 1);
                }
            } else if (count == -1 && errno == EINTR) {
                continue;
            } else {
                break;
            }
        }
        if (!pending.empty()) {
            PushLine(std::move(pending));
        }
        lines_cv_.notify_all();
    }

    pid_t pid_ = -1;
    int input_ = -1;
    int output_ = -1;
    int exit_status_ = 0;
    bool reaped_ = false;
    bool stopped_ = false;
    mutable std::mutex lines_mutex_;
    std::mutex send_mutex_;
    std::condition_variable lines_cv_;
    std::vector<std::string> lines_;
    std::thread reader_;
};

inline void CheckCleanup(const std::string& transport, pid_t pid) {
    const std::string id = std::to_string(pid);
    std::vector<fs::path> paths;
    if (transport == "fifo") {
        paths = {"/tmp/chat_fifo_" + id + "_up",
                 "/tmp/chat_fifo_" + id + "_down"};
    } else if (transport == "sock") {
        paths = {"/tmp/chat_sock_" + id + ".sock"};
    } else if (fs::exists("/dev/mqueue")) {
        paths = {"/dev/mqueue/chat_mq_" + id + "_up",
                 "/dev/mqueue/chat_mq_" + id + "_down"};
    }
    paths.emplace_back("/dev/shm/sem.chat_sem_" + id + "_up");
    paths.emplace_back("/dev/shm/sem.chat_sem_" + id + "_down");
    paths.emplace_back("/tmp/chat_slot_" + id + ".lock");
    for (const auto& path : paths) {
        Require(!fs::exists(path), "IPC resource was not removed: " + path.string());
    }
}

inline std::string MessageTag(const std::string& text) {
    return "text=" + text;
}

inline void CheckOrderedMessages(const std::vector<std::string>& lines,
                                 const std::string& prefix, int count) {
    std::vector<std::string> messages;
    for (const auto& line : lines) {
        if (line.find("text=" + prefix) != std::string::npos) {
            messages.push_back(line);
        }
    }
    Require(static_cast<int>(messages.size()) == count,
            "Expected " + std::to_string(count) + " messages for " + prefix +
            ", got " + std::to_string(messages.size()));
    for (int index = 0; index < count; ++index) {
        const std::string expected = MessageTag(prefix + std::to_string(index));
        Require(messages[static_cast<std::size_t>(index)].find(expected) !=
                    std::string::npos,
                "Out-of-order message at index " + std::to_string(index) +
                    ": " + messages[static_cast<std::size_t>(index)]);
    }
}

inline void IgnoreSigpipe() {
    struct sigaction action{};
    action.sa_handler = SIG_IGN;
    sigemptyset(&action.sa_mask);
    Require(sigaction(SIGPIPE, &action, nullptr) == 0,
            "Could not install SIGPIPE handler");
}

}
