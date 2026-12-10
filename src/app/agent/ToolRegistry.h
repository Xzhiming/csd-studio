#pragma once

#include <QJsonArray>
#include <QStringList>
#include <functional>
#include <vector>

#include "app/agent/AgentTypes.h"

namespace csdstudio::app::agent {

class ToolRegistry {
public:
    using Handler = std::function<ToolResult(const QJsonObject& args, const ToolContext& ctx)>;
    // Read-only pre-flight check for tools that ask the user to confirm. It runs
    // before the prompt, so a call that cannot possibly succeed reports its error
    // instead of making the user approve it first. Must not mutate the project.
    using Validator = std::function<ToolResult(const QJsonObject& args, const ToolContext& ctx)>;

    void add(ToolMeta meta, Handler handler, Validator validator = {});

    const ToolMeta* meta(const QString& name) const;
    const Handler* handler(const QString& name) const;
    const Validator* validator(const QString& name) const;

    // Tools visible under `profile`, in registration order, as MCP tool objects.
    QJsonArray toolsJson(Profile profile, bool includeCliOnly = true) const;
    QStringList names(Profile profile) const;

    size_t size() const { return entries_.size(); }

private:
    struct Entry {
        ToolMeta meta;
        Handler handler;
        Validator validator;
    };
    std::vector<Entry> entries_;
};

} // namespace csdstudio::app::agent
