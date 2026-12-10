#include "app/agent/ToolRegistry.h"

namespace csdstudio::app::agent {

void ToolRegistry::add(ToolMeta meta, Handler handler, Validator validator) {
    entries_.push_back(
        Entry{std::move(meta), std::move(handler), std::move(validator)});
}

const ToolMeta* ToolRegistry::meta(const QString& name) const {
    for (const Entry& entry : entries_) {
        if (entry.meta.name == name) return &entry.meta;
    }
    return nullptr;
}

const ToolRegistry::Handler* ToolRegistry::handler(const QString& name) const {
    for (const Entry& entry : entries_) {
        if (entry.meta.name == name) return &entry.handler;
    }
    return nullptr;
}

const ToolRegistry::Validator* ToolRegistry::validator(const QString& name) const {
    for (const Entry& entry : entries_) {
        if (entry.meta.name == name && entry.validator) return &entry.validator;
    }
    return nullptr;
}

QJsonArray ToolRegistry::toolsJson(Profile profile, bool includeCliOnly) const {
    QJsonArray tools;
    for (const Entry& entry : entries_) {
        const ToolMeta& meta = entry.meta;
        if (meta.cliOnly && !includeCliOnly) continue;
        if (static_cast<int>(profile) < static_cast<int>(meta.minProfile)) continue;
        if (!profileAllows(profile, meta.effects)) continue;

        QJsonObject tool;
        tool.insert(QStringLiteral("name"), meta.name);
        tool.insert(QStringLiteral("title"), meta.title);
        tool.insert(QStringLiteral("description"), meta.description);
        tool.insert(QStringLiteral("inputSchema"), meta.inputSchema);

        bool readOnly = true;
        QJsonArray effects;
        for (const ToolEffect effect : meta.effects) {
            if (!isReadOnlyEffect(effect)) readOnly = false;
            effects.append(toolEffectName(effect));
        }

        QJsonObject annotations;
        annotations.insert(QStringLiteral("readOnlyHint"), readOnly);
        annotations.insert(QStringLiteral("destructiveHint"), meta.destructive);
        annotations.insert(QStringLiteral("idempotentHint"), meta.idempotent);
        annotations.insert(QStringLiteral("openWorldHint"), false);
        tool.insert(QStringLiteral("annotations"), annotations);

        QJsonObject customMeta;
        customMeta.insert(QStringLiteral("com.csdstudio/effects"), effects);
        customMeta.insert(QStringLiteral("com.csdstudio/targetType"), meta.targetType);
        customMeta.insert(QStringLiteral("com.csdstudio/requiresConfirmation"),
                          meta.requiresConfirmation);
        if (!meta.requiresAtLeastOne.isEmpty()) {
            customMeta.insert(QStringLiteral("com.csdstudio/requiresAtLeastOne"),
                              QJsonArray::fromStringList(meta.requiresAtLeastOne));
        }
        tool.insert(QStringLiteral("_meta"), customMeta);

        tools.append(tool);
    }
    return tools;
}

QStringList ToolRegistry::names(Profile profile) const {
    QStringList result;
    for (const Entry& entry : entries_) {
        const ToolMeta& meta = entry.meta;
        if (static_cast<int>(profile) < static_cast<int>(meta.minProfile)) continue;
        if (!profileAllows(profile, meta.effects)) continue;
        result.append(meta.name);
    }
    return result;
}

} // namespace csdstudio::app::agent
