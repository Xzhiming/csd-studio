#include "app/agent/AgentSkills.h"

#include <QCryptographicHash>
#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QSaveFile>
#include <QSet>
#include <QSettings>
#include <QStringList>

#include <algorithm>
#include <functional>

namespace csdstudio::app::agent {

namespace {

// A Skill whose workflow shells out cannot be executed by the built-in runtime,
// which has no shell; surface that instead of letting the model claim it can.
bool toolsNeedShell(const QStringList& tools) {
    for (const QString& tool : tools) {
        if (tool.compare(QLatin1String("Bash"), Qt::CaseInsensitive) == 0) return true;
    }
    return false;
}


QStringList candidateSkillDirs() {
    QStringList dirs;
    const QString envDir = qEnvironmentVariable("CSDSTUDIO_SKILLS_DIR");
    if (!envDir.isEmpty()) dirs.append(envDir);

    const QString appDir = QCoreApplication::applicationDirPath();
    if (!appDir.isEmpty()) {
        dirs.append(appDir + QStringLiteral("/Resources/agent/skills"));
        dirs.append(appDir + QStringLiteral("/../Resources/agent/skills"));
        dirs.append(appDir + QStringLiteral("/agent/skills"));
        dirs.append(appDir + QStringLiteral("/../packaging/agent/skills"));
        dirs.append(appDir + QStringLiteral("/../../packaging/agent/skills"));
    }
    dirs.append(QDir::currentPath() + QStringLiteral("/packaging/agent/skills"));
    return dirs;
}

QString sha256Hex(const QByteArray& bytes) {
    // Normalize CRLF -> LF so Windows git checkouts or editors do not invalidate
    // manifest hashes computed on Unix.
    QByteArray normalized = bytes;
    normalized.replace("\r\n", "\n");
    return QString::fromLatin1(
        QCryptographicHash::hash(normalized, QCryptographicHash::Sha256).toHex());
}

QStringList stringList(const QJsonValue& value) {
    QStringList result;
    if (!value.isArray()) return result;
    for (const QJsonValue& entry : value.toArray()) {
        if (entry.isString() && !entry.toString().isEmpty()) {
            result.append(entry.toString());
        }
    }
    return result;
}

// Loads every entry in <dir>/manifest.json. Invalid entries stay in the result
// with `available=false` and a reason, so callers can surface the problem.
std::vector<AgentSkill> loadManifestSkills(const QString& dir, const QString& source,
                                           QString* errorOut) {
    std::vector<AgentSkill> skills;
    QFile manifestFile(dir + QStringLiteral("/manifest.json"));
    if (!manifestFile.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("无法读取 manifest.json。");
        return skills;
    }
    QJsonParseError parseError;
    const QJsonDocument manifest =
        QJsonDocument::fromJson(manifestFile.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !manifest.isObject()) {
        if (errorOut) *errorOut = QStringLiteral("manifest.json 不是有效的 JSON 对象。");
        return skills;
    }
    const QJsonArray entries =
        manifest.object().value(QStringLiteral("skills")).toArray();

    QSet<QString> seen;
    for (const QJsonValue& entry : entries) {
        if (!entry.isObject()) continue;
        const QJsonObject object = entry.toObject();
        AgentSkill skill;
        skill.name = object.value(QStringLiteral("name")).toString().trimmed();
        if (skill.name.isEmpty() || seen.contains(skill.name)) continue;
        // The name becomes a path component; reject traversal for both built-in
        // and project manifests.
        if (skill.name.contains(QLatin1Char('/')) ||
            skill.name.contains(QLatin1Char('\\')) ||
            skill.name == QLatin1String(".") || skill.name == QLatin1String("..")) {
            continue;
        }
        seen.insert(skill.name);
        skill.source = source;
        skill.description = object.value(QStringLiteral("description")).toString();
        skill.revision = object.value(QStringLiteral("revision")).toInt();
        skill.sha256 = object.value(QStringLiteral("sha256")).toString().toLower();
        skill.tools = stringList(object.value(QStringLiteral("tools")));
        skill.requires = stringList(object.value(QStringLiteral("requires")));
        skill.requiresShell = toolsNeedShell(skill.tools);
        skill.sourcePath = dir + QStringLiteral("/") + skill.name +
                           QStringLiteral("/SKILL.md");

        QFile file(skill.sourcePath);
        if (!file.open(QIODevice::ReadOnly)) {
            skill.unavailableReason = QStringLiteral("无法读取 SKILL.md。");
            skills.push_back(std::move(skill));
            continue;
        }
        skill.content = file.readAll();
        if (skill.sha256.isEmpty()) {
            skill.unavailableReason = QStringLiteral("manifest 缺少 sha256。");
        } else if (sha256Hex(skill.content) != skill.sha256) {
            skill.unavailableReason = QStringLiteral("sha256 与 manifest 不一致。");
        } else {
            skill.available = true;
        }
        skills.push_back(std::move(skill));
    }
    return skills;
}

// Reads one `key: value` line from a SKILL.md YAML frontmatter block. Only the
// handful of keys the manager needs are understood; a full YAML parser would be
// overkill for `name` / `description` / `revision` / `allowed-tools`.
QString frontmatterValue(const QString& text, const QString& key) {
    const QStringList lines = text.split(QLatin1Char('\n'));
    if (lines.isEmpty() || lines.first().trimmed() != QLatin1String("---")) {
        return QString();
    }
    for (int i = 1; i < lines.size(); ++i) {
        const QString line = lines.at(i);
        if (line.trimmed() == QLatin1String("---")) break;
        const int colon = line.indexOf(QLatin1Char(':'));
        if (colon <= 0) continue;
        if (line.left(colon).trimmed() != key) continue;
        QString value = line.mid(colon + 1).trimmed();
        if (value.size() >= 2 && ((value.startsWith(QLatin1Char('"')) &&
                                   value.endsWith(QLatin1Char('"'))) ||
                                  (value.startsWith(QLatin1Char('\'')) &&
                                   value.endsWith(QLatin1Char('\''))))) {
            value = value.mid(1, value.size() - 2);
        }
        return value;
    }
    return QString();
}

bool isSafeSkillName(const QString& name) {
    return !name.isEmpty() && !name.contains(QLatin1Char('/')) &&
           !name.contains(QLatin1Char('\\')) && name != QLatin1String(".") &&
           name != QLatin1String("..");
}

// User Skills are plain directories (`<name>/SKILL.md` + frontmatter), matching
// the Claude Skill layout, so upstream edits are picked up without a manifest.
std::vector<AgentSkill> loadLooseSkills(const QString& dir, const QString& source,
                                        QString* errorOut) {
    std::vector<AgentSkill> skills;
    const QDir root(dir);
    if (!root.exists()) {
        if (errorOut) *errorOut = QStringLiteral("目录不存在。");
        return skills;
    }
    const QFileInfoList entries =
        root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    QSet<QString> seen;
    for (const QFileInfo& entry : entries) {
        const QString skillFile = entry.absoluteFilePath() + QStringLiteral("/SKILL.md");
        if (!QFileInfo::exists(skillFile)) continue;
        QFile file(skillFile);
        if (!file.open(QIODevice::ReadOnly)) continue;
        const QByteArray content = file.readAll();
        const QString text = QString::fromUtf8(content);
        const QString declared = frontmatterValue(text, QStringLiteral("name"));
        AgentSkill skill;
        skill.name = declared.isEmpty() ? entry.fileName() : declared;
        if (!isSafeSkillName(skill.name) || seen.contains(skill.name)) continue;
        seen.insert(skill.name);
        skill.source = source;
        skill.sourcePath = skillFile;
        skill.content = content;
        skill.sha256 = sha256Hex(content);
        skill.description = frontmatterValue(text, QStringLiteral("description"));
        skill.revision = frontmatterValue(text, QStringLiteral("revision")).toInt();
        const QString tools = frontmatterValue(text, QStringLiteral("allowed-tools"));
        if (!tools.isEmpty()) {
            for (const QString& tool : tools.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
                const QString name = tool.trimmed();
                if (!name.isEmpty()) skill.tools.append(name);
            }
        }
        skill.available = true;
        skill.editable = true;
        skill.requiresShell = toolsNeedShell(skill.tools);
        skills.push_back(std::move(skill));
    }
    return skills;
}

} // namespace

namespace {
constexpr auto kSourceOverrideKey = "agent/skills/sourceOverride";

// Rewrites one entry of <dir>/manifest.json through `edit`. Every other key is
// preserved, so a hand-maintained manifest keeps its structure.
bool rewriteManifestEntry(const QString& dir, const QString& name,
                          const std::function<void(QJsonObject&)>& edit,
                          bool remove, QString* errorOut) {
    auto fail = [errorOut](const QString& why) {
        if (errorOut) *errorOut = why;
        return false;
    };
    const QString path = dir + QStringLiteral("/manifest.json");
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return fail(QStringLiteral("无法读取 %1。").arg(path));
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parseError);
    file.close();
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        return fail(QStringLiteral("manifest.json 不是有效的 JSON 对象。"));
    }
    QJsonObject root = document.object();
    QJsonArray skills = root.value(QStringLiteral("skills")).toArray();
    bool found = false;
    for (int i = 0; i < skills.size(); ++i) {
        QJsonObject entry = skills.at(i).toObject();
        if (entry.value(QStringLiteral("name")).toString() != name) continue;
        found = true;
        if (remove) {
            skills.removeAt(i);
        } else {
            edit(entry);
            skills.replace(i, entry);
        }
        break;
    }
    if (!found) return fail(QStringLiteral("manifest 里没有 %1。").arg(name));
    root.insert(QStringLiteral("skills"), skills);
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly)) return fail(QStringLiteral("无法写入 %1。").arg(path));
    out.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    if (!out.commit()) return fail(QStringLiteral("无法写入 %1。").arg(path));
    if (errorOut) errorOut->clear();
    return true;
}

