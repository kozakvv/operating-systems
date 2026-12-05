#include "chat_test_support.hpp"

#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

using chat_test::CheckCleanup;
using chat_test::Executable;
using chat_test::Milliseconds;
using chat_test::Process;
using chat_test::Require;

void ExerciseTransport(const std::string& transport) {
    Process host({Executable("host_" + transport), "--console"});
    const pid_t host_pid = host.Pid();
    std::vector<std::unique_ptr<Process>> clients;
    host.Expect("waiting for SIGUSR1");
    auto client = std::make_unique<Process>(
        std::vector<std::string>{Executable("client_" + transport),
                                 std::to_string(host_pid), "--console"});
    Process* active = client.get();
    clients.push_back(std::move(client));
    host.Expect("Client connected:");
    active->Expect("Client connected to host");

    Process extra({Executable("client_" + transport), std::to_string(host_pid), "--console"});
    extra.Expect("Host already has its one permitted client", Milliseconds(4000));
    Require(extra.WaitExit(Milliseconds(3000)), "Second client did not exit");
    Require(extra.ExitCode() == 1, "Second client should be rejected");

    active->Send("g c_global_" + transport);
    const auto global_index = host.Expect("text=c_global_" + transport);
    Require(host.Line(global_index).find("scope=GLOBAL") != std::string::npos,
            "Client global message has wrong scope");

    host.Send("g h_global_" + transport);
    active->Expect("text=h_global_" + transport);

    active->Send("p c_private_" + transport);
    const auto private_index = host.Expect("text=c_private_" + transport);
    Require(host.Line(private_index).find("scope=PRIVATE") != std::string::npos,
            "Client private message has wrong scope");

    host.Send("p h_private_" + transport);
    const auto reply_index = active->Expect("text=h_private_" + transport);
    Require(active->Line(reply_index).find("scope=PRIVATE") != std::string::npos,
            "Host private message has wrong scope");

    host.Send("fp");
    const auto forward_index = active->Expect("forwarded=" +
                                                   std::to_string(active->Pid()));
    const std::string forwarded = active->Line(forward_index);
    Require(forwarded.find("scope=PRIVATE") != std::string::npos &&
                forwarded.find("text=c_private_" + transport) != std::string::npos,
            "Forwarded message is missing original content or private scope");

    for (int index = 0; index < 5; ++index) {
        active->Send("g batch_" + transport + "_" + std::to_string(index));
    }
    host.Expect("text=batch_" + transport + "_4");
    chat_test::CheckOrderedMessages(host.Lines(), "batch_" + transport + "_", 5);

    const std::string self_client = "private_self_client_" + transport;
    active->Send("pc " + self_client);
    const auto self_client_index = active->Expect("text=" + self_client);
    Require(active->Line(self_client_index).find("to=CLIENT") != std::string::npos,
            "Client cannot send private message to itself");
    active->Send("g client_fence_" + transport);
    host.Expect("text=client_fence_" + transport);
    for (const auto& line : host.Lines()) {
        Require(line.find("text=" + self_client) == std::string::npos,
                "Client-private message leaked into host history");
    }

    const std::string self_host = "private_self_host_" + transport;
    host.Send("ph " + self_host);
    host.Expect("text=" + self_host);
    host.Send("g host_fence_" + transport);
    active->Expect("text=host_fence_" + transport);
    for (const auto& line : active->Lines()) {
        Require(line.find("text=" + self_host) == std::string::npos,
                "Host-private message leaked into client history");
    }

    host.Send("pc directed_to_client_" + transport);
    const auto to_client = active->Expect("text=directed_to_client_" + transport);
    Require(active->Line(to_client).find("to=CLIENT") != std::string::npos,
            "Directed client message is not private");
    active->Send("ph directed_to_host_" + transport);
    const auto to_host = host.Expect("text=directed_to_host_" + transport);
    Require(host.Line(to_host).find("to=HOST") != std::string::npos,
            "Directed host message is not private");
    const auto confirmed = active->Expect("text=directed_to_host_" + transport);
    Require(active->Line(confirmed).find("from=ME") != std::string::npos,
            "Client never received delivery confirmation");
    int copies = 0;
    for (const auto& line : active->Lines()) {
        if (line.find("CHAT ") != std::string::npos &&
            line.find("text=directed_to_host_" + transport) != std::string::npos) {
            ++copies;
        }
    }
    Require(copies == 1, "Client message must appear exactly once after confirmation");

    active->Send("g    ");
    active->Expect("Empty message or invalid sequence number");
    active->Send(std::string("g ") + std::string("\xc0\xaf", 2));
    active->Expect("Invalid UTF-8 message");
    const std::string unicode = std::string("unicode_") + transport +
                                "_\xf0\x9f\x98\x80";
    active->Send("g " + unicode);
    host.Expect("text=" + unicode);

    active->Stop();
    host.Expect("ready for next one-to-one session");
    auto reconnect = std::make_unique<Process>(
        std::vector<std::string>{Executable("client_" + transport),
                                 std::to_string(host_pid), "--console"});
    Process* active_again = reconnect.get();
    clients.push_back(std::move(reconnect));
    active_again->Expect("Client connected to host");
    active_again->Send("g reconnect_" + transport);
    host.Expect("text=reconnect_" + transport);

    for (auto& item : clients) {
        item->Stop();
    }
    host.Stop();
    CheckCleanup(transport, host_pid);
    std::cout << "PASS " << transport
              << ": handshake, one client, global/private, forward, order, reconnect"
              << std::endl;
}

