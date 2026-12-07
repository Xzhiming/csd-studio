#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <vector>

namespace csdstudio::app::agent {

// One built-in Skill loaded from packaging/agent/skills. The manifest pins the
// file hash; a mismatch keeps the entry visible (available=false) but hides its
// content, so the model can report the problem instead of trusting it.
struct AgentSkill {
    QString name;
    QString description;
    int revision = 0;
    QString sha256;
    QStringList tools;
    QStringList requires;
    QString sourcePath;
    QByteArray content;
    bool available = false;
    QString unavailableReason;
};

// Process-wide built-in Skill index. Discovery order: CSDSTUDIO_SKILLS_DIR,
// the app bundle, then the repository's packaging/agent/skills (development).
class AgentSkillLibrary {
public:
    static AgentSkillLibrary& instance();

    // Rescans disk. Safe to call repeatedly; used by tests with a temp directory.
    void refresh();

    const std::vector<AgentSkill>& skills() const { return skills_; }
    const AgentSkill* find(const QString& name) const;
    const QString& sourceDir() const { return sourceDir_; }
    bool loaded() const { return loaded_; }

private:
    AgentSkillLibrary() = default;

    std::vector<AgentSkill> skills_;
    QString sourceDir_;
    bool loaded_ = false;
};

// One-line index injected into the MCP initialize instructions.
QString skillIndexText();

} // namespace csdstudio::app::agent