QJsonObject sourceOverrides() {
    const QByteArray raw =
        QSettings().value(QLatin1String(kSourceOverrideKey)).toString().toUtf8();
    return QJsonDocument::fromJson(raw).object();
}
} // namespace

bool deleteSkill(const AgentSkill& skill, QString* errorOut) {
    auto fail = [errorOut](const QString& message) {
        if (errorOut) *errorOut = message;
        return false;
    };
    if (skill.source == QLatin1String("builtin")) {
        return fail(QStringLiteral("内置 Skill 不能删除；可先复制到用户目录再编辑。"));
    }
    const QString dir = QFileInfo(skill.sourcePath).absolutePath();
    const QString canonical = QFileInfo(dir).canonicalFilePath();
    if (canonical.isEmpty()) {
        return fail(QStringLiteral("找不到目录：%1").arg(dir));
    }
    // Only delete inside a Skill root: a symlinked or hand-edited sourcePath
    // must not turn this into "remove any directory".
    auto under = [&canonical](const QString& root) {
        const QString expanded = QDir(root).canonicalPath();
        return !expanded.isEmpty() &&
               (canonical == expanded ||
                canonical.startsWith(expanded + QLatin1Char('/')));
    };
    bool allowed = false;
    for (const QString& root : userSkillDirs()) allowed = allowed || under(root);
    const QString projectRoot = AgentSkillLibrary::instance().projectRoot();
    if (!projectRoot.isEmpty()) {
        allowed = allowed || under(projectSkillsDir(projectRoot));
    }
    if (!allowed) {
        return fail(QStringLiteral("只允许删除用户目录或本工程目录下的 Skill。"));
    }
    if (!QDir(canonical).removeRecursively()) {
        return fail(QStringLiteral("无法删除 %1").arg(canonical));
    }
    // A project Skill is listed in its manifest; leaving the entry behind would
    // keep showing a Skill whose file is gone.
    if (skill.source == QLatin1String("project")) {
        const QString manifestDir = QFileInfo(canonical).absolutePath();
        QString manifestError;
        if (!rewriteManifestEntry(manifestDir, skill.name, {}, /*remove=*/true,
                                  &manifestError)) {
            AgentSkillLibrary::instance().refresh();
            return fail(manifestError);
        }
    }
    AgentSkillLibrary::instance().refresh();
    return true;
}

