#include "gui.hpp"

#include <QApplication>
#include <QComboBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTreeWidget>
#include <QtTest/QTest>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

void Check(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

chat::Event ConnectionEvent(bool connected) {
    chat::Event event;
    event.type = chat::EventType::Connection;
    event.connected = connected;
    event.description = connected ? "Connected" : "Disconnected";
    return event;
}

void Exercise(bool host) {
    using namespace chat;
    const pid_t own_pid = host ? 111 : 222;
    ChatWindow window(host, 111, own_pid);
    auto* input = window.findChild<QPlainTextEdit*>("text");
    auto* send = window.findChild<QPushButton*>("send");
    auto* recipient = window.findChild<QComboBox*>("recipient");
    auto* history = window.findChild<QTreeWidget*>("history");
    auto* forward = window.findChild<QPushButton*>("forward");
    Check(input && send && recipient && history && forward, "GUI controls missing");
    Check(!input->isEnabled() && !send->isEnabled() && !recipient->isEnabled(),
          "Cannot send before connection");
    Check(recipient->count() == 3, "Wrong recipient choice count");
    Check(recipient->itemData(0).toInt() == kEveryone &&
          recipient->itemData(1).toInt() == kHost &&
          recipient->itemData(2).toInt() == kClient,
          "Wrong recipients");
    int delivered_to = 9;
    std::string delivered_text;
    window.SetSend([&](const std::string& text, int target) {
        delivered_to = target;
        delivered_text = text;
        return true;
    });
    window.ShowEvent(ConnectionEvent(true));
    Check(send->isEnabled() && recipient->isEnabled() && input->isEnabled(),
          "GUI not enabled on connection");
    Check(forward->isEnabled() == host, "Forward button enabled for wrong role");
    recipient->setCurrentIndex(2);
    input->setPlainText("Hello");
    QTest::keyClick(input, Qt::Key_Return);
    Check(delivered_to == kClient && delivered_text == "Hello", "Enter key send failed");
    Check(input->toPlainText().isEmpty(), "Successful send did not clear input");

    auto late = MakeMessage(MessageKind::Chat, Audience::Global, 111, "Late");
    late.serial = 2;
    late.sent_millis = 200;
    auto early = MakeMessage(MessageKind::Chat, Audience::Global, 222, "Early");
    early.serial = 1;
    early.sent_millis = 100;
    Event event;
    event.type = EventType::Message;
    event.message = late;
    window.ShowEvent(event);
    event.message = early;
    window.ShowEvent(event);
    Check(history->topLevelItemCount() == 2, "GUI lost messages");
    Check(history->topLevelItem(0)->text(3) == "Early" &&
          history->topLevelItem(1)->text(3) == "Late", "GUI order incorrect");
    auto private_message = MakeMessage(MessageKind::Chat, Audience::Private,
                                       111, "Private", kClient);
    event.message = private_message;
    window.ShowEvent(event);
    Check(history->topLevelItemCount() == 3, "Private message hidden from GUI");
    window.ShowEvent(ConnectionEvent(false));
    Check(!send->isEnabled() && !input->isEnabled() && !recipient->isEnabled(),
          "GUI not disabled on disconnect");
}

}

int main(int argc, char** argv) {
    QApplication application(argc, argv);
    try {
        Exercise(true);
        Exercise(false);
        std::cout << "PASS GUI: recipients, connection state, Enter, chronological history" << std::endl;
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL GUI: " << error.what() << std::endl;
        return 1;
    }
}
