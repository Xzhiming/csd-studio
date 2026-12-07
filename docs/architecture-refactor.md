# 架构重构设计

> 状态：已确认，阶段 1–4 完成
> 范围：`src/app` 的分层与职责边界；`src/core`、`csd2csb` 只做内部拆分，不改变对外行为
> 原则：行为不变、工具协议不变、撤销语义不变、每个阶段独立可回滚

## 1. 背景

项目已经具备可用的编辑器和 Agent 能力，但代码是在功能迭代中持续堆叠出来的。重构前的基线规模：

| 文件 | 行数 | 观察 |
| --- | ---: | --- |
| `src/app/agent/AgentTools.cpp` | 4022 | schema、校验、领域写入、JSON 序列化、宿主调用混在一起 |
| `src/app/panels/InspectorPanel.cpp` | 3247 | 123 处直接调用 `session().setXxx()` |
| `src/app/MainWindow.cpp` | 3238 | 82 个方法、65 处 connect，窗口壳与业务控制器合一 |
| `src/core/scene/SceneModel.cpp` | 3149 | XML 模型、树解析、动画、UndoStack、全部编辑命令 |
| `src/app/viewport/SceneViewport.cpp` | 2882 | 渲染、拾取、相机、拖放、参考线、标尺、对齐 |
| `src/app/panels/ResourcePanel.cpp` | 2124 | 资源树、预览、拖放、文件操作 |

这不是单纯的“文件太长”，而是三层边界同时失守：

1. **Model 与 View 混在一起**：`EditorDocument` 同时保存文档数据和缩放、平移、参考线、节点锁定等视图状态。
2. **Controller 缺失**：面板和画布直接改 `CsdEditorSession`；`MainWindow` 既当窗口又当工作区控制器。
3. **领域规则重复**：属性白名单、资源槽位、文本/动画写入规则在面板、画布、Agent 工具里各写一遍。

核心层本身是健康的：`src/core` 不依赖 Qt，`csd2csb` 是独立库，所有写入都经过 `UndoStack`/`BytePatch`，并且有 22 个测试兜底。这次重构不推倒这些基础。

## 2. 问题诊断

### 2.1 `MainWindow` 是 God Object

`MainWindow` 当前同时负责：

- 窗口、菜单、工具栏、Dock 布局、状态栏；
- `documents_` 容器、活动标签、打开/关闭/保存、未保存提示、会话恢复；
- 选择协调、结构编辑入口、剪贴板；
- CSB/JSON 导出、图集生成、资源审计、工程设置；
- Agent 宿主适配（`AgentHost`）；
- 一批 `--smoke-*` 自动化入口。

后果：任何新功能都要改 `MainWindow`；面板只能通过大量信号与它耦合；无法在没有主窗口的情况下测试文档生命周期。

### 2.2 `EditorDocument` 把视图状态当模型状态

`EditorDocument` 除了 `CsdEditorSession`，还持有：

- `selectedPath_` / `selectionPaths_`（选择）；
- `zoom_` / `panOffset_` / `cameraInitialized_`（相机）；
- `verticalGuides_` / `horizontalGuides_`（参考线）；
- `lockedKeys_`（编辑锁定）。

这些状态属于“某个视图如何展示这份文档”，不属于文档内容。它们进入模型后，同一份文档无法拥有两个独立视图，保存/重开文档时也容易把临时状态混进生命周期。

### 2.3 `CsdEditorSession` 职责过重

`CsdEditorSession` 目前是：

- XML 文档与 `SceneNode` 树的所有者；
- revision 与 `UndoStack` 的所有者；
- 几十个节点、资源、动画编辑命令的实现；
- 部分 JSON/属性规则的隐含来源。

它作为“会话门面”是合理的，但所有命令实现都堆在同一个 3000 行文件里，导致新增一种编辑就要继续扩张，且无法按领域单独测试。

### 2.4 面板绕过控制器直接写模型