QStringList userSkillDirs() {
    QStringList dirs;
    // Override for tests and portable installs; otherwise the canonical Claude
    // Skill tree wins over the app's own user directory.
    const QString envDir = qEnvironmentVariable("CSDSTUDIO_USER_SKILLS_DIR");
    if (!envDir.isEmpty()) {
        dirs.append(envDir);
        return dirs; // explicit override: do not also scan the home directory
    }
    const QString home = QDir::homePath();
    if (!home.isEmpty()) {
        dirs.append(home + QStringLiteral("/.claude/skills"));
        dirs.append(home + QStringLiteral("/.csdstudio/skills"));
    }
    return dirs;
}

QString userSkillsWriteDir() {
    const QString envDir = qEnvironmentVariable("CSDSTUDIO_USER_SKILLS_DIR");
    if (!envDir.isEmpty()) return envDir;
    return QDir::homePath() + QStringLiteral("/.csdstudio/skills");
}

bool copySkillToUserDir(const AgentSkill& skill, QString* targetPath,
                        QString* errorOut) {
    const auto fail = [errorOut](const QString& why) {
        if (errorOut) *errorOut = why;
        return false;
    };
    if (skill.sourcePath.isEmpty()) return fail(QStringLiteral("Skill 没有文件路径。"));
    const QFileInfo sourceInfo(skill.sourcePath);
    const QString sourceDir = sourceInfo.absolutePath();
    const QString destDir = userSkillsWriteDir() + QLatin1Char('/') + skill.name;
    QDir(destDir).removeRecursively();
    if (!QDir().mkpath(destDir)) return fail(QStringLiteral("无法创建用户 Skill 目录。"));

    QDirIterator it(sourceDir,
                    QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString from = it.next();
        const QString relative = QDir(sourceDir).relativeFilePath(from);
        const QString to = destDir + QLatin1Char('/') + relative;
        QDir().mkpath(QFileInfo(to).absolutePath());
        // A partially copied Skill would be worse than none: stop on failure.
        if (!QFile::copy(from, to)) return fail(QStringLiteral("复制 %1 失败。").arg(relative));
    }
    if (targetPath) {
        *targetPath = destDir + QStringLiteral("/SKILL.md");
    }
    if (errorOut) errorOut->clear();
    return true;
}


