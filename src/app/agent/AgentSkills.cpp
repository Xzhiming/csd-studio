#include "app/agent/AgentSkills.h"

#include <QCryptographicHash>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QSet>
#include <QStringList>

namespace csdstudio::app::agent {

namespace {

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
    return QString::fromLatin1(
        QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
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

} // namespace

AgentSkillLibrary& AgentSkillLibrary::instance() {
    static AgentSkillLibrary library;
    return library;
}

void AgentSkillLibrary::refresh() {
    skills_.clear();
    sourceDir_.clear();
    loaded_ = false;

    QString dir;
    for (const QString& candidate : candidateSkillDirs()) {
        if (QFileInfo::exists(candidate + QStringLiteral("/manifest.json"))) {
            dir = QDir(candidate).absolutePath();
            break;
        }
    }
    if (dir.isEmpty()) return;
    sourceDir_ = dir;

    QFile manifestFile(dir + QStringLiteral("/manifest.json"));
    if (!manifestFile.open(QIODevice::ReadOnly)) return;
    QJsonParseError parseError;
    const QJsonDocument manifest =
        QJsonDocument::fromJson(manifestFile.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !manifest.isObject()) {
        return;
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
        // The name becomes a path component; reject traversal even though the
        // built-in manifest is shipped with the app.
        if (skill.name.contains(QLatin1Char('/')) ||
            skill.name.contains(QLatin1Char('\\')) ||
            skill.name == QLatin1String(".") || skill.name == QLatin1String("..")) {
            continue;
        }
        seen.insert(skill.name);
        skill.description = object.value(QStringLiteral("description")).toString();
        skill.revision = object.value(QStringLiteral("revision")).toInt();
        skill.sha256 = object.value(QStringLiteral("sha256")).toString().toLower();
        skill.tools = stringList(object.value(QStringLiteral("tools")));
        skill.requires = stringList(object.value(QStringLiteral("requires")));
        skill.sourcePath = dir + QStringLiteral("/") + skill.name +
                           QStringLiteral("/SKILL.md");

        QFile file(skill.sourcePath);
        if (!file.open(QIODevice::ReadOnly)) {
            skill.unavailableReason = QStringLiteral("无法读取 SKILL.md。");
            skills_.push_back(std::move(skill));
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
        skills_.push_back(std::move(skill));
    }
    loaded_ = true;
}

const AgentSkill* AgentSkillLibrary::find(const QString& name) const {
    for (const AgentSkill& skill : skills_) {
        if (skill.name == name) return &skill;
    }
    return nullptr;
}

QString skillIndexText() {
    AgentSkillLibrary& library = AgentSkillLibrary::instance();
    if (!library.loaded()) library.refresh();
    if (library.skills().empty()) return QString();
    QString text = QStringLiteral("Built-in skills (read full text with read_skill):");
    for (const AgentSkill& skill : library.skills()) {
        text += QStringLiteral("\n- %1: %2%3")
                    .arg(skill.name, skill.description,
                         skill.available ? QString()
                                         : QStringLiteral(" (unavailable: %1)")
                                               .arg(skill.unavailableReason));
    }
    return text;
}

} // namespace csdstudio::app::agent
