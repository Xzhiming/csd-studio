#pragma once

namespace csdstudio::app::agent {

class AgentBridge;
class ToolRegistry;

// Registers the P0 read-only tool set on `registry`. Handlers call back into
// `bridge` for document identity and JSON serialization.
void registerReadTools(ToolRegistry& registry, AgentBridge& bridge);

// Registers the P1 write tools (edit profile and above). Every handler writes
// through CsdEditorSession so the change lands on the undo stack and bumps the
// document revision.
void registerEditTools(ToolRegistry& registry, AgentBridge& bridge);

} // namespace csdstudio::app::agent
