#pragma once

#include <QDialog>
#include <QJsonObject>
#include <QString>

class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTabWidget;
class QTimer;
class QTreeWidget;
class QTreeWidgetItem;
class QWidget;

namespace csdstudio::app::agent {

class AgentBridge;
class AgentLauncher;
class AgentConversationView;

// P0b/P1 session panel: starts the loopback MCP server, creates one turn per CLI
// process, launches Claude Code through AgentLauncher, streams its events, and
// reviews the turn's writes (design doc 7.4) with per-turn undo.
class AgentSessionDialog : public QDialog {
    Q_OBJECT

public:
    explicit AgentSessionDialog(AgentBridge* bridge, QWidget* parent = nullptr);
    ~AgentSessionDialog() override;

signals:
    // The user clicked a node change in the Review list; the host should switch to
    // that document, select the node and focus the viewport (design doc 7.4).
    void reviewNodeActivated(const QString& docId, const QString& nodeId);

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

    // Review (design doc 7.4). The review shows the last ended turn: the tool
    // calls it made, the node changes its handlers reported, and the live undo
    // state of the turn's steps.
    void finishTurnForReview();
    void refreshReview();
    void onReviewItemActivated(QTreeWidgetItem* item);
    // Reverts only the document under the current Review selection, leaving the
    // rest of the turn in place (design doc 7.3 fine-grained undo).
    void undoReviewedDocument();
    void updateUndoDocumentButton();
    QString selectedReviewDocId() const;
    void undoReviewedTurn();
    void rollbackReviewedTurn();

    // Activity timeline (design doc 12.3): the persisted audit trail replayed on
    // open, then kept live by AgentBridge::auditEventLogged.
    void refreshActivity();
    void appendActivity(const QJsonObject& entry, bool scroll = true);

    AgentBridge* bridge_ = nullptr;
    AgentLauncher* launcher_ = nullptr;
    QString turnId_;
    QString token_;
    QString configPath_;
    QString fallbackCommand_;
    QString lastError_;
    QString reviewTurnId_;
    QString lastTurnStatus_ = QStringLiteral("尚未运行");
    qint64 lastTurnDurationMs_ = -1;
    bool reviewUndone_ = false;
    bool turnConsumed_ = false;
    QTimer* contextTimer_ = nullptr;

    QLabel* statusLabel_ = nullptr;
    QComboBox* profileCombo_ = nullptr;
    QLineEdit* endpointEdit_ = nullptr;
    QLineEdit* tokenEdit_ = nullptr;
    QLineEdit* configEdit_ = nullptr;
    QLineEdit* promptEdit_ = nullptr;
    QLabel* commandLabel_ = nullptr;
    QPlainTextEdit* contextView_ = nullptr;
    QPlainTextEdit* logView_ = nullptr;
    AgentConversationView* conversationView_ = nullptr;
    QTabWidget* tabs_ = nullptr;
    QWidget* reviewPage_ = nullptr;
    QLabel* reviewSummary_ = nullptr;
    QTreeWidget* reviewTree_ = nullptr;
    QLabel* reviewStatus_ = nullptr;
    QPushButton* undoDocButton_ = nullptr;
    QPushButton* undoButton_ = nullptr;
    QPushButton* rollbackButton_ = nullptr;
    QWidget* activityPage_ = nullptr;
    QTreeWidget* activityTree_ = nullptr;
    QPushButton* launchButton_ = nullptr;
    QPushButton* cancelButton_ = nullptr;
    QPushButton* restartButton_ = nullptr;
    QPushButton* stopButton_ = nullptr;
};

} // namespace csdstudio::app::agent