QString skillSourceOverride(const QString& name) {
    return sourceOverrides().value(name).toString();
}

void setSkillSourceOverride(const QString& name, const QString& source) {
    if (name.isEmpty()) return;
    QJsonObject overrides = sourceOverrides();
    if (source.isEmpty()) {
        overrides.remove(name);
    } else {
        overrides.insert(name, source);
    }
    QSettings().setValue(QLatin1String(kSourceOverrideKey),
                         QString::fromUtf8(QJsonDocument(overrides).toJson(QJsonDocument::Compact)));
    AgentSkillLibrary::instance().refresh();
}

bool updateProjectSkillHash(const AgentSkill& skill, QString* errorOut) {
    if (skill.source != QLatin1String("project")) {
        if (errorOut) *errorOut = QStringLiteral("只有工程 Skill 的哈希可以就地更新。");
        return false;
    }
    QFile file(skill.sourcePath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("无法读取 SKILL.md。");
        return false;
    }
    const QString hash = sha256Hex(file.readAll());
    file.close();
    const QString dir = QFileInfo(QFileInfo(skill.sourcePath).absolutePath()).absolutePath();
    const bool ok = rewriteManifestEntry(
        dir, skill.name,
        [&hash](QJsonObject& entry) {
            entry.insert(QStringLiteral("sha256"), hash);
            entry.insert(QStringLiteral("revision"),
                         entry.value(QStringLiteral("revision")).toInt() + 1);
        },
        /*remove=*/false, errorOut);
    if (ok) AgentSkillLibrary::instance().refresh();
    return ok;
}

QString projectSkillsDir(const QString& projectRoot) {
    if (projectRoot.isEmpty()) return QString();
    return QDir::cleanPath(projectRoot + QStringLiteral("/.csdstudio/skills"));
}

AgentSkillLibrary& AgentSkillLibrary::instance() {
    static AgentSkillLibrary library;
    return library;
}

void AgentSkillLibrary::setProjectRoot(const QString& projectRoot) {
    projectRoot_ = projectRoot;
}

void AgentSkillLibrary::setProjectSkillsEnabled(bool enabled) {
    projectSkillsEnabled_ = enabled;
}