`InspectorPanel.cpp` 有 123 处直接调用 `session().setXxx()`；`TimelinePanel` 15 处，`SceneViewport` 8 处。后果：

- 面板知道过多模型细节（哪个 ctype 用哪个 setter、哪些属性要联动）；
- 同样的规则在 Agent 工具里又实现一遍，行为容易漂移；
- 无法统一做“只读模式/预览模式/协作锁”等横切控制。

### 2.5 Agent 模块内部层次不清

- `AgentBridge` 同时处理 HTTP/MCP 协议、会话与 Turn、审计、文档 ID、节点 ID、JSON 序列化；
- `AgentTools.cpp` 同时处理工具 schema、参数校验、领域操作和返回值组装；
- 工具 handler 直接依赖 `EditorDocument`/`CsdEditorSession`/`AgentHost`，无法在没有 MCP 的环境里复用或测试。

### 2.6 属性规则没有单一来源

以下规则至少存在两套实现：

| 规则 | 现状位置 |
| --- | --- |
| 属性白名单 / ctype 差异 | `InspectorPanel`、`AgentTools::set_node_props` |
| 资源槽位（FileData/NormalFileData/...） | `InspectorPanel`、`AgentTools::resourceSlots`、`CsdTemplates` |
| 文本/字号/描边/阴影 | `InspectorPanel`、`AgentTools::set_node_text` |
| 时间轴关键帧写入 | `TimelinePanel`、`SceneModel`、Agent 工具 |
| 布局边距/Scale9 联动 | `InspectorPanel`、`SceneModel` |

### 2.7 `SceneViewport` 多职责

渲染、坐标变换、相机、拾取、框选、拖放、参考线、标尺、对齐/分布都在一个文件里。渲染逻辑与交互逻辑无法独立演进，也难以做无 UI 的几何测试。

## 3. 目标架构

### 3.1 分层

```
core/                         纯 C++，不依赖 Qt
  scene/                      SceneDocument：XML + SceneNode 树 + revision
  edit/                       UndoStack、BytePatch、编辑命令（按领域拆分）
  animation/                  AnimationData 与时间轴命令
  workspace/                  WorkspacePaths、资源索引

app/
  document/                   EditorDocument（文件 + SceneDocument）
                              DocumentViewState（选择/相机/参考线/锁定）
  workspace/                  WorkspaceController（打开/关闭/保存/标签/会话恢复）
  project/                    ProjectSettingsController、ExportController
  controllers/                NodeEditController、TimelineController、SelectionController
  services/                   NodePropertySchema、NodeEditService、ResourceService
  views/                      MainWindow（壳）、panels、viewport
  agent/
    transport/                McpHttpServer：HTTP/JSON-RPC
    session/                  AgentBridge：Turn、token、审计、文档/节点 ID
    tools/                    Read/Node/Resource/Layout/Animation/Export 工具注册
    services/                 工具使用的领域服务（可与 controllers 共享）
```

### 3.2 职责表

| 模块 | 只负责 | 不负责 |
| --- | --- | --- |
| `SceneDocument` | 文档字节、解析后的树、revision | 选择、相机、UI 状态、文件对话框 |
| `UndoStack` / 命令 | 字节级变更与撤销 | 业务规则判断、权限 |
| `EditorDocument` | 文件路径、加载/保存、`SceneDocument` 持有 | 选择、相机、参考线、锁定 |
| `DocumentViewState` | 选择、相机、参考线、锁定 | 文档内容、撤销 |
| `WorkspaceController` | 文档集合、标签、打开/关闭/保存、未保存提示 | 菜单/窗口布局 |
| `NodeEditService` | 节点写操作的校验、规则、调用命令 | MCP 协议、JSON schema |
| `NodePropertySchema` | ctype → 允许属性、资源槽位、文本规则 | 具体写入 |
| `MainWindow` | 菜单、Dock、状态栏、把 View 事件接到 Controller | 文档生命周期、领域规则 |
| `AgentBridge` | MCP 会话、Turn、token、审计 | 工具领域实现 |
| `Agent tools` | schema + 参数解析 + 调 Service + 组装结果 | 直接改 session |