void ExerciseInactivity(const std::string& transport) {
    Process host({Executable("host_" + transport), "--console"},
                 {{"CHAT_TEST_IDLE_SECONDS", "2"}});
    const pid_t host_pid = host.Pid();
    host.Expect("waiting for SIGUSR1");
    Process client({Executable("client_" + transport),
                    std::to_string(host_pid), "--console"});
    client.Expect("Client connected to host");
    host.Expect("SIGKILL sent", Milliseconds(6000));
    Require(client.WaitExit(Milliseconds(4000)), "Inactive client did not exit");
    Require(client.ExitCode() == -SIGKILL,
            "Inactive client must be terminated by SIGKILL");
    client.Stop();
    host.Stop();
    CheckCleanup(transport, host_pid);
    std::cout << "PASS " << transport << ": SIGKILL after inactivity"
              << std::endl;
}

void ExerciseArguments(const std::string& transport) {
    Process host_help({Executable("host_" + transport), "--help"});
    host_help.Expect("Usage: host_" + transport);
    Require(host_help.WaitExit(Milliseconds(3000)) && host_help.ExitCode() == 0,
            "Host --help failed");
    Process client_help({Executable("client_" + transport), "--help"});
    client_help.Expect("Usage: client_" + transport);
    Require(client_help.WaitExit(Milliseconds(3000)) && client_help.ExitCode() == 0,
            "Client --help failed");
    Process bad_pid({Executable("client_" + transport), "abc"});
    bad_pid.Expect("Invalid host PID");
    Require(bad_pid.WaitExit(Milliseconds(3000)) && bad_pid.ExitCode() == 1,
            "Non-numeric PID was accepted");
    Process bad_args({Executable("client_" + transport), "123", "456"});
    bad_args.Expect("Usage: client_" + transport);
    Require(bad_args.WaitExit(Milliseconds(3000)) && bad_args.ExitCode() == 1,
            "Extra client arguments were accepted");
    std::cout << "PASS " << transport << ": CLI arguments and help" << std::endl;
}

void ExerciseInvalidPid(const std::string& transport) {
    Process invalid({Executable("client_" + transport), "99999999", "--console"});
    invalid.Expect("Host PID is not running", Milliseconds(3000));
    Require(invalid.WaitExit(Milliseconds(3000)), "Invalid-PID client hung");
    Require(invalid.ExitCode() == 1, "Invalid-PID client returned wrong code");
    std::cout << "PASS " << transport << ": invalid host PID" << std::endl;
}

}

int main() {
    try {
        chat_test::IgnoreSigpipe();
        for (const std::string transport : {"mq", "fifo", "sock"}) {
            ExerciseTransport(transport);
            ExerciseInactivity(transport);
            ExerciseInvalidPid(transport);
            ExerciseArguments(transport);
        }
        std::cout << "ALL 12 INTEGRATION TEST SCENARIOS PASSED" << std::endl;
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "TEST FAILED: " << error.what() << std::endl;
        return 1;
    }
}
