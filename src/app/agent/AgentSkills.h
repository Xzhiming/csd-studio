#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <vector>

namespace csdstudio::app::agent {

// One Skill. Built-in Skills come from packaging/agent/skills; project Skills
// come from <project>/.csdstudio/skills and are only loaded after the user
// explicitly trusts that project; user Skills are manifest-less directories
// under ~/.claude/skills (the canonical Claude tree) and ~/.csdstudio/skills.
// Built-in and project entries pin the file hash via the manifest; a mismatch
// keeps the entry visible (available=false) but hides its content, so the model
// can report the problem instead of trusting it. User entries are trusted as the
// user's own files and are hash-recorded on load.
struct AgentSkill {
    QString name;
    QString description;
    int revision = 0;
    QString sha256;
    QStringList tools;
    QStringList requires;
    QString sourcePath;
    QString source; // "builtin" | "project" | "user"
    QByteArray content;
    bool available = false;
    QString unavailableReason;
    // A higher-priority source already defines a Skill with this name. Shadowed
    // entries are listed in the manager UI (so you can see what is overridden)
    // but never injected into the model's index or readable via read_skill.
    bool shadowed = false;
    // The Skill file is outside the read-only app bundle, so the manager can
    // edit it in place. A built-in Skill is edited by copying it to the user
    // directory first.
    bool editable = false;
    // The Skill's own instructions call for a shell (git, Python, batch edits).
    // The built-in runtime has no shell, so such a Skill is readable but its
    // workflow cannot actually run there; the UI and index say so.
    bool requiresShell = false;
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

// User-level Skill roots, highest priority first. Missing directories are
// ignored: `~/.claude/skills` is the canonical Claude Skill tree (so upstream
// edits take effect without copying), `~/.csdstudio/skills` is where the
// manager writes new Skills and copies built-ins the user chose to edit.
QStringList userSkillDirs();
QString userSkillsWriteDir();
// Copies a built-in Skill directory into the user write dir so it can be edited
// without touching the app bundle. A same-named user Skill is overwritten.
bool copySkillToUserDir(const AgentSkill& skill, QString* targetPath = nullptr,
                        QString* errorOut = nullptr);

// Per-name source override ("project" / "user" / "builtin"). Empty clears it.
// Default order is project > user > builtin; an override lets a stale user copy
// lose to the built-in (or the reverse) without deleting either.
QString skillSourceOverride(const QString& name);
void setSkillSourceOverride(const QString& name, const QString& source);

// Rewrites a project Skill's sha256 (and bumps its revision) in the project
// manifest, so editing SKILL.md in place does not leave it unavailable.
bool updateProjectSkillHash(const AgentSkill& skill, QString* errorOut = nullptr);

// Removes a user or project Skill directory. Built-in Skills live in the
// read-only app bundle and are refused: copy one to the user directory first.
// Refreshes the library on success.
bool deleteSkill(const AgentSkill& skill, QString* errorOut = nullptr);

// Parses <projectRoot>/.csdstudio/skills/manifest.json for the confirmation UI.
std::vector<AgentSkillPreview> previewProjectSkills(const QString& projectRoot,
                                                    QString* errorOut = nullptr);

// One-line index injected into the MCP initialize instructions.
QString skillIndexText();

// Skills switched off in the manager stay listed (and readable) but drop out of
// that index, so their descriptions stop costing tokens on every turn.
QStringList skillIndexDisabledNames();
void setSkillIndexEnabled(const QString& name, bool enabled);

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
