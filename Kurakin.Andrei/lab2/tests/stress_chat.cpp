#include "chat_test_support.hpp"

#include <iostream>
#include <string>

namespace {

using chat_test::CheckCleanup;
using chat_test::CheckOrderedMessages;
using chat_test::Executable;
using chat_test::Milliseconds;
using chat_test::Process;

void ExerciseSequentialBurst(const std::string& transport) {
    Process host({Executable("host_" + transport), "--console"});
    const pid_t pid = host.Pid();
    host.Expect("waiting for SIGUSR1");
    Process client({Executable("client_" + transport), std::to_string(pid), "--console"});
    client.Expect("Client connected to host");
    const std::string prefix = "burst_" + transport + "_";
    for (int index = 0; index < 90; ++index) {
        client.Send("g " + prefix + std::to_string(index));
    }
    host.Expect("text=" + prefix + "89", Milliseconds(15000));
    CheckOrderedMessages(host.Lines(), prefix, 90);
    client.Stop();
    host.Stop();
    CheckCleanup(transport, pid);
    std::cout << "PASS " << transport << ": 90-message sequential burst"
              << std::endl;
}

void ExerciseAsyncQueue(const std::string& transport) {
    Process host({Executable("host_" + transport), "--console"});
    const pid_t pid = host.Pid();
    host.Expect("waiting for SIGUSR1");
    Process client({Executable("client_" + transport), std::to_string(pid), "--console"});
    client.Expect("Client connected to host");
    const std::string prefix = "async_" + transport + "_";
    for (int index = 0; index < 35; ++index) {
        client.Send("ag " + prefix + std::to_string(index));
    }
    host.Expect("text=" + prefix + "34", Milliseconds(15000));
    client.Expect("text=" + prefix + "34", Milliseconds(15000));
    CheckOrderedMessages(host.Lines(), prefix, 35);
    CheckOrderedMessages(client.Lines(), prefix, 35);
    client.Stop();
    host.Stop();
    CheckCleanup(transport, pid);
    std::cout << "PASS " << transport
              << ": 35 queued messages with delivery confirmations" << std::endl;
}

void ExerciseBidirectionalStress(const std::string& transport) {
    Process host({Executable("host_" + transport), "--console"});
    const pid_t pid = host.Pid();
    host.Expect("waiting for SIGUSR1");
    Process client({Executable("client_" + transport), std::to_string(pid), "--console"});
    client.Expect("Client connected to host");
    const std::string to_host = "clientload_" + transport + "_";
    const std::string to_client = "hostload_" + transport + "_";
    for (int index = 0; index < 100; ++index) {
        host.Send("g " + to_client + std::to_string(index));
        client.Send("g " + to_host + std::to_string(index));
    }
    host.Expect("text=" + to_host + "99", Milliseconds(20000));
    client.Expect("text=" + to_client + "99", Milliseconds(20000));
    CheckOrderedMessages(host.Lines(), to_host, 100);
    CheckOrderedMessages(client.Lines(), to_client, 100);
    client.Stop();
    host.Stop();
    CheckCleanup(transport, pid);
    std::cout << "PASS " << transport
              << ": 100 messages each direction, correct order" << std::endl;
}

}

int main() {
    try {
        chat_test::IgnoreSigpipe();
        for (const std::string transport : {"mq", "fifo", "sock"}) {
            ExerciseSequentialBurst(transport);
            ExerciseBidirectionalStress(transport);
            ExerciseAsyncQueue(transport);
        }
        std::cout << "ALL 9 C++ STRESS TEST SCENARIOS PASSED" << std::endl;
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "STRESS TEST FAILED: " << error.what() << std::endl;
        return 1;
    }
}