void AgentSkillLibrary::refresh() {
    skills_.clear();
    sourceDir_.clear();
    loaded_ = false;

    // Higher-priority sources first: a trusted project Skill overrides a user
    // Skill, which overrides a built-in with the same name. Overridden entries
    // are kept (shadowed) so the manager can show what is being hidden.
    std::vector<AgentSkill> projectSkills;
    if (projectSkillsEnabled_ && !projectRoot_.isEmpty()) {
        const QString projectDir = projectSkillsDir(projectRoot_);
        if (QFileInfo::exists(projectDir + QStringLiteral("/manifest.json"))) {
            projectSkills =
                loadManifestSkills(projectDir, QStringLiteral("project"), nullptr);
            if (sourceDir_.isEmpty()) sourceDir_ = projectDir;
        }
    }
    std::vector<AgentSkill> userSkills;
    for (const QString& userDir : userSkillDirs()) {
        if (!QDir(userDir).exists()) continue;
        std::vector<AgentSkill> batch =
            loadLooseSkills(userDir, QStringLiteral("user"), nullptr);
        for (AgentSkill& skill : batch) userSkills.push_back(std::move(skill));
    }
    std::vector<AgentSkill> builtinSkills;
    for (const QString& candidate : candidateSkillDirs()) {
        if (QFileInfo::exists(candidate + QStringLiteral("/manifest.json"))) {
            sourceDir_ = QDir(candidate).absolutePath();
            builtinSkills =
                loadManifestSkills(sourceDir_, QStringLiteral("builtin"), nullptr);
            break;
        }
    }

    // Winner per name: the default order below, unless the user pinned a source
    // for that name in the manager.
    QHash<QString, QString> winners;
    auto noteWinner = [&winners](const std::vector<AgentSkill>& batch) {
        for (const AgentSkill& skill : batch) {
            if (!winners.contains(skill.name)) winners.insert(skill.name, skill.source);
        }
    };
    noteWinner(projectSkills);
    noteWinner(userSkills);
    noteWinner(builtinSkills);
    const QJsonObject overrides = sourceOverrides();
    for (auto it = overrides.begin(); it != overrides.end(); ++it) {
        const QString source = it.value().toString();
        const auto provides = [&source, &it](const std::vector<AgentSkill>& batch) {
            return std::any_of(batch.begin(), batch.end(), [&](const AgentSkill& skill) {
                return skill.name == it.key() && skill.source == source;
            });
        };
        if (provides(projectSkills) || provides(userSkills) || provides(builtinSkills)) {
            winners.insert(it.key(), source);
        }
    }

    auto append = [this, &winners](std::vector<AgentSkill>&& batch, bool editable) {
        for (AgentSkill& skill : batch) {
            skill.editable = editable;
            skill.shadowed = winners.value(skill.name) != skill.source;
            skills_.push_back(std::move(skill));
        }
    };
    append(std::move(projectSkills), /*editable=*/true);
    append(std::move(userSkills), /*editable=*/true);
    append(std::move(builtinSkills), /*editable=*/false);
    loaded_ = !skills_.empty();
}

const AgentSkill* AgentSkillLibrary::find(const QString& name) const {
    for (const AgentSkill& skill : skills_) {
        if (skill.name == name && !skill.shadowed) return &skill;
    }
    return nullptr;
}

std::vector<AgentSkillPreview> previewProjectSkills(const QString& projectRoot,
                                                    QString* errorOut) {
    std::vector<AgentSkillPreview> previews;
    const QString dir = projectSkillsDir(projectRoot);
    if (dir.isEmpty() ||
        !QFileInfo::exists(dir + QStringLiteral("/manifest.json"))) {
        if (errorOut) *errorOut = QStringLiteral("项目中没有 .csdstudio/skills/manifest.json。");
        return previews;
    }
    for (const AgentSkill& skill : loadManifestSkills(dir, QStringLiteral("project"),
                                                      errorOut)) {
        AgentSkillPreview preview;
        preview.name = skill.name;
        preview.revision = skill.revision;
        preview.sha256 = skill.sha256;
        preview.sourcePath = skill.sourcePath;
        preview.available = skill.available;
        preview.unavailableReason = skill.unavailableReason;
        previews.push_back(std::move(preview));
    }
    return previews;
}

namespace {
constexpr auto kIndexDisabledKey = "agent/skills/indexDisabled";
} // namespace

