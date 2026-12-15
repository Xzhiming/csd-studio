#include "app/agent/AgentTools.h"

#include "app/agent/AgentBridge.h"
#include "app/agent/AgentToolsInternal.h"
#include "app/agent/ToolRegistry.h"

namespace csdstudio::app::agent {

void registerEditTools(ToolRegistry& registry, AgentBridge& bridge) {
    registerTransformTools(registry, bridge);
    registerStructureTools(registry, bridge);
    registerSelectionTools(registry, bridge);
    registerAppearanceTools(registry, bridge);
    registerResourceTools(registry, bridge);
    registerAtlasTools(registry, bridge);
    registerTimelineTools(registry, bridge);
    registerDocumentTools(registry, bridge);
    registerPatchTools(registry, bridge);
    registerTurnTools(registry, bridge);
}

} // namespace csdstudio::app::agent