### 3.3 依赖规则（硬约束）

1. `core` 不得包含任何 `Q*` 头文件（当前已满足）。
2. `views` 不得调用 `session().setXxx()` / `undo()` / `redo()`；写操作只能调 Controller/Service。
3. `Agent tools` 不得直接持有 `EditorDocument` 做写入；通过注入的 Service 完成。
4. `transport` 不得包含领域类型（`SceneNode`、`ResourceSpec` 等）。
5. `EditorDocument` 不得包含 `QWidget`、相机、选择、参考线、锁定。
6. 同一属性规则只能有一个定义点；面板、画布、Agent 都从 `NodePropertySchema` 取。
7. 工具名称、参数 schema、错误码、撤销字节语义保持不变。

可以把第 2 条做成 CI 检查（grep 白名单），避免重构后重新腐化。

### 3.4 关键接口草案

以下只定义职责，不锁定具体签名；实施时以最小改动为准。

```cpp
// app/document/DocumentViewState.h
class DocumentViewState {
public:
    const std::vector<std::vector<int>>& selection() const;
    void setSelection(std::vector<std::vector<int>> paths);
    double zoom() const; / void setZoom(double);
    QPointF pan() const; / void setPan(QPointF);
    const std::vector<double>& verticalGuides() const;
    bool isLocked(const SceneNode& node) const;
};

// app/workspace/WorkspaceController.h
class WorkspaceController : public QObject {
public:
    bool open(const QString& csdPath, QString* error);
    bool close(int index, bool* cancelled);
    bool save(int index, QString* error);
    EditorDocument* activeDocument() const;
signals:
    void documentOpened(int index);
    void documentClosed(int index);
    void activeDocumentChanged(int index);
};

// app/services/NodeEditService.h
class NodeEditService {
public:
    EditResult setTransform(EditorDocument& doc, const std::vector<int>& path,
                            const TransformPatch& patch);
    EditResult setProperty(EditorDocument& doc, const std::vector<int>& path,
                           const QString& name, const QJsonValue& value);
    // 校验、no-op、撤销归属、Review 记录都在这里统一处理。
};

// agent/tools/AgentToolContext.h
struct AgentToolContext {
    NodeEditService* nodes;
    ResourceService* resources;
    AnimationService* animation;
    EditorDocumentRegistry* documents;
};
```

## 4. MVC 映射

| MVC | 本项目对应 | 说明 |
| --- | --- | --- |
| Model | `SceneDocument`、`SceneNode`、`AnimationData`、`UndoStack` | 纯数据与命令，不感知 UI |
| View | `MainWindow` 壳、panels、`SceneViewport` | 只渲染和发 intent，不直接写模型 |
| Controller | `WorkspaceController`、`NodeEditController`、`TimelineController` | 接收 View 事件，调用 Service，发出变更通知 |

`EditorDocument` 不是 Model 也不是 Controller，而是“打开中的文档句柄”：组合 `SceneDocument` 与 `DocumentViewState`，由 `WorkspaceController` 管理生命周期。

## 5. 分阶段迁移

每个阶段都要求：`cmake --build build` 通过、`QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure` 保持 22/22、工具 schema 与撤销语义不变。阶段之间独立提交，可单独回滚。

### 阶段 0：护栏与基线（本次）

- 提交本设计文档。
- 记录当前工具清单、schema、错误码与测试基线。
- 确定依赖规则和 CI 检查方式（先 code review，后续可脚本化）。
- 不修改任何实现。

验收：文档评审通过；工作区干净。

### 阶段 1：Agent 模块拆分（低风险，优先）

目标：把 4022 行 `AgentTools.cpp` 和 `AgentBridge` 的混合职责拆开，行为完全不变。

步骤：

