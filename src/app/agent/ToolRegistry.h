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

    void add(ToolMeta meta, Handler handler);

    const ToolMeta* meta(const QString& name) const;
    const Handler* handler(const QString& name) const;

    // Tools visible under `profile`, in registration order, as MCP tool objects.
    QJsonArray toolsJson(Profile profile) const;
    QStringList names(Profile profile) const;

    size_t size() const { return entries_.size(); }

private:
    struct Entry {
        ToolMeta meta;
        Handler handler;
    };
    std::vector<Entry> entries_;
};

} // namespace csdstudio::app::agent
