#pragma once

#include "chat.hpp"

#include <QMainWindow>
#include <QString>

#include <functional>
#include <vector>

class QComboBox;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTreeWidget;

namespace chat {

class ChatWindow final : public QMainWindow {
public:
    ChatWindow(bool is_host, pid_t host_pid, pid_t own_pid);
    void ShowEvent(const Event& event);
    void SetSend(std::function<bool(const std::string&, int)> handler);
    void SetForward(std::function<bool(const WireMessage&, int)> handler);

private:
    int CurrentRecipient() const;
    bool eventFilter(QObject* watched, QEvent* event) override;
    void AddMessage(const WireMessage& message);
    void SendText();
    void ForwardSelected();

    bool is_host_;
    pid_t host_pid_;
    pid_t own_pid_;
    QTreeWidget* messages_ = nullptr;
    QPlainTextEdit* status_log_ = nullptr;
    QPlainTextEdit* input_ = nullptr;
    QComboBox* audience_ = nullptr;
    QPushButton* send_button_ = nullptr;
    QPushButton* forward_button_ = nullptr;
    std::vector<WireMessage> history_;
    std::function<bool(const std::string&, int)> send_;
    std::function<bool(const WireMessage&, int)> forward_;
};

}
