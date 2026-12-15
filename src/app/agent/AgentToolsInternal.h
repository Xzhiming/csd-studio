#pragma once

namespace csdstudio::app::agent {

class AgentBridge;
class ToolRegistry;

void registerTransformTools(ToolRegistry& registry, AgentBridge& bridge);
void registerStructureTools(ToolRegistry& registry, AgentBridge& bridge);
void registerPatchTools(ToolRegistry& registry, AgentBridge& bridge);
void registerSelectionTools(ToolRegistry& registry, AgentBridge& bridge);
void registerAppearanceTools(ToolRegistry& registry, AgentBridge& bridge);
void registerResourceTools(ToolRegistry& registry, AgentBridge& bridge);
void registerAtlasTools(ToolRegistry& registry, AgentBridge& bridge);
void registerTimelineTools(ToolRegistry& registry, AgentBridge& bridge);
void registerDocumentTools(ToolRegistry& registry, AgentBridge& bridge);
void registerTurnTools(ToolRegistry& registry, AgentBridge& bridge);

} // namespace csdstudio::app::agent