QStringList skillIndexDisabledNames() {
    return QSettings().value(QLatin1String(kIndexDisabledKey)).toStringList();
}

void setSkillIndexEnabled(const QString& name, bool enabled) {
    if (name.isEmpty()) return;
    QStringList names = skillIndexDisabledNames();
    if (enabled) {
        names.removeAll(name);
    } else if (!names.contains(name)) {
        names.append(name);
    }
    QSettings().setValue(QLatin1String(kIndexDisabledKey), names);
}

// Keep the always-injected index small: it is paid on every single request.
constexpr int kSkillIndexDescriptionChars = 120;

QString skillIndexText() {
    AgentSkillLibrary& library = AgentSkillLibrary::instance();
    if (!library.loaded()) library.refresh();
    if (library.skills().empty()) return QString();
    const QStringList disabled = skillIndexDisabledNames();
    QString text = QStringLiteral(
        "Skills (read full text with read_skill; the CLI Skill tool cannot load "
        "these):");
    for (const AgentSkill& skill : library.skills()) {
        if (skill.shadowed || disabled.contains(skill.name)) continue;
        // An unavailable Skill cannot be read, so its line is pure token cost.
        if (!skill.available) continue;
        QString tag;
        if (skill.source == QLatin1String("project")) {
            tag = QStringLiteral(" [project]");
        } else if (skill.source == QLatin1String("user")) {
            tag = QStringLiteral(" [user]");
        }
        // Tell the model up front that the workflow needs a shell the built-in
        // runtime does not have, so it plans around the gap instead of failing.
        if (skill.requiresShell) tag += QStringLiteral(" [needs shell: CLI only]");
        // Descriptions are written for humans and can run to paragraphs; the
        // index only needs enough to pick a Skill. The full text is one
        // read_skill call away, so cap it hard.
        QString description = skill.description.simplified();
        if (description.size() > kSkillIndexDescriptionChars) {
            description = description.left(kSkillIndexDescriptionChars - 1) +
                          QStringLiteral("…");
        }
        text += QStringLiteral("\n- %1: %2%3").arg(skill.name, description, tag);
    }
    return text;
}

QString designToUiPromptTemplate(const QString& docId, int imageCount,
                                 const QString& imagePath, bool stagedImages) {
    const QString target = docId.isEmpty()
                               ? QStringLiteral("当前活动文档（没有合适的文档时先用 "
                                                "create_document 新建 scene）")
                               : docId;
    const QString source =
        !imagePath.isEmpty()
            ? QStringLiteral("工程内设计图：%1（先用 get_resources 定位，再用 "
                             "read_asset_image 查看）。\n")
                  .arg(imagePath)
        : imageCount > 0
            ? (stagedImages
                   ? QStringLiteral("附图：%1 张（以临时文件随本轮提供，路径见本轮末尾；"
                                    "先用 read_asset_image 逐张查看）。\n")
                         .arg(imageCount)
                   : QStringLiteral("附图：%1 张（按附件顺序；多个界面时以第一张为主）。\n")
                         .arg(imageCount))
            : QStringLiteral("附图：0 张（本轮未提供设计图；先请用户给出工程内"
                             "图片路径或附件，不要凭空发挥）。\n");
    return QStringLiteral(
               "按设计图生成 UI。先 read_skill csd-design-to-ui，严格按该 Skill 的流程执行。\n"
               "目标文档：%1\n%2"
               "若没有合适的文档，先用 create_document 新建 scene 文档，再开始搭建。\n"
               "要求：\n"
               "1. 先描述附图的结构（容器 / 文本 / 按钮 / 图标与相对位置），再开始搭建；\n"
               "2. 在目标文档中新建节点并命名，不按名称猜测已有节点；\n"
               "3. 图片资源只引用 get_resources / get_atlas_frames 中真实存在的项，"
               "缺失时用占位色块并在汇报里列出；\n"
               "4. 完成后优先用 compare_viewport_to_image 对照附图，按差异区域修正，"
               "最多两轮；工具不可用时再 capture_viewport 截图对照；\n"
               "5. 最后 run_lint，汇报新增节点 ID、使用的资源、无法还原的部分。\n"
               "不要修改目标文档之外的任何内容。")
        .arg(target, source);
}

} // namespace csdstudio::app::agent
