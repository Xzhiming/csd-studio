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
class AgentLauncher;
class AgentConversationView;

// P0b session panel: starts the loopback MCP server, creates one read-only turn,
// launches Claude Code through AgentLauncher, and shows its streamed events.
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
    void prepareTurn();
    void startAgent();
    void cancelAgent();
    void restartAgent();
    void updateUi();
    void refreshContext();
    void copyFallbackCommand();
    void appendLog(const QString& text);

    AgentBridge* bridge_ = nullptr;
    AgentLauncher* launcher_ = nullptr;
    QString turnId_;
    QString token_;
    QString configPath_;
    QString fallbackCommand_;
    QString lastError_;
    bool turnConsumed_ = false;
    QTimer* contextTimer_ = nullptr;

    QLabel* statusLabel_ = nullptr;
    QLineEdit* endpointEdit_ = nullptr;
    QLineEdit* tokenEdit_ = nullptr;
    QLineEdit* configEdit_ = nullptr;
    QLineEdit* promptEdit_ = nullptr;
    QLabel* commandLabel_ = nullptr;
    QPlainTextEdit* contextView_ = nullptr;
    QPlainTextEdit* logView_ = nullptr;
    AgentConversationView* conversationView_ = nullptr;
    QPushButton* launchButton_ = nullptr;
    QPushButton* cancelButton_ = nullptr;
    QPushButton* restartButton_ = nullptr;
    QPushButton* stopButton_ = nullptr;
};

} // namespace csdstudio::app::agent
