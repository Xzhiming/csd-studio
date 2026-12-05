#pragma once

#include <QJsonObject>

#include "app/agent/AgentTypes.h"

namespace csdstudio::app::agent {

class AgentBridge;
class AgentHost;

// Builds the context injected at the start of an agent turn (design doc section 9).
QJsonObject buildLiveContext(AgentHost& host, AgentBridge& bridge, Profile profile);

} // namespace csdstudio::app::agent