1. `AgentToolSupport.{h,cpp}`：schema 构造、`resolveDoc`、revision 校验、颜色/向量/资源 JSON 等共享函数。
2. `AgentToolsRead.cpp`：现有 15 个只读工具原样迁入。
3. 编辑工具按领域拆为 `AgentToolsTransform/Structure/Selection/Appearance/Resource/Turn.cpp`，每个文件只注册本领域工具。
4. `AgentTools.cpp` 只保留 `registerReadTools` / `registerEditTools` 聚合入口。
5. 从 `AgentBridge` 抽出 `NodeIdentity`（docId/nodeId 解析）与 `NodeJson`（节点/层级序列化），`AgentBridge` 保留 MCP、Turn、审计。
6. 工具 handler 仍可先直接访问 session；阶段 3 再迁到 Service，避免一次改两层。

验收：`test_agent_bridge` 全绿；工具名、schema、错误码与提交 `de77dfc` 完全一致；`AgentTools.cpp` 降到 100 行以内。

### 阶段 2：Workspace 与文档生命周期

目标：把文档集合、标签和打开/保存/关闭从 `MainWindow` 移出。

步骤：

1. 新增 `WorkspaceController`，接管 `documents_`、`activeTabIndex_`、打开/关闭/保存/会话恢复。
2. `MainWindow` 只保留菜单/Dock/状态栏与信号接线。
3. `EditorDocument` 拆为 `EditorDocument`（文件 + SceneDocument）与 `DocumentViewState`（选择/相机/参考线/锁定）。
4. 先保留兼容访问器，逐个迁移调用点，最后删除旧接口。
5. 导出、工程设置后续由 `ExportController` / `ProjectSettingsController` 接管。

验收：打开/关闭/保存/未保存提示/会话恢复行为不变；新增 `test_workspace_controller` 覆盖生命周期；`MainWindow.cpp` 行数显著下降。

### 阶段 3：编辑规则单一来源

目标：面板、画布、Agent 共用同一套领域写入规则。

步骤：

1. 提取 `NodePropertySchema`：ctype → 属性白名单、资源槽位、文本规则、布局/Scale9 限制。
2. 提取 `NodeEditService` / `ResourceService` / `AnimationService`：负责校验、no-op、撤销归属与 Review 记录。
3. `Agent tools` 改为“解析参数 → 调 Service → 组装结果”，不再直接调用 session 写接口。
4. `InspectorPanel`、`TimelinePanel`、`SceneViewport` 的写调用改为 Controller/Service。
5. 用表驱动测试覆盖白名单与槽位，确保面板与 Agent 结果一致。

验收：`InspectorPanel` 中 `session().set*` 归零；Agent 与面板对同一属性产生相同字节变更；撤销仍按轮/按步正确。

### 阶段 4：视图层拆分

目标：降低 `SceneViewport` 与大型面板的复杂度。

步骤：

1. `SceneViewport` 拆为渲染器、相机/坐标变换、拾取、交互工具（拖放/框选/对齐/参考线）。
2. `InspectorPanel` 按 ctype 拆成多个属性编辑器（共用 `NodePropertySchema`）。
3. `ResourcePanel` 拆出资源扫描/预览/文件操作。
4. 清理 `MainWindow` 的 `--smoke-*` 入口，迁到独立的自动化辅助类。

验收：渲染/交互行为不变；几何与拾取逻辑有无 UI 测试；各文件控制在可维护规模。

## 6. 测试策略

- **行为基线**：现有 22 个测试全部保留，禁止为了让重构通过而放宽断言。
- **字节级回归**：所有写工具继续验证“撤销后 CSD 字节完全一致”。
- **服务层测试**：为 `NodeEditService`、`NodePropertySchema`、`WorkspaceController` 增加不依赖 MCP/窗口的测试。
- **契约测试**：工具名、schema、错误码对比重构前的快照。
- **依赖检查**：`scripts/check_architecture.py` 已加入 ctest（`architecture_dependencies`），检查 `views` 不含 `session().set*`/`undo()`/`redo()`、`core` 不含 Qt 头、`transport` 不含领域类型、Agent 工具不直接写 session。

