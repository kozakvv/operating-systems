#include "gui.hpp"

#include <QBrush>
#include <QColor>
#include <QComboBox>
#include <QHBoxLayout>
#include <QDateTime>
#include <QKeyEvent>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSplitter>
#include <QStatusBar>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QWidget>
#include <tuple>

namespace chat {

ChatWindow::ChatWindow(bool is_host, pid_t host_pid, pid_t own_pid)
    : is_host_(is_host), host_pid_(host_pid), own_pid_(own_pid) {
    setWindowTitle(QString("IPC Chat / %1 / %2 / host PID %3")
                       .arg(QString::fromLatin1(is_host ? "Host" : "Client"))
                       .arg(QString::fromStdString(TransportName()))
                       .arg(static_cast<qlonglong>(host_pid)));
    resize(990, 690);
    auto* body = new QWidget(this);
    auto* layout = new QVBoxLayout(body);

    auto* heading = new QLabel(
        QString("%1  |  transport: %2  |  host PID: %3")
            .arg(is_host ? "HOST" : "CLIENT")
            .arg(QString::fromStdString(TransportName()))
            .arg(static_cast<qlonglong>(host_pid)), body);
    heading->setStyleSheet("font-size: 17px; font-weight: bold; padding: 6px;");
    layout->addWidget(heading);

    auto* splitter = new QSplitter(Qt::Vertical, body);
    messages_ = new QTreeWidget(splitter);
    messages_->setObjectName("history");
    messages_->setColumnCount(4);
    messages_->setHeaderLabels({"Time", "Sender", "Channel", "Message"});
    messages_->setAlternatingRowColors(true);
    messages_->setRootIsDecorated(false);
    messages_->setSelectionMode(QAbstractItemView::SingleSelection);
    messages_->setWordWrap(true);
    messages_->header()->setSectionResizeMode(3, QHeaderView::Stretch);
    messages_->setColumnWidth(0, 115);
    messages_->setColumnWidth(1, 135);
    messages_->setColumnWidth(2, 95);
    splitter->addWidget(messages_);

    status_log_ = new QPlainTextEdit(splitter);
    status_log_->setObjectName("status");
    status_log_->setReadOnly(true);
    status_log_->setPlaceholderText("Connection status and error log");
    status_log_->setMaximumBlockCount(400);
    splitter->addWidget(status_log_);
    splitter->setSizes({430, 130});
    layout->addWidget(splitter, 1);

    auto* controls = new QHBoxLayout();
    audience_ = new QComboBox(body);
    audience_->setObjectName("recipient");
    audience_->addItem("Everyone", kEveryone);
    audience_->addItem("Host", kHost);
    audience_->addItem("Client", kClient);
    audience_->setEnabled(false);
    controls->addWidget(audience_);
    controls->addStretch(1);
    forward_button_ = new QPushButton("Forward selected", body);
    forward_button_->setObjectName("forward");
    forward_button_->setEnabled(false);
    forward_button_->setVisible(is_host);
    controls->addWidget(forward_button_);
    layout->addLayout(controls);

    input_ = new QPlainTextEdit(body);
    input_->setObjectName("text");
    input_->setPlaceholderText("Enter a message (up to 1024 UTF-8 bytes)");
    input_->setFixedHeight(87);
    input_->setEnabled(false);
    input_->installEventFilter(this);
    input_->viewport()->installEventFilter(this);
    layout->addWidget(input_);
    send_button_ = new QPushButton("Send", body);
    send_button_->setObjectName("send");
    send_button_->setDefault(true);
    send_button_->setEnabled(false);
    send_button_->setStyleSheet("font-weight: 600; padding: 8px 16px;");
    layout->addWidget(send_button_, 0, Qt::AlignRight);
    setCentralWidget(body);
    statusBar()->showMessage("Waiting for connection");

    connect(send_button_, &QPushButton::clicked, this, [this]() { SendText(); });
    connect(forward_button_, &QPushButton::clicked, this,
            [this]() { ForwardSelected(); });
}

int ChatWindow::CurrentRecipient() const {
    return audience_->currentData().toInt();
}

bool ChatWindow::eventFilter(QObject* watched, QEvent* event) {
    if ((watched == input_ || watched == input_->viewport()) &&
        event->type() == QEvent::KeyPress) {
        auto* key = static_cast<QKeyEvent*>(event);
        if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) &&
            !(key->modifiers() & Qt::ShiftModifier)) {
            SendText();
            return true;
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

void ChatWindow::SetSend(std::function<bool(const std::string&, int)> handler) {
    send_ = std::move(handler);
}

void ChatWindow::SetForward(
    std::function<bool(const WireMessage&, int)> handler) {
    forward_ = std::move(handler);
}

void ChatWindow::SendText() {
    const QByteArray utf8 = input_->toPlainText().toUtf8();
    const std::string message(utf8.constData(), static_cast<std::size_t>(utf8.size()));
    if (message.empty() || !send_ || !send_button_->isEnabled()) {
        return;
    }
    if (send_(message, CurrentRecipient())) {
        input_->clear();
    }
}

void ChatWindow::ForwardSelected() {
    if (!forward_) {
        return;
    }
    auto* selected = messages_->currentItem();
    if (!selected) {
        statusBar()->showMessage("Select a client message first", 3000);
        return;
    }
    const int index = selected->data(0, Qt::UserRole + 1).toInt();
    if (index < 0 || static_cast<std::size_t>(index) >= history_.size()) {
        return;
    }
    if (history_[static_cast<std::size_t>(index)].sender_pid == own_pid_) {
        statusBar()->showMessage("Only client messages can be forwarded", 3000);
        return;
    }
    forward_(history_[static_cast<std::size_t>(index)], CurrentRecipient());
}

void ChatWindow::AddMessage(const WireMessage& message) {
    const int index = static_cast<int>(history_.size());
    history_.push_back(message);
    const auto timestamp = QDateTime::fromMSecsSinceEpoch(message.sent_millis);
    const QString time = timestamp.toString("HH:mm:ss.zzz");
    const QString sender = message.sender_pid == own_pid_ ? "You" :
                               (message.sender_pid == host_pid_ ? "Host" : "Client");
    const QString audience = message.audience == Audience::Global ?
                                 "Everyone" : (message.recipient == kHost ?
                                                  "Private -> Host" : "Private -> Client");
    QString text = QString::fromUtf8(message.text);
    if (message.kind == MessageKind::Forward) {
        text = QString("[Forwarded from PID %1] %2")
                   .arg(static_cast<qlonglong>(message.forwarded_from)).arg(text);
    }
    auto* item = new QTreeWidgetItem();
    item->setText(0, time);
    item->setText(1, sender);
    item->setText(2, audience);
    item->setText(3, text);
    item->setData(0, Qt::UserRole, static_cast<qlonglong>(message.sent_millis));
    item->setData(0, Qt::UserRole + 1, index);
    item->setData(0, Qt::UserRole + 2, message.sender_pid);
    item->setData(0, Qt::UserRole + 3, static_cast<qulonglong>(message.serial));
    if (message.audience == Audience::Private) {
        item->setForeground(2, QBrush(QColor("#486bd6")));
    }
    int insertion = 0;
    const auto new_key = std::make_tuple(message.sent_millis,
                                         message.sender_pid, message.serial);
    while (insertion < messages_->topLevelItemCount()) {
        auto* previous = messages_->topLevelItem(insertion);
        const auto old_key = std::make_tuple(
            previous->data(0, Qt::UserRole).toLongLong(),
            previous->data(0, Qt::UserRole + 2).toInt(),
            previous->data(0, Qt::UserRole + 3).toULongLong());
        if (old_key > new_key) {
            break;
        }
        ++insertion;
    }
    messages_->insertTopLevelItem(insertion, item);
    messages_->scrollToItem(item);
}

void ChatWindow::ShowEvent(const Event& event) {
    if (event.type == EventType::Message) {
        AddMessage(event.message);
    } else {
        if (event.type == EventType::Connection) {
            audience_->setEnabled(event.connected);
            input_->setEnabled(event.connected);
            send_button_->setEnabled(event.connected);
            forward_button_->setEnabled(is_host_ && event.connected);
        }
        const QString text = QString::fromStdString(event.description);
        status_log_->appendPlainText(
            QDateTime::currentDateTime().toString("HH:mm:ss") + "  " + text);
        statusBar()->showMessage(text);
        if (event.type == EventType::Fatal) {
            status_log_->appendPlainText("The connection has been terminated.");
        }
    }
}

}
