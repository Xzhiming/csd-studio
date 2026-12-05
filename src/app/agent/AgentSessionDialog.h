#pragma once

#include <QDialog>
#include <QString>

class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTimer;

namespace csdstudio::app::agent {

class AgentBridge;

// P0b minimal session panel: starts the loopback MCP server, creates one read-only
// turn, shows the temp MCP config and the live context, and stops the session when
// the window closes.
class AgentSessionDialog : public QDialog {
    Q_OBJECT

public:
    explicit AgentSessionDialog(AgentBridge* bridge, QWidget* parent = nullptr);
    ~AgentSessionDialog() override;

protected:
    void showEvent(QShowEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    void reject() override;

private:
    void startSession();
    void stopSession();
    void updateUi();
    void refreshContext();
    void copyConfig();

    AgentBridge* bridge_ = nullptr;
    QString turnId_;
    QString token_;
    QString configPath_;
    QTimer* contextTimer_ = nullptr;

    QLabel* statusLabel_ = nullptr;
    QLineEdit* endpointEdit_ = nullptr;
    QLineEdit* tokenEdit_ = nullptr;
    QLineEdit* configEdit_ = nullptr;
    QLabel* commandLabel_ = nullptr;
    QPlainTextEdit* contextView_ = nullptr;
    QPlainTextEdit* logView_ = nullptr;
    QPushButton* stopButton_ = nullptr;
};

} // namespace csdstudio::app::agent