## 7. 风险与处理

| 风险 | 处理 |
| --- | --- |
| 一次性搬动导致隐藏耦合暴露 | 阶段 1 只做机械拆分，不改逻辑；每步编译+测试 |
| 信号/槽连接遗漏 | 先保留兼容接口，迁移调用点后再删；用 `test_agent_bridge` 与 UI 冒烟兜底 |
| 重构期间新功能冲突 | 阶段内冻结相关区域的新功能；Agent 新工具等阶段 1 完成后再加 |
| 面板与 Agent 规则漂移 | 阶段 3 用同一 Service 与表驱动测试强制统一 |
| 公共库同步 | Agent 相关重构只留私有库；非 Agent 部分是否同步 `public-local` 单独决定 |
| 工期不可控 | 每阶段都是可交付状态；可停在任意阶段，不要求一次完成 |

## 8. 非目标

- 不更换 UI 框架、不引入 QML。
- 不重写 `csd2csb` 序列化/检查算法。
- 不改变 MCP 协议、工具名称、参数 schema 与错误码。
- 不改变撤销粒度、Turn 语义与审计格式。
- 不把 `core` 改成 Qt 模型；Qt 适配留在 `app`。

## 9. 验收标准

1. `AgentTools.cpp` 只做注册聚合，单文件不超过 100 行。
2. `MainWindow.cpp` 不包含文档生命周期与导出实现。
3. `EditorDocument` 不包含选择、相机、参考线、锁定。
4. `views` 目录内没有 `session().set*` / `undo()` / `redo()` 调用。
5. 属性白名单、资源槽位、文本规则各只有一处定义。
6. 全量测试保持通过，工具契约与撤销字节语义不变。
7. 每个阶段独立提交，可单独回滚。

## 10. 待确认

1. 重构分支从 `main` 还是当前 `feat/p0b-agent-launcher` 拉出；阶段 1 是否直接在当前分支完成。
2. 阶段 2/3 是否引入 `QAbstractItemModel` 承载层级/选择，还是一次性保持现有信号接口。
3. 非 Agent 部分的重构是否同步到 `public-local`；Agent 模块确认只留私有库。
4. 阶段 1 完成后是否立即冻结 Agent 新功能，还是允许新工具按新目录结构并行添加。

## 11. 实施进度

- 阶段 1（Agent 域拆分）：完成。`AgentTools.cpp` 仅保留 18 行注册聚合，读/写工具按域拆到 `AgentToolsRead.cpp` 与 `AgentTools{Transform,Structure,Selection,Appearance,Resource,Turn}.cpp`；`AgentBridge` 拆为身份/序列化/轮次三个实现文件。
- 阶段 2（Workspace 与文档生命周期）：完成。`WorkspaceController` 接管文档集合，`DocumentViewState` 承载选择/相机/参考线/锁定，`MainWindow` 拆为节点/资源/工程/导出四个部分类实现。
- 阶段 3（编辑规则单一来源）：完成。
  - 已完成：新增 `DocumentEditController`，面板与画布的全部写操作（属性、变换、外观、动画、撤销合并组）统一经此转发；`InspectorPanel` / `TimelinePanel` / `HierarchyPanel` / `SceneViewport` 不再直接调用 `session().set*/remove*`。
  - 已完成（规则单一来源）：`core/scene/NodePropertySchema` 统一 ctype 能力、资源槽位与 `set_node_props` 白名单；Inspector 的尺寸/Scale9 判断、Agent 的 ctype/槽位/属性校验都改为查询 schema。
  - 已完成（文本规则单一来源）：文本属性名（`LabelText`、`FontSize`、描边/阴影等）、字号与描边取值范围、水平/垂直对齐的 token→CSD 编码表统一放在 `NodePropertySchema` 的 `text` 命名空间；Inspector 文本分区与 Agent `set_node_text` 共用同一份定义。
  - 已完成（Service 层）：`NodeEditService` 负责节点属性/变换/外观/资源写入（strict 模式校验槽位），`AnimationEditService` 负责动画写入；`DocumentEditController` 变为两个服务的组合入口，公开 API 不变。
  - 已完成（可读性拆分）：`InspectorPanel` 3280 → 385 行，按属性分区拆到 `InspectorPanelSections.cpp`，控件专属特性再按 ctype 拆到 `InspectorPanelWidgetSections.cpp`；`TimelinePanel` 1812 → 621 行，按播放/关键帧/片段拆成三个部分类实现；`ResourceTreeModel` 从 `ResourcePanel.cpp` 抽到独立头文件；`ResourcePanel` 2124 → 837 行，搜索/索引、悬停预览、文件操作分别拆到 `ResourcePanelSearch/Preview/Files.cpp`，共享小工具放进 `ResourcePanelSupport.h`。
  - 已完成（测试）：新增 `test_node_property_schema`（表驱动覆盖能力/槽位/白名单/文本规则）与 `test_node_edit_service`（strict 槽位、属性写入、控制器转发）；全量 26 个测试通过。
  - 已完成（依赖护栏）：`MainWindow` 的节点结构/资源/属性写入也改经 `NodeEditService`；`scripts/check_architecture.py` 检查 core 无 Qt、views 无 session 直写、transport 无领域类型、Agent 工具无 session 直写，并作为 ctest 运行。
