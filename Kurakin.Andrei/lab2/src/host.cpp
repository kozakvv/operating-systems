#include "chat.hpp"
#include "console.hpp"

#include <cstdlib>
#include <exception>
#include <iostream>
#include <string>
#include <unistd.h>

#ifdef CHAT_WITH_QT
#include "gui.hpp"
#include <QApplication>
#include <QMetaObject>
#include <QTimer>
#endif

namespace {

void ExecuteHostCommand(chat::HostService& service, const std::string& command) {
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
    } else if (command == "f") {
        service.ForwardLast(chat::Audience::Global);
    } else if (command == "fp") {
        service.ForwardLast(chat::Audience::Private);
    } else {
        std::cout << "Unknown command" << std::endl;
    }
}

}

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--help") {
        std::cout << "Usage: host_" << chat::TransportName()
                  << " [--console]" << std::endl;
        return 0;
    }
    if (argc > 2 || (argc == 2 && std::string(argv[1]) != "--console")) {
        std::cerr << "Usage: host_" << chat::TransportName()
                  << " [--console]" << std::endl;
        return 1;
    }
    try {
        chat::BlockHandshakeSignal();
        chat::InstallStopHandlers();
#ifdef CHAT_WITH_QT
        const bool console = argc >= 2 && std::string(argv[1]) == "--console";
        if (!console) {
            QApplication app(argc, argv);
            chat::ChatWindow window(true, getpid(), getpid());
            chat::HostService service([&window](const chat::Event& event) {
                QMetaObject::invokeMethod(&window, [&window, event]() {
                    window.ShowEvent(event);
                }, Qt::QueuedConnection);
            });
            window.SetSend([&service](const std::string& text,
                                      int recipient) {
                return service.QueueSendTo(text, recipient);
            });
            window.SetForward([&service](const chat::WireMessage& message,
                                         int recipient) {
                return service.QueueForwardTo(message, recipient);
            });
            QTimer signal_watcher;
            QObject::connect(&signal_watcher, &QTimer::timeout, &app, [&app]() {
                if (chat::TerminationRequested()) {
                    app.quit();
                }
            });
            signal_watcher.start(100);
            window.show();
            service.Start();
            const int code = app.exec();
            service.Stop();
            return code;
        }
#endif
        chat::HostService service([](const chat::Event& event) {
            chat::PrintEvent(event, getpid());
        });
        service.Start();
        chat::RunConsoleLoop(
            [&service](const std::string& command) {
                ExecuteHostCommand(service, command);
            }, []() { return false; });
        service.Stop();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Host failed: " << error.what() << std::endl;
        return 1;
    }
}
