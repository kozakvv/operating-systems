#include "chat.hpp"
#include "console.hpp"

#include <cerrno>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <limits>
#include <string>
#include <unistd.h>

#ifdef CHAT_WITH_QT
#include "gui.hpp"
#include <QApplication>
#include <QMetaObject>
#include <QTimer>
#endif

namespace {

pid_t ReadPid(const char* text) {
    errno = 0;
    char* end = nullptr;
    const long value = std::strtol(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || value <= 1 ||
        value > std::numeric_limits<pid_t>::max()) {
        throw std::invalid_argument("Invalid host PID");
    }
    return static_cast<pid_t>(value);
}

void ExecuteClientCommand(chat::ClientService& service,
                          const std::string& command) {
    if (command.rfind("ag ", 0) == 0) {
        service.QueueSendTo(command.substr(3), chat::kEveryone);
    } else if (command.rfind("aph ", 0) == 0) {
        service.QueueSendTo(command.substr(4), chat::kHost);
    } else if (command.rfind("apc ", 0) == 0) {
        service.QueueSendTo(command.substr(4), chat::kClient);
    } else if (command.rfind("g ", 0) == 0) {
        service.Send(command.substr(2), chat::Audience::Global);
    } else if (command.rfind("p ", 0) == 0) {
        service.Send(command.substr(2), chat::Audience::Private);
    } else if (command.rfind("ph ", 0) == 0) {
        service.SendTo(command.substr(3), chat::kHost);
    } else if (command.rfind("pc ", 0) == 0) {
        service.SendTo(command.substr(3), chat::kClient);
    } else {
        std::cout << "Unknown command" << std::endl;
    }
}

}

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string(argv[1]) == "--help") {
            std::cout << "Usage: client_" << chat::TransportName()
                      << " <host PID> [--console]" << std::endl;
            return 0;
        }
        if (argc < 2 || argc > 3 ||
            (argc == 3 && std::string(argv[2]) != "--console")) {
            std::cerr << "Usage: client_" << chat::TransportName()
                      << " <host PID> [--console]" << std::endl;
            return 1;
        }
        const pid_t host_pid = ReadPid(argv[1]);
        chat::InstallStopHandlers();
#ifdef CHAT_WITH_QT
        const bool console = argc >= 3 && std::string(argv[2]) == "--console";
        if (!console) {
            QApplication app(argc, argv);
            chat::ChatWindow window(false, host_pid, getpid());
            chat::ClientService service(host_pid,
                [&window](const chat::Event& event) {
                    QMetaObject::invokeMethod(&window, [&window, event]() {
                        window.ShowEvent(event);
                    }, Qt::QueuedConnection);
                });
            window.SetSend([&service](const std::string& text,
                                      int recipient) {
                return service.QueueSendTo(text, recipient);
            });
            QTimer watcher;
            bool shutdown_scheduled = false;
            QObject::connect(&watcher, &QTimer::timeout, &app,
                             [&app, &service, &shutdown_scheduled]() {
                if (chat::TerminationRequested()) {
                    app.quit();
                } else if (service.Finished() && !shutdown_scheduled) {
                    shutdown_scheduled = true;

                    QTimer::singleShot(1300, &app, [&app]() { app.quit(); });
                }
            });
            watcher.start(200);
            window.show();
            service.Start();
            const int code = app.exec();
            service.Stop();
            return service.HadFailure() ? 1 : code;
        }
#endif
        chat::ClientService service(host_pid, [](const chat::Event& event) {
            chat::PrintEvent(event, getpid());
        });
        service.Start();
        chat::RunConsoleLoop(
            [&service](const std::string& command) {
                ExecuteClientCommand(service, command);
            }, [&service]() { return service.Finished(); });
        service.Stop();
        return service.HadFailure() ? 1 : 0;
    } catch (const std::exception& error) {
        std::cerr << "Client failed: " << error.what() << std::endl;
        return 1;
    }
}