- 阶段 4（视图层拆分）：完成。
  - 已完成：`InspectorPanel`、`TimelinePanel`、`ResourcePanel` 已按职责拆分；`ResourcePanel` 的搜索/索引、悬停预览、文件操作已独立成文件；`TimelineTrackView` 按布局/绘制/输入拆成三个实现文件；`--smoke-*` 命令行入口与自动化动作迁到 `app/SmokeRunner`，`MainWindow` 不再暴露 smoke helper。
  - 已完成（core 内部拆分）：`SceneModel.cpp` 3149 → 1847 行，动画编辑与求值逻辑移到 `SceneModelAnimation.cpp`，共享的 XML 定位/解析小工具放进 `SceneModelInternal.h`。

当前主要文件规模（阶段 1–3 完成后）：

| 文件 | 行数 | 说明 |
| --- | ---: | --- |
| `src/app/MainWindow.cpp` + 4 个部分类实现 | 1409 + 2048 | 窗口壳；业务拆到节点/资源/工程/导出实现 |
| `src/app/main.cpp` + `SmokeRunner.cpp` | 104 + 364 | 启动装配 / `--smoke-*` 自动化 |
| `src/app/panels/ResourcePanel*.cpp` | 837 + 317 + 353 + 149 | 骨架 / 搜索与索引 / 悬停预览 / 文件操作 |
| `src/app/panels/InspectorPanel*.cpp` | 385 + 1245 + 1585 | 分发骨架 + 属性分区 + 控件专属分区 |
| `src/app/panels/TimelinePanel*.cpp` | 621 + 273 + 832 + 171 | 骨架 / 播放 / 关键帧 / 片段 |
| `src/app/panels/TimelineTrackView*.cpp` | 505 + 263 + 384 | 布局与选择 / 绘制 / 输入 |
| `src/core/scene/SceneModel*.cpp` | 1847 + 1297 | 文档/节点编辑 / 动画编辑与求值 |
| `src/app/agent/AgentTools*.cpp` | 18（聚合）+ 各域 286–985 | 按工具域拆分 |
| `src/app/viewport/SceneViewport*.cpp` | 137（骨架）+ 434/1048/974/196 | 相机 / 渲染 / 交互 / 对齐 |
| `src/app/controllers/DocumentEditController.cpp` | 216 | 两个编辑服务的组合入口 |
| `src/app/services/NodeEditService.cpp` | 139 | 节点属性/变换/外观/资源写入 |
| `src/app/services/AnimationEditService.cpp` | 118 | 动画写入 |
| `src/core/scene/NodePropertySchema.cpp` | 200 | ctype 能力、槽位、属性白名单 |
