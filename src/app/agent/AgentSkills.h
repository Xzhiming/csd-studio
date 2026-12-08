#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <vector>

namespace csdstudio::app::agent {

// One Skill loaded from a manifest. Built-in Skills come from
// packaging/agent/skills; project Skills come from <project>/.csdstudio/skills
// and are only loaded after the user explicitly trusts that project. The
// manifest pins the file hash; a mismatch keeps the entry visible
// (available=false) but hides its content, so the model can report the problem
// instead of trusting it.
struct AgentSkill {
    QString name;
    QString description;
    int revision = 0;
    QString sha256;
    QStringList tools;
    QStringList requires;
    QString sourcePath;
    QString source; // "builtin" | "project"
    QByteArray content;
    bool available = false;
    QString unavailableReason;
};

// Metadata shown in the project-settings confirmation before enabling project
// Skills. Content is not included.
struct AgentSkillPreview {
    QString name;
    int revision = 0;
    QString sha256;
    QString sourcePath;
    bool available = false;
    QString unavailableReason;
};

// Process-wide Skill index. Built-in discovery order: CSDSTUDIO_SKILLS_DIR,
// the app bundle, then the repository's packaging/agent/skills (development).
// Project Skills are merged from <projectRoot>/.csdstudio/skills only when
// explicitly enabled; a project entry overrides a built-in with the same name.
class AgentSkillLibrary {
public:
    static AgentSkillLibrary& instance();

    // Rescans disk. Safe to call repeatedly; used by tests with a temp directory.
    void refresh();

    // Project Skills are default-off: the host sets the root on project load and
    // enables it only after the user confirms the source directory and hashes.
    void setProjectRoot(const QString& projectRoot);
    const QString& projectRoot() const { return projectRoot_; }
    void setProjectSkillsEnabled(bool enabled);
    bool projectSkillsEnabled() const { return projectSkillsEnabled_; }

    const std::vector<AgentSkill>& skills() const { return skills_; }
    const AgentSkill* find(const QString& name) const;
    const QString& sourceDir() const { return sourceDir_; }
    bool loaded() const { return loaded_; }

private:
    AgentSkillLibrary() = default;

    std::vector<AgentSkill> skills_;
    QString sourceDir_;
    QString projectRoot_;
    bool projectSkillsEnabled_ = false;
    bool loaded_ = false;
};

// Directory holding a project's Skills (may not exist).
QString projectSkillsDir(const QString& projectRoot);

// Parses <projectRoot>/.csdstudio/skills/manifest.json for the confirmation UI.
std::vector<AgentSkillPreview> previewProjectSkills(const QString& projectRoot,
                                                    QString* errorOut = nullptr);

// One-line index injected into the MCP initialize instructions.
QString skillIndexText();

// Composer text for the "design image → UI" workflow: points the model at the
// csd-design-to-ui Skill and turns the attached mock-up(s) — or, in CLI mode, a
// project image path — into a concrete task for `docId` (empty = the current
// active document). `imageCount` is the number of attached images at the time
// the template is filled; `imagePath` is a res-relative path read by the tool.
// `stagedImages` says the attachments travel as files listed at the end of the
// prompt (CLI), so the template points at those paths instead of "attached
// images".
QString designToUiPromptTemplate(const QString& docId, int imageCount,
                                 const QString& imagePath = QString(),
                                 bool stagedImages = false);

} // namespace csdstudio::app::agent
