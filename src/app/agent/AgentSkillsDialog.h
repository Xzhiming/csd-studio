#pragma once

class QDialog;
class QWidget;

namespace csdstudio::app::agent {

// Skill manager: lists every Skill the Agent can see, grouped by source
// (工程 / 用户 / 内置), with its availability and the reason it is unavailable
// or shadowed. Skills stored outside the app bundle are edited in place; a
// built-in Skill is first copied into the user directory (~/.csdstudio/skills)
// so the app bundle is never modified.
void showAgentSkillsDialog(QWidget* parent);

// The same dialog without exec(), for the smoke runner's layout screenshot.
QDialog* createAgentSkillsDialog(QWidget* parent);

} // namespace csdstudio::app::agent
