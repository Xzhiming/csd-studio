# CSD Studio Agent 功能设计文档

> 版本：v0.3.1（第三轮评审修订）
> 日期：2026-12-05
> 状态：待评审
> 修订：v0.2 补充 Turn 关联（每轮 token）、Agent 工具隔离、undo stepId、导出语义、隐私与提示词注入、线程模型与安全测试项。v0.3 修正撤销语义（仅栈顶区间）、merge 边界、会话/路径/ctype/设备 ID 与跨平台细节。
> 关联文档：`docs/research-and-plan.md`
> 参考项目：[Renshuxian-ai/Cocos-ai-copilot](https://github.com/Renshuxian-ai/Cocos-ai-copilot)（MIT，本文只借鉴架构与工作流，不复制代码）

---

## 1. 背景与目标

### 1.1 背景

CSD Studio 目前已经具备较完整的可视化编辑能力：`.csd` / `.csi` 的字节级无损编辑、场景树、属性面板、时间轴、图集工具、Spine 预览、适配预览与进程内 `csd2csb` 导出。现有 AI 能力主要停留在编辑器外部：`cocos-ui-rebuild` 等 Skill 通过生成/修改 `.csd` 文件来完成初版 UI 重建，编辑器本身没有面向 Agent 的稳定接口。

这种方式的问题：

- Agent 看不到编辑器当前的文档、选中节点、视口和撤销状态，必须反复读文件、猜上下文。
- Agent 通过整文件写入或脚本修改 XML，容易破坏未编辑的字节、属性顺序和格式。
- 没有统一的“本轮改了什么、能不能撤销、有没有验证”的闭环。
- 每个 Skill 各自实现读写逻辑，工具能力无法复用，也难以做权限控制。

参考项目 Cocos AI Copilot 给出的答案是：**编辑器提供语义化工具，Agent 通过 MCP 调用工具，宿主负责上下文注入、权限、变更记录与 Review/Undo，Skill 负责工作流约束**。这套思路可以直接迁移到 CSD Studio。

### 1.2 目标

1. **让 Agent 能安全地操作当前打开的 CSD 文档**：读取层级、选中节点、属性、时间轴、图集与预览状态；执行可撤销的语义化编辑。
2. **保持 CSD Studio 的核心红线**：字节级无损、未编辑内容不重排、不丢属性、所有写入可撤销。
3. **提供可检查的执行过程**：每次工具调用都有结构化结果、效果标注和错误码；每轮对话有 Review，可定位到节点/属性，并可条件化撤销。
4. **与模型/Agent 运行时解耦**：通过 MCP 暴露能力，优先接入外部 Agent CLI，后续可切换 Agent SDK 或内置模型 API。
5. **用 Skill 承载领域知识**：把 Cocos Studio 3.10 的布局、图集、动画、导出规则写成版本化 Skill，而不是塞进 system prompt。

### 1.3 非目标

- 不做任意 JavaScript / Shell 执行。Agent 只能调用显式注册的工具。
- 不替代人工 Review、版本控制和发布验收。
- 不在第一期做完整的 IDE 式聊天工作台（多 Agent、代码补全、终端等）。
- 不让 Agent 直接编辑 `.csd` 原始 XML；所有写入必须经过 `CsdEditorSession` 的语义 API。
- 不承诺自动修复所有资源/导出问题；无法确认时明确报告，而不是静默覆盖。

---

## 2. 现状与约束

### 2.1 可复用的核心能力

| 能力 | 位置 | 对 Agent 的价值 |
| --- | --- | --- |
| 字节级无损编辑 | `src/core/xml/XmlDocument.*`、`src/core/scene/SceneModel.*` | 每次修改只替换目标字节，天然适合精确 Review/Undo |
| 撤销栈 | `src/core/command/UndoStack.*` | 已有 forward/inverse patch，可直接做 Turn 级撤销与前置条件检查 |
| 场景模型 | `SceneNode`、`CsdEditorSession` | 节点属性、层级、时间轴、资源绑定都有结构化表示 |
| 结构编辑 | `addNode` / `removeNode` / `renameNode` / `duplicateNode` / `moveNode` / `pasteNodesXml` | 无需 Agent 自己拼接 XML |
| 动画编辑 | `setAnimationKeyFrame*`、`setAnimationEventFrames` | 时间轴可被语义化工具驱动 |
| 资源与图集 | `WorkspacePaths`、`AssetCache`、`Atlas*` | 路径解析、图集识别、`MarkedSubImage` 检测 |
| 校验与导出 | `CsdLinter`、`CsdSerializer`、`CsdJsonSerializer` | Agent 可以在写入后做静态检查与 CSB 导出验证 |
| 适配预览 | `SceneViewport`、`previewDevice` | 可提供“布局后的节点 bounds”和截图证据 |
| 现有 Skill | `cocos-ui-rebuild`、`cocos-editor-diagnostics` | 可整理为应用内置 Skill，减少重复建设 |

### 2.2 关键约束

- **原生 C++17 + Qt 6**：Agent 相关模块必须走 Qt 网络/事件循环，不引入 Node/Python 运行时到主进程。
- **单进程编辑器**：HTTP MCP Server 直接运行在 GUI 进程内，随应用启动/退出。
- **字节级写入**：工具层只能调用 `CsdEditorSession` 的语义方法；禁止提供“写入任意 XML 片段”的工具。
- **macOS 发布形态**：如果未来启用 App Sandbox / Hardened Runtime，本地回环监听和子进程启动需要对应 entitlement；设计上保留 stdio shim 作为备选。
- **多文档**：同一时刻可能打开多个 `.csd`，每个文档有独立 `CsdEditorSession`、撤销栈和选择状态。
- **节点身份会漂移**：场景路径在插入/删除/移动后变化，工具必须使用稳定身份（`Tag` / `ActionTag`）或显式 revision 校验。

---

## 3. 参考项目分析

### 3.1 它的架构

参考项目是一个 Cocos Creator 扩展。仓库本身主要包含文档与安装包，本文的架构判断来自安装包内可读的 JS 源码。

```
Creator 扩展宿主
  ├─ AI Copilot 面板（聊天、Artifact、Activity、Review、设置）
  ├─ Codex app-server（Agent 运行时，可换）
  ├─ 内置 Cocos Runtime（127.0.0.1 HTTP MCP Server）
  │    └─ 场景/节点/组件/资源/Preview/截图/日志 语义工具
  ├─ Local Tools（图片编辑等进程内能力，复用同一代理）
  └─ Built-in Skills（SKILL.md + manifest.json 哈希校验）
```

### 3.2 值得借鉴的设计

1. **MCP 作为工具协议**：Agent 运行时与编辑器能力解耦。Codex 只是默认实现，任何支持 MCP 的客户端都能接入。
2. **工具效果元数据**：每个工具声明 `effects`、`targetType`、`destructive`、`idempotent`。同一份元数据同时驱动权限、UI 分组、Review 归类和撤销策略。
3. **工具档位**：`core` / `full` / 自定义 allow/deny 列表，避免把全部能力暴露给模型。
4. **Turn 级变更集**：一次用户请求内的所有改动汇总为一个 Review 单元；撤销前检查身份、哈希和前置条件，冲突时明确报告。
5. **Skill 是一等公民**：`SKILL.md` 包含任务分类、工具白名单、操作顺序、完成证据、重试上限，而不是一段泛泛的提示词。
6. **宿主注入实时上下文**：当前场景、层级、选中对象作为新鲜上下文随请求带入，减少无效查询。
7. **显式的任务边界**：只读 / 编辑 / 运行时验证 / UI 输入分级授权；工具可用不代表当前任务被授权使用。
8. **安全工程**：项目根路径约束（含符号链接）、原子写、密钥独立存储、日志脱敏、本机回环绕过系统代理。
9. **结果封装**：`{ok, tool, callId, timestamp, summary, data}` 的统一 envelope，文本 + 结构化内容双通道，截图以图片内容返回。

### 3.3 不照搬的部分

- Codex app-server 及其运行时发现/升级机制：依赖重，且与本项目无关。
- Creator 的 AssetDB、Preview、Component、Extension Host API：CSD Studio 没有对应概念。
- 任意 JavaScript 执行工具：本项目不提供，避免把编辑器变成通用代码执行环境。
- 上万行的面板实现：只借鉴交互模型（工具卡片、Turn 状态、Review、Artifact），不移植代码。
- 全项目文件基线扫描：CSD 项目规模不同，按文档级快照 + 显式文件写入记录即可。

---

## 4. 总体架构

### 4.1 组件图

```
┌──────────────────────────────────────────────────────────────────┐
│ CSD Studio 主进程（Qt 6 / C++17）                                 │
│                                                                  │
│  ┌────────────────┐    ┌──────────────────────────────────────┐  │
│  │  Agent 面板     │───▶│ AgentLauncher                        │  │
│  │  Chat/Activity  │    │  - 发现/启动外部 Agent CLI            │  │
│  │  Review/Undo    │    │  - 生成 MCP 配置与鉴权 token          │  │
│  └───────┬────────┘    │  - 流式事件映射                       │  │
│          │             └───────────────┬──────────────────────┘  │
│          │                             │ stdio / JSON events      │
│          │                             ▼                          │
│          │             ┌──────────────────────────────┐           │
│          │             │ 外部 Agent（Claude Code 等）  │           │
│          │             └──────────────┬───────────────┘           │
│          │                            │ MCP over HTTP (loopback)   │
│          ▼                            ▼                            │
│  ┌─────────────────────────────────────────────────────────────┐  │
│  │ AgentBridge                                                 │  │
│  │  - HTTP MCP Server（127.0.0.1 + Bearer token）               │  │
│  │  - ToolRegistry / ToolSchemas / ToolEffects                 │  │
│  │  - TurnManager（turn 边界、撤销快照、ChangeSet）             │  │
│  │  - LiveContext 构建与上下文预算                              │  │
│  │  - 权限档位、确认请求、审计日志                              │  │
│  └──────────────────────────────┬──────────────────────────────┘  │
│                                 │                                  │
│  ┌──────────────────────────────▼──────────────────────────────┐  │
│  │ 编辑器核心                                                   │  │
│  │ CsdEditorSession / UndoStack / EditorDocument / MainWindow   │  │
│  │ AssetCache / Atlas / CsdLinter / CsdSerializer / Viewport    │  │
│  └─────────────────────────────────────────────────────────────┘  │
└──────────────────────────────────────────────────────────────────┘
```

### 4.2 请求链路

```
用户输入
  → Agent 面板构建 LiveContext（当前文档/选中/层级摘要/撤销状态/预览状态）
  → AgentLauncher 启动一轮 Agent 进程（P1）或 SDK turn（P3）
  → Agent 调用 MCP 工具
  → AgentBridge 校验 token / 权限 / 参数 / revision
  → ToolHandler 调用 CsdEditorSession 语义 API
  → UndoStack 记录 forward/inverse patch，TurnManager 记录 ChangeSet
  → 工具返回结构化结果（+ 截图）
  → Agent 继续推理或结束
  → TurnManager 收束本轮，Review 面板可查看 / 撤销
```

### 4.3 关键设计决策

| 编号 | 决策 | 理由 |
| --- | --- | --- |
| D1 | Agent 运行时外置，通过 MCP 接入 | 避免在 C++ 主进程实现模型协议；可换 CLI/SDK/API |
| D2 | MCP 使用本机 HTTP + Bearer token | 与主流 Agent 客户端兼容；进程边界清晰；无需打包 Node/Python |
| D3 | 一次用户消息 = 一个 Turn | 与 Review/Undo/取消/审计的自然边界一致 |
| D4 | 所有写入走 `CsdEditorSession` 语义 API | 保持字节级无损与属性联动规则 |
| D5 | 工具返回统一 envelope + 结构化内容 | 便于模型理解、UI 展示、测试断言 |
| D6 | 节点身份优先 `Tag` / `ActionTag`，路径只作辅助 | 结构变化后路径会漂移 |
| D7 | 写入采用乐观并发：`expectedRevision` 不匹配即拒绝 | 支持用户与 Agent 并行编辑，冲突显式化 |
| D8 | Review/Undo 以“一轮”为单位，也允许查看单步 | 符合用户心智；底层仍保留细粒度撤销 |
| D9 | Skill 随应用发布、带哈希清单，运行时按需注入 | 领域知识可版本化、可审计 |
| D10 | 不提供任意脚本/Shell 执行 | 降低安全面；导出走进程内 `csd2csb` |
| D11 | **每个 Turn 一个专用 MCP token**（本轮内可多次使用，`endTurn` 后作废），token 绑定 `{sessionId, turnId, profile}` | 服务端能准确把工具调用归入对应 Turn；支持多会话并存 |
| D12 | Agent 子进程只允许使用 CSD MCP 工具，禁用自带 Shell/文件/网络工具 | 防止 Agent 绕过路径约束与权限档位 |
| D13 | Agent 能力默认关闭，由设置项显式开启 | 未启用时不监听端口、不暴露面板，便于回滚 |
| D14 | 项目内容（节点名/文本/UserData）视为不可信数据 | 防止提示词注入扩大权限或诱导越权写入 |

---

## 5. 领域模型

### 5.1 文档与节点身份

```text
DocumentRef {
  docId: string            // 打开标签页时生成，仅本次运行有效
  filePath: string         // 内部为绝对路径；对 Agent 输出时转为相对 csdRoot 的路径，减少泄露本机目录结构
  revision: uint64         // 内容版本号；任何内容变更（含用户手工编辑）+1，保存不改变
  diskHash: string         // 最近一次加载/保存时的文件 SHA-256（小写 hex），用于检测外部修改
}
```

> 说明：`docId` 是运行时标识，重新打开文件会变化；跨会话标识使用 `filePath`。`revision` 由 `CsdEditorSession` 统一维护（用户编辑、Agent 写入、撤销/重做都 +1），而不是只统计 Agent 写入，否则无法检测用户与 Agent 的并发修改。

```text
NodeRef {
  docId: string
  nodeId: string           // 对外 ID，见下
  scenePath: [int]         // 当前树路径，仅辅助
  tag: int?                // CSD 的 Tag
  actionTag: int?          // CSD 的 ActionTag（时间轴键）
  name: string
  ctype: string
  stable: bool             // false 表示退回 path 形式，结构编辑后可能失效
}
```

`nodeId` 生成策略：

1. `Tag` 非 0 且在当前文档内唯一：`tag:<tag>`。
2. 否则 `ActionTag` 非 0 且唯一：`action:<actionTag>`。
3. 都不满足：`path:<a/b/c>`（纯索引路径），并在响应中标记 `stable: false`，说明结构编辑后可能失效；`ctype` / `name` 单独返回用于校验，不拼进 ID（名称可能包含 `|` 等分隔符）。

工具在解析 `nodeId` 时：

- 身份索引在每次内容变更（`revision` 变化）后重建，Tag/ActionTag 重复时标记为不唯一并退回 path；
- 先按 `Tag` / `ActionTag` 在当前树中查找；
- 若找不到或身份不唯一，返回 `STALE_NODE`，并附上 `hint: 重新调用 get_hierarchy`；
- 结构编辑成功后，返回受影响节点的 `nodeId` 映射，避免模型继续使用旧路径；
- 根节点使用固定 ID `root`（不以空路径表示）。

### 5.2 Turn

```text
Turn {
  turnId: uuid
  sessionId: string
  userMessageId: string
  startedAt: ISO8601
  endedAt: ISO8601?
  state: running | completed | failed | cancelled
  documents: [DocumentSnapshot]   // begin 时记录：docId、filePath、revision、contentHash、undoStackId、undoCursor、snapshotText
  changeSet: TurnChangeSet?
}
```

### 5.3 ChangeSet

```text
TurnChangeSet {
  turnId: string
  documents: [DocumentChange]
  fileWrites: [FileWrite]
  exports: [ExportArtifact]
  undo: { available: bool, blockedReason?: string }
}

DocumentChange {
  docId: string
  filePath: string
  revisionBefore: uint64
  revisionAfter: uint64
  nodes: [NodeChange]
}

NodeChange {
  node: NodeRef
  action: add | delete | modify | move   // move 额外记录 parent/index 前后值
  toolCallId: string
  changes: [{ attr: string, before: string?, after: string? }]
  undoStepIds: [string]      // UndoStack 中稳定的 stepId，不使用会漂移的数组下标
}

FileWrite {
  path: string                // 仅限 csdRoot / csbRoot / 用户指定导出目录
  kind: scene | atlas | export | asset
  sha256Before: string?
  sha256After: string?
}

ExportArtifact {
  path: string
  format: csb | json
  bytes: int
  sha256: string
}
```

Review 面板以 `DocumentChange.nodes` 为主视图，以 `FileWrite` / `ExportArtifact` 为附件信息。撤销以 `undoStepIds` 为依据：每个 `UndoStep` 生成稳定 `stepId`，Turn 记录的是 ID 而非数组下标；撤销时按 ID 在当前栈中定位，要求这些 step 位于撤销栈顶且连续（`end == cursor`），否则返回 `CONFLICT`（例如用户已手动撤销了其中一步，或在本轮之后又做了编辑）。

> `DocumentSnapshot.snapshotText` 只保存在内存中，用于“强制回滚到轮前快照”，不写入会话文件。

### 5.4 工具效果（Effects）

```cpp
enum class ToolEffect {
    ProjectRead,
    DocumentRead,
    EditorSelectionRead,
    EditorSelectionWrite,
    DocumentOpen,
    DocumentSave,
    SceneWrite,
    NodeCreate,
    NodeDelete,
    NodePropertyWrite,
    ResourceWrite,
    AtlasWrite,
    AnimationWrite,
    ExportWrite,
    PreviewConfigure,
    TimelineControl,
    ViewCapture,
    UndoRedo,
    UiOpen,
};
```

> `ToolEffect` 在 C++ 中使用 CamelCase；序列化到 MCP `_meta` 时使用 SCREAMING_SNAKE_CASE（如 `DOCUMENT_READ`、`NODE_PROPERTY_WRITE`）。

每个工具声明：

```cpp
struct ToolMeta {
    std::string name;
    std::string title;
    std::string description;
    std::vector<ToolEffect> effects;
    std::string targetType;      // project | document | node | asset | preview
    bool destructive = false;
    bool idempotent = false;
    bool requiresConfirmation = false;
    std::string minProfile;      // 最低档位：read | edit | export | full
};
```

用途：

- 权限档位判断。
- 工具卡片显示“读取 / 编辑 / 导出 / 预览”徽标。
- Review 归类。
- 撤销可用性判断（例如纯读工具不计入 ChangeSet）。
- 审计日志。

> MCP 协议里的 `annotations` 只使用标准字段（`readOnlyHint` / `destructiveHint` / `idempotentHint` / `openWorldHint`）。CSD 自定义的 `effects`、`targetType`、`requiresConfirmation` 放在 `_meta` 下（例如 `"com.csdstudio/effects"`），避免与标准字段冲突。

### 5.5 Session

```text
Session {
  sessionId: uuid
  projectRoot: string
  createdAt: ISO8601
  turns: [Turn]              // 只保存摘要与 ChangeSet，不保存完整模型上下文
  messages: [Message]        // 用户/Agent 文本、工具卡片、附件引用
}
```

- 会话与 `projectRoot` 绑定；切换工程时新建会话，避免跨项目引用。
- 存储位置：`QStandardPaths::AppDataLocation/agent/sessions/<sessionId>/`（macOS 为 `~/Library/Application Support/CSDStudio`，Windows 为 `%APPDATA%/CSDStudio`）；`session.json` 存元数据与消息索引，`events.jsonl` 存工具审计。
- 不持久化完整 XML 或截图二进制；Artifact 单独存文件并记录哈希。
- 清理入口：删除单个会话或全部会话数据。历史会话窗口的「清空本工程会话」会先统计
  可清理会话的数量与占用空间再二次确认，当前打开、恢复来源与回放中的会话始终保留。

---

## 6. MCP 接口设计

### 6.1 传输与安全

- 监听：`127.0.0.1`，端口 `0`（系统分配），仅本机。
- 鉴权：**每个 Turn 一个专用 token**（32 字节随机，本轮内可重复使用，`endTurn` 后作废），绑定 `{sessionId, turnId, profile}`；所有请求要求 `Authorization: Bearer <token>`，使用常量时间比较。
- Turn 关联：`AgentLauncher.beginTurn()` 后生成该轮 token，Agent 进程用该 token 连接；服务端据此把每次 `tools/call` 归入对应 Turn，`endTurn()` 后 token 失效。这样多会话/多文档并存时也不会把工具调用记到错误的轮次。
- MCP 会话：`initialize` 时创建 `Mcp-Session-Id` 并绑定到该 Turn；后续请求若携带未知或已失效的 session ID，按 Streamable HTTP 规范返回 `404`，并提示重新 `initialize`。客户端可用 `DELETE /mcp` + `Mcp-Session-Id` 终止会话；token 保留，同一进程可再次 `initialize`。
- 配置传递：token 写入应用临时目录下的配置文件（POSIX 权限 `0600`；Windows 依赖用户目录 ACL），通过 `--mcp-config` 传给 Agent；**不要把 token 放进命令行参数**（`ps` 可见）。
- 生命周期：随主进程启动/退出；退出时删除临时配置和所有未使用 token。
- 请求校验：仅接受 `Host` 为 `127.0.0.1:<port>` / `localhost:<port>`、无 `Origin` 或 `Origin` 为本机 `http://127.0.0.1:<port>` / `http://localhost:<port>` 的请求；拒绝 `Origin: null`、其他站点与 DNS rebinding。
- 限制：
  - 请求体上限 4 MiB。
  - 请求必须携带 `Accept: application/json, text/event-stream`；`Content-Type` 仅接受 `application/json`。
  - 单请求超时 30 秒；截图/导出/全工程 lint 等长操作单独放宽，见 13.3。
  - 需要用户确认的工具调用不受 30 秒限制，使用独立的确认超时（默认 120 秒），见 10.2。
  - 并发：同一文档的写操作串行；全局最多 1 个写入工具在执行。
  - 仅接受 `application/json` / `text/event-stream`。
- 代理规避：启动 Agent 子进程时设置 `NO_PROXY=127.0.0.1,localhost,::1`（同时设置小写 `no_proxy`），避免系统代理把回环请求转发出去。

### 6.2 MCP 方法

首期实现：

- `initialize` → `serverInfo`、`capabilities.tools`、协议版本协商；`instructions` 写入使用规则摘要（只读/编辑边界、先读后写、写操作串行），不放 Skill 全文。
- `notifications/initialized`
- `tools/list` → 工具名、描述、JSON Schema、标准 `annotations` + `_meta` 效果元数据、可选 `outputSchema`（声明 `structuredContent` 形状，老客户端可忽略）
- `tools/call` → 执行工具
- `notifications/cancelled` → 客户端取消进行中的调用；服务端设置取消标志并尽快返回 `CANCELLED`
- `ping`
- `resources/list` / `resources/read` → 已通过 manifest 校验的 Skill 作为只读资源暴露，URI 为 `csdstudio://skills/<name>`，返回 `text/markdown`。
- `prompts/list` / `prompts/get` → 同一批 Skill 作为 MCP Prompt；可选 `task` 参数追加到 Skill 正文之后。

协议版本：至少兼容 `2025-06-18`、`2025-03-26`、`2024-11-05`；以当前客户端实际支持为准，服务端做版本协商。请求头带 `MCP-Protocol-Version`，响应回显协商版本；若客户端提供 `Mcp-Session-Id`，服务端校验其与当前 Turn 的绑定。

传输：普通 JSON 响应；未实现 SSE，`GET /mcp` 返回 `405` 并声明 `Allow: POST, DELETE`（仅工具型服务端不依赖 SSE）。工具执行失败返回 `isError: true` + `structuredContent.error`；鉴权/协议错误使用 HTTP `401`/`400` + JSON-RPC error，两者不要混用。

### 6.3 请求与响应

MCP 使用 JSON-RPC 2.0。工具结果采用两层结构：

```json
{
  "content": [
    { "type": "text", "text": "已修改 3 个属性：Position、Size、Visible" }
  ],
  "structuredContent": {
    "ok": true,
    "tool": "set_node_transform",
    "callId": "call_01J...",
    "turnId": "turn_01J...",
    "timestamp": "2026-12-05T08:30:00Z",
    "summary": "已修改 3 个属性",
    "data": {
      "nodeId": "tag:1001",
      "revision": 42,
      "changes": [
        { "attr": "Position", "before": "0,0", "after": "120,60" }
      ]
    },
    "warnings": []
  },
  "isError": false
}
```

图片类结果：

```json
{
  "content": [
    { "type": "image", "data": "<base64 png>", "mimeType": "image/png" },
    { "type": "text", "text": "已截取当前画布（1280x720，隐藏选中框）" }
  ]
}
```

> 老版本客户端可能忽略 `structuredContent`，所以 `content` 里的文本必须自解释，不能只依赖结构化字段。

### 6.4 错误模型

统一错误码：

| 错误码 | 含义 | 建议动作 |
| --- | --- | --- |
| `INVALID_ARGS` | 参数类型/范围错误 | 修正参数后重试一次 |
| `NOT_FOUND` | 文档/节点/资源不存在 | 重新读取层级或资源 |
| `STALE_NODE` | 节点 ID 已失效 | 重新 `get_hierarchy` |
| `STALE_REVISION` | 文档在调用前被修改 | 重新读取节点后重试 |
| `EXTERNAL_CHANGE` | 磁盘文件被外部修改，内存与磁盘不一致 | 提示用户重新加载/另存，不静默覆盖 |
| `PERMISSION_DENIED` | 当前档位不允许该效果 | 请求用户切换档位 |
| `NEEDS_CONFIRMATION` | 需要用户在面板确认（等待超时或未决） | 询问用户，不自动重试 |
| `CONFLICT` | 撤销/写入前置条件不满足 | 展示冲突，人工处理 |
| `DOCUMENT_DIRTY` | 文档有未保存修改，当前操作要求 clean | 先保存或明确 `saveFirst=true` |
| `CANCELLED` | 用户或系统取消了 turn/tool | 停止重试；已完成的改动可撤销 |
| `OUT_OF_SCOPE` | 路径不在项目/导出范围内 | 使用允许的路径 |
| `UNSUPPORTED` | 当前 CSD 结构不支持该操作 | 报告限制，不猜测替代 |
| `BUSY` | 同一文档有写入正在执行 | 等待或取消 |
| `EDITOR_BLOCKED_BY_MODAL` | 编辑器正被模态弹窗阻塞 | 请用户关闭弹窗后重试 |
| `INTERNAL` | 未预期错误 | 记录日志，停止重试 |

工具结果同时包含 `errorDetails`：

```json
{
  "code": "STALE_REVISION",
  "message": "文档在本次调用前已被修改。",
  "details": { "expected": 41, "actual": 42 },
  "hint": "重新读取节点后重试。"
}
```

### 6.5 工具清单（首批）

> 范围说明：下表是目标工具集，按阶段逐步启用。P0/P1 覆盖 `.csd` 文档的读写；`.csi` 与图集在 P1 仅只读（`get_resources` / `get_atlas_frames`），后续补了 `pack_atlas` 合图（写 `.csi` 与 res 输出，见续二十三），不做 `.csi` 的逐字段编辑。Spine/Particle 节点的序列化属性可以读写，但其内部动画/粒子数据只读。P2 已补齐 `get_layout_bounds`、`duplicate_nodes` 目标位置、`align_nodes`/`distribute_nodes` 的 `relativeTo`、`set_layout` 的 `percent`/`edge`/`stretch`，以及时间轴写入/预览、导出、Skill、Activity、分页、九宫格与可见性工具；下表全部工具均已注册。

#### 只读

| 工具 | 作用 | 主要参数 |
| --- | --- | --- |
| `get_project_info` | 工程根目录、csdRoot、csbRoot、导出格式、设计分辨率 | 无 |
| `get_editor_state` | 当前文档、活动标签、选中、dirty、undo/redo、预览设备 | 无 |
| `get_documents` | 已打开文档列表及 revision | 无 |
| `get_hierarchy` | 节点树；支持深度、根节点、过滤、同级分页 | `docId`, `rootNodeId?`, `depth?`, `offset?`, `limit?`, `includeHidden?` |
| `get_node` | 单节点完整属性、资源、时间轴摘要 | `nodeId`, `includeAttrs?` |
| `get_nodes` | 批量读取，减少往返 | `nodeIds[]` |
| `get_selection` | 当前选择（文档 + 节点） | 无 |
| `find_nodes` | 按名称/Tag/ctype/属性查找 | `docId`, `query`, `ctype?`, `tag?`, `limit?` |
| `get_resources` | 枚举图片/字体/CSD/图集资源 | `kind?`, `dir?`, `query?`, `limit?` |
| `read_asset_image` | 读取工程内图片，或本轮暂存的设计图附件（PNG/JPEG，按 `maxEdge` 缩放） | `path`, `maxEdge?` |
| `get_atlas_frames` | 读取 `.plist` 图集帧信息 | `plistPath` |
| `suggest_atlas_groups` | 分析散图，按目录 + 文件名前缀建议 `.csi` 图集分组、边长与 `pack_atlas` 参数 | `dir?`, `query?`, `maxImages?`, `maxGroups?`, `minImages?`, `padding?`, `maxSide?`, `exportType?`, `allowRotation?`, `allowTrim?`, `includePacked?` |
| `get_timeline` | 动画片段、轨道、关键帧；省略 `nodeId` 时返回全文档动画概览 | `docId`, `nodeId`（可选） |
| `get_lint_issues` | 当前文档静态检查结果（缓存） | `docId` |
| `run_lint` | 重新执行静态检查并刷新缓存 | `docId` |
| `get_layout_bounds` | 适配预览后的节点最终 bounds | `docId`, `deviceId`, `nodeIds?` |
| `capture_viewport` | 截取画布（可隐藏选中框/网格） | `docId`, `includeOverlay?`, `deviceId?` |
| `compare_viewport_to_image` | 截取画布并与工程内设计图对比，返回差异比例、主要差异区域与合成图 | `path`, `mode?`（diff/overlay/sideBySide）, `threshold?`, `maxRegions?`, `maxEdge?` |
| `get_preview_state` | 当前预览设备、缩放、时间轴帧 | 无 |
| `list_skills` / `read_skill` | Skill 索引与正文 | `name?` |

#### 编辑与副作用

> 下表中场景/动画写入均可撤销；打开文档、保存、切换选择、切换预览设备、时间轴播放/跳帧、导出属于副作用，不计入节点变更，也不能用“撤销本轮”回退。

| 工具 | 作用 | 主要参数 |
| --- | --- | --- |
| `open_document` | 打开/切换文档 | `filePath` |
| `create_document` | 按编辑器模板新建 `.csd`（scene/layer/node）并默认打开；不覆盖已有文件 | `filePath`, `kind?`, `open?` |
| `save_document` | 保存文档；保存前校验 `diskHash`，磁盘已被外部修改则拒绝 | `docId`, `expectedRevision` |
| `create_node` | 新建节点 | `parentNodeId`, `ctype`, `name?`, `position?`, `size?`, `props?` |
| `delete_nodes` | 删除节点（destructive；禁止删除场景根） | `nodeIds[]` |
| `duplicate_nodes` | 复制节点 | `nodeIds[]`, `parentNodeId?`, `index?` |
| `move_nodes` | 移动/改父级；禁止移入任一被移动节点的后代 | `nodeIds[]`, `parentNodeId`, `index?` |
| `set_node_transform` | 位置/尺寸/锚点/缩放/旋转/翻转 | `nodeId`, `position?`, `size?`, `anchor?`, `scale?`, `rotationSkew?`, `flip?` |
| `rename_node` | 重命名节点（写 `Name` 属性；场景根也允许） | `nodeId`, `name`, `expectedRevision` |
| `set_node_props` | 按 ctype 白名单写入属性；未知属性返回 `UNSUPPORTED` | `nodeId`, `props{}` |
| `set_node_visible` / `set_node_alpha` / `set_node_color` | 常用状态 | `nodeId`, `value` |
| `set_node_resource` | 绑定图片/字体/子 CSD；`slot` 使用 CSD 子标签名 | `nodeId`, `slot`, `path`, `plist?`, `frame?` |
| `set_node_text` | 文本内容/字号/对齐/描边/阴影 | `nodeId`, `text?`, `fontSize?`, `align?`, `outline?`, `shadow?` |
| `set_layout` | 边距/百分比/贴边/拉伸 | `nodeId`, `margins?`, `percent?`, `edge?`, `stretch?` |
| `set_scale9` | 九宫格边界；需小于图片尺寸 | `nodeId`, `left`, `right`, `top`, `bottom` |
| `pack_atlas` | 新建/更新 `.csi` 图集工程并生成 res png/plist（合图） | `csiPath`, `images?`, `width?`, `height?`, `side?`, `exportType?`, `padding?`, `allowRotation?`, `allowTrim?`, `overwrite?` |
| `set_timeline_keyframes` | 属性轨道关键帧；要求节点有唯一 ActionTag | `nodeId`, `property`, `keys[]` |
| `set_animation_clip` | 新建/重命名/删除片段、时长、速度 | `docId`, `action`, ... |
| `set_animation_events` | FrameEvent 轨道 | `nodeId`, `events[]` |
| `align_nodes` / `distribute_nodes` | 对齐/等距分布 | `nodeIds[]`, `mode`, `relativeTo`, `axis` |
| `select_nodes` | 修改编辑器选择（非撤销副作用） | `nodeIds[]` |
| `set_preview_device` | 切换适配预览设备（非撤销副作用） | `deviceId` |
| `set_timeline_frame` / `play_timeline` | 预览动画 | `frame`, `playing` |
| `undo_turn` | 仅在用户明确要求时撤销本会话某轮 Agent 改动；Turn 进行中不可用；调用时面板弹窗请用户确认 | `turnId` |
| `redo_turn` | 重新应用 `undo_turn` 刚撤销的改动，只恢复撤销游标之上仍属于该轮、且未被新改动覆盖的步骤；调用时面板弹窗请用户确认 | `turnId` |

#### 导出与校验

| 工具 | 作用 | 主要参数 |
| --- | --- | --- |
| `run_lint` | 重新运行 `CsdLinter` 并返回结构化问题 | `docId` |
| `export_document` | 按项目设置导出 CSB 或 JSON；默认先保存；按需生成图集；自定义 `outDir` 需 `full` 档位 | `docId`, `format?`, `saveFirst?`, `outDir?` |
| `verify_workspace_resources` | 扫描缺失/失效资源引用；支持限制范围 | `docIds?`, `dir?`, `limit?` |
| `find_resource_references` | 反查资源被哪些 `.csd`/`.csi` 节点引用；目录匹配其下所有文件 | `path`, `limit?` |

> `get_lint_issues` 只读取当前缓存的检查结果；`run_lint` 会重新执行检查并刷新缓存。两者都不要在未授权情况下修改文档。
>
> `save_document` 走编辑器同一条保存路径（`EditorDocument::save`），保存后刷新 Lint 缓存；文档 clean 时为 no-op，不递增 revision。`export_document` 必须明确内容来源：`saveFirst=true`（默认）先保存再序列化；`saveFirst=false` 仅允许在文档 clean 时导出，否则返回 `DOCUMENT_DIRTY`。`format` 缺省跟随工程导出格式；自定义 `outDir` 需要 Full 档位，且相对路径不能越出工程根目录。导出成功后会按需生成图集，并在自定义导出根下同步引用资源；这些附加步骤失败只记录日志，不把已写出的 CSD 导出标记为失败。Agent 保存前会比对 `diskHash`，磁盘已被外部修改则返回 `EXTERNAL_CHANGE`（用户手动保存不受影响，见进度备注）。
>
> `set_node_resource` 的 `slot` 使用 CSD 子标签名，例如 `FileData`、`ImageFileData`、`NormalFileData`、`PressedFileData`、`DisabledFileData`、`FontResource`、`LabelBMFontFile_CNB`、`LabelAtlasFileImage_CNB`、`NormalBackFileData`、`PressedBackFileData`、`DisableBackFileData`、`NodeNormalFileData`、`NodeDisableFileData`、`BackGroundData`、`ProgressBarData`、`BallNormalData`、`BallPressedData`、`BallDisabledData`。服务端按节点 ctype 校验 slot 是否合法；带 `plist` 时必须确认 `frame` 存在，散图/图集自动识别失败则返回 `NOT_FOUND`，不猜测。`path` 省略或空串表示清除槽位；使用 `plist`+`frame` 时不要同时传 `path`。新帧绑定写 `MarkedSubImage`（原有 `PlistSubImage` 节点保留旧类型），子 CSD 只允许绑定到 ProjectNode 的 `FileData`。
>
> `set_layout` 的 `margins` / `percent` / `edge` / `stretch` 均已开放（P2 补齐 percent / edge / stretch）：`percent` 分别写 `PositionPercentXEnabled` / `PositionPercentYEnabled` 与 `PrePosition`，`size` 写 `PercentWidth` / `PercentHeight` 与 `PreSize`；`edge` 写 `HorizontalEdge` / `VerticalEdge`；`stretch` 写 `StretchWidthEnable` / `StretchHeightEnable`。先校验参数再写入，失败回退本轮已应用的改动；不支持的组合返回 `UNSUPPORTED`，不要用直接改属性的方式绕开联动规则。
>
> 时间轴写入已开放：`set_timeline_keyframes` 按 `property` 的取值类型 upsert 关键帧（`{x,y}` / 数字 / 布尔 / `{r,g,b,a}`，可选 `tween` 与 `easing`），一次调用写成一个 undo step，`keys` 传空数组表示删除整条属性轨道；`move_timeline_keyframes` 按 `delta` 平移整条或 `frames` 指定的关键帧（`overwrite` 控制目标帧覆盖），`remove_timeline_keyframes` 删除 `frames` 指定的关键帧（删到空时整条轨道移除），同样一次 undo step；`get_timeline` 省略 `nodeId` 时按 ActionTag 聚合返回全文档动画概览（节点、轨道数、每轨关键帧数与首末帧）；`set_animation_events` 整体替换 FrameEvent 轨道（空数组表示删除）；`set_animation_clip` 处理片段的 create/rename/remove 以及文档级 `duration` / `speed`。节点没有 `ActionTag` 时由前两个工具分配唯一正值并返回 `assignedActionTag=true`，Review 记录该属性变化。支持的属性轨道为 Position / Scale / RotationSkew / AnchorPoint / Alpha / ZOrder / VisibleForFrame / CColor；重复写入相同值不产生修改。
>
> `open_document` 只允许打开项目内的 `.csd`（P1）；`create_document` 用与「文件 → 新建」
> 相同的模板写入 csdRoot 内（已存在则 `CONFLICT`，不覆盖），默认打开并返回 docId，供
> 设计图工作流在没有现成文档时从零搭建。`.csi` 通过资源/图集只读工具访问，
> 合图走 `pack_atlas`（`AtlasWrite` 效果，可编辑档位起），不开放 `.csi` 的逐字段编辑。`create_node` 只接受 P1 验证过的 ctype 白名单（使用完整 ctype 值：`SpriteObjectData` / `ImageViewObjectData` / `TextObjectData` / `ButtonObjectData` / `PanelObjectData` / `ScrollViewObjectData` / `ListViewObjectData` / `PageViewObjectData` / `LoadingBarObjectData` / `SliderObjectData` / `CheckBoxObjectData` / `TextFieldObjectData` / `SingleNodeObjectData`；不接受 `Text` 这类短名，避免与控件库键名混淆），未知 ctype 返回 `UNSUPPORTED`。
>
> `duplicate_nodes` 默认复制为源节点之后的下一个同级；传入 `parentNodeId` 时复制到该父节点下（`index` 指定插入位置，必须同时给 `parentNodeId`，且不能超过目标子节点数）。深拷贝整棵子树，Name/Tag/ActionTag 唯一化；禁止复制场景根，禁止目标落在源子树内，禁止同批包含祖先与后代；批量失败回退已应用的复制。
>
> `undo_turn` / `redo_turn` 只作用于本会话中由 Agent 创建的 Turn，且必须先通过 7.2 的前置条件校验；它们不是通用撤销，用户自己的编辑仍走编辑器 UI。面板的「重做本轮」与工具调用的是同一条路径：只有撤销游标之上的连续本轮步骤会被重做，撤销后一旦有新改动覆盖撤销栈就返回 `CONFLICT`。
>
> `set_node_props` 的白名单按 ctype 维护，属性范围参考 `docs/research-and-plan.md` 中的高频属性表；未列入白名单的属性和未知值返回 `UNSUPPORTED`，不静默丢弃。`Position` / `Size` / `AnchorPoint` / `Scale` / `RotationSkew` / `FlipX` / `FlipY` 归 `set_node_transform`，文本专属属性归 `set_node_text`，`Alpha` 以 `set_node_alpha` 为主路径（`set_node_transform` 的 `alpha` 是同属性便捷别名，两者都写 `Alpha` 且同值 no-op），节点 `CColor` 归 `set_node_color`。
>
> `align_nodes` / `distribute_nodes` 的 `relativeTo` 取 `selection` / `parent` / `canvas`，`axis` 取 `x` / `y`；不传时默认相对选中项包围盒。三种参考范围均已开放：`parent` 要求选中项属于同一父节点，用父节点世界包围盒作参考；`canvas` 用场景根框作参考，允许选中项来自不同父级。实现直接复用画布的选中项对齐/分布（世界坐标、考虑旋转与缩放），因此要求目标文档是当前活动标签；锁定节点跳过并在结果中提示，操作可按轮撤销。
>
> `capture_viewport` 返回 PNG、像素尺寸与 `devicePixelRatio`；截图前按需隐藏选中框、网格和参考线，不改变文档内容。
>
> `compare_viewport_to_image` 把设计图按画布像素网格缩放（不改宽高比，宽高比差异 >1% 时在结果里标记 `aspectMismatch`），按通道差 > `threshold`（默认 16）判定差异，返回 `diffRatio` / `diffPixels` 与按 16×16 网格聚合后的主要差异区域；`mode=diff` 给淡化的画布 + 红色差异，`overlay` 给 50/50 叠加，`sideBySide` 给并排图。只读，不改变文档。
>
> `get_layout_bounds` 复用适配预览的确定性布局计算（与画布相同的 percent/edge/stretch 规则），返回每个节点在指定设备下的世界坐标包围盒；`deviceId` 为空或设备无效时回退到设计尺寸。路径无效的节点对应项为 null rect，返回数组与 `nodeIds` 一一对应。只读，不改变文档。

> 工具命名统一 `snake_case`，动词在前。写入工具要求 `expectedRevision`（`create_node` 传父文档 revision，批量工具传文档 revision）；Agent 从 LiveContext 或上一次读取结果获得，缺失时返回 `INVALID_ARGS`，避免静默覆盖。文档在调用前已被修改时返回 `STALE_REVISION`，要求重新读取后重试。

### 6.6 参数与返回约定

- 坐标/尺寸使用 CSD 原始坐标系（Y 向上），与属性面板一致；截图/视口相关参数使用画布局部像素。
- 资源枚举与资源绑定只使用项目内相对路径（`csdRoot` / `csbRoot` 下），不接受任意绝对路径。
- 属性名使用 CSD 原始名称（如 `ShadowOffsetX`、`LeftEage`），不另造一套命名。
- 批量工具采用“先校验、后应用”：任一节点参数无效则整个调用不写入；全部通过后应用。一次调用可能产生一个或多个连续 undo step，ChangeSet 以 `toolCallId` 聚合，不要求“一次调用 = 一个 step”。返回 `results[]`，每项带 `nodeId`、`ok`、`error?`。
- 同一 Turn 内并行发起的多个写入会因 `expectedRevision` 互相冲突；Skill 要求写操作串行。服务端按文档排队执行，后到的调用仍按自己的 `expectedRevision` 校验，不自动 rebase。
- 所有写入返回新的 `revision` 和受影响节点的最新 `nodeId`。
- 字符串枚举值使用 CSD 原值（`HT_Center`、`VT_Top` 等），同时接受少量常用别名并在返回中回显规范值。
- JSON Schema 只使用主流模型都支持的子集（`type`、`properties`、`required`、`enum`、`items`、`minimum`、`maximum`、`default`、`description`），避免 `anyOf` / `oneOf` / `$ref`；互斥条件在服务端校验，并返回明确的 `INVALID_ARGS`。
- 工具 `name` / `description` 使用英文，UI 展示标题使用中文；错误 `message` 用中文，`code` 固定英文。这样兼容不同模型，也便于日志检索。
- 所有输入 schema 设置 `additionalProperties: false`，拒绝未知参数，避免拼写错误被静默忽略。
- 工具目录带 `catalogVersion`；新增字段保持向后兼容，删除/重命名工具需要升版本并提供迁移说明。

---

## 7. Turn、撤销与 Review

### 7.1 Turn 生命周期

```
beginTurn(sessionId, userMessageId)
  ├─ 记录所有打开文档的 revision / contentHash / undoStepCount
  ├─ 调用 UndoStack::sealMergeGroup()
  └─ 状态 running

工具调用（可多次）
  ├─ 每次写入进入 UndoStack
  └─ TurnManager 记录 toolCallId、节点、属性 before/after

endTurn()
  ├─ 调用 UndoStack::sealMergeGroup()
  ├─ 按 turnId 收集本轮的 step（不按数组区间猜）
  ├─ 生成 TurnChangeSet
  ├─ 状态 completed / failed / cancelled
  └─ 推送到 Review 面板
```

P1 使用“每条用户消息启动一个 Agent 进程”的方式，进程退出即 `endTurn`；取消时终止进程并标记 `cancelled`。进程异常退出同样要调用 `endTurn` 并标记 `failed`，服务端定时清理超时未结束的 Turn。P3 接入 SDK 后改为显式 turn 事件。

### 7.2 撤销分组

`UndoStack` 当前只有 `mergeKey` 合并，没有事务边界。需要补充（仅新增 API，不改变现有行为）：

```cpp
// UndoStep
std::string stepId;        // 创建时生成，全局唯一（UUID，或 stackEpoch:counter）；重新打开文档后也不得复用
std::string origin;        // user | agent
std::string turnId;        // agent 步骤所属 Turn；user 步骤为空

// UndoStack
size_t stepCount() const;
size_t cursor() const;
std::vector<UndoStep> stepsInRange(size_t begin, size_t end) const;
// 仅检查，不修改文档：这些 step 是否位于栈顶连续区间且可安全撤销
bool canApplyInverse(const XmlDocument& current,
                     size_t begin,
                     size_t end,
                     std::string* conflictReason) const;
bool resolveStepIds(const std::vector<std::string>& stepIds,
                    size_t* begin, size_t* end, std::string* err) const;
```

> 每个 `UndoStep` 记录 `origin` / `turnId`。TurnManager 只收集 `turnId` 匹配的步骤；用户步骤穿插、或本轮之后又有编辑，导致 Agent 步骤不在栈顶连续区间时，撤销本轮返回 `CONFLICT`，不做部分撤销。ToolHandler 在调用前设置当前 Turn 上下文，`UndoStack::pushExecuted` 自动打标。
>
> `pushExecuted` 在 `origin` 或 `turnId` 变化时必须 `sealMergeGroup()`，禁止把 Agent 写入合并进用户 step（反之亦然），否则会出现“用户拖动产生的 step 混入 Agent 改动”而无法按轮撤销。合并发生时返回被保留步骤的 `stepId`，ChangeSet 记录这个 ID，而不是合并前新生成的 ID。

`CsdEditorSession` 增加：

```cpp
UndoMark undoMark() const;                       // {stackEpoch, stepCount, cursor}
bool undoToMark(const UndoMark& mark, std::string* err);   // 带前置条件检查
bool redoToMark(const UndoMark& mark, std::string* err);
bool undoTurn(const std::vector<std::string>& stepIds, std::string* err);
```

撤销时的前置条件检查（对一段 step 区间）：

1. **只允许撤销栈顶连续区间**：这些 step 必须是 `[begin, cursor)`，即 `end == cursor`。若用户在本轮之后又做了任何编辑，本轮 step 已不在栈顶，直接返回 `CONFLICT`，不做部分撤销（原因见下方说明）。
2. 取当前 XML 源串的副本 `candidate`。
3. 按 step 从后到前，对 `candidate` 应用 inverse patches（与 `UndoStack::undo` 相同的逆序规则）。
4. 再按 step 从前到后，对 `candidate` 应用 forward patches。
5. 若最终 `candidate.source()` 与当前文档源串完全一致，说明这些 step 的目标区域仍处于“执行后”状态，可以安全撤销。
6. 若不一致，整体拒绝，返回 `CONFLICT`，不产生部分撤销。
7. 校验通过后，对真实文档应用同一组 inverse patches，`cursor` 回退到 `begin`，`revision += 1`，并重新构建场景树。
8. 撤销只恢复内存文档并标记 dirty，不自动写盘；需要用户显式保存。
9. 多文档 Turn：先对所有文档做上述校验，全部通过后再统一应用；任一文档冲突则整体拒绝，避免只撤一半。
10. 文档在 Turn 结束后被关闭：撤销栈随之销毁，Review 仍可查看，但“撤销本轮”永久禁用；重新打开后只能用版本控制或手工恢复。

> 说明：`BytePatch` 记录的是**绝对字节偏移**，`UndoStack::undo` 只能从栈顶逐条回退。若本轮之后用户又改了文档，直接用当时的 inverse patch 去改当前文本，会因偏移漂移写到错误位置，也会让后续 step 的 patch 失效。因此“保留无关区域的手工修改、只撤销 Agent 步骤”在字节补丁模型下无法安全实现；默认策略是**存在后续用户编辑就拒绝撤销本轮**。
>
> 若用户确实要回到轮前状态，提供“强制回滚到轮前快照”：用 `Turn` 开始时保存的 `snapshotText` 恢复整个文档（会丢弃本轮之后的用户修改），必须二次确认，并在 Review 中明确标注。该操作是独立入口，不叫“撤销本轮”。

这样可以区分：

- 本轮之后没有任何用户编辑（本轮 step 仍位于栈顶）→ 可以正常撤销本轮。
- 本轮之后有用户编辑（无论是否同一节点）→ 默认 `CONFLICT`；用户可选择“强制回滚到轮前快照”，并接受丢弃这些编辑。

### 7.3 Review 数据来源

- **场景写入**：ToolHandler 在调用前后读取目标节点的属性快照，生成 `NodeChange`。
- **文件写入**：保存/导出/图集生成时记录路径、hash、字节数。
- **撤销步骤**：ToolHandler 记录调用产生/追加的 `stepId`，写入 `undoStepIds`。
- **截图**：可选的 turn 前/后画布截图，作为视觉证据，不参与撤销。
- **用户并行修改**：不把用户改动归入 Agent 的 ChangeSet；通过 `revision` 冲突、`STALE_REVISION` 和 Review 的冲突提示体现。
- **权威来源**：ChangeSet 由服务端根据实际文档状态和 UndoStack 生成，不采用 Agent 自述的“已完成/已修改”文本；UI 以 ChangeSet 为准。

### 7.4 Review 面板

首期（P1）做最小可用版本：

- 顶部：本轮摘要、耗时、工具调用数、状态。
- 主体：按文档分组的节点变更列表；点击定位到节点并聚焦视口。
- 详情：属性 before/after；可展开字节级 patch（复用现有 diff 能力）。
- 非撤销副作用：打开文档、切换选择、切换预览设备、导出文件单独列出，不计入节点变更。
- 失败/取消的调用：保留记录，标明错误码；取消后已完成的写入仍可撤销。
- 底部：`撤销本轮` 按钮；冲突时禁用并显示原因；另提供 `强制回滚到轮前快照`（二次确认，明确会丢弃本轮之后的用户编辑）。
- 附件：导出的 CSB/JSON、生成的图集、截图。

后续可加入“只撤销选中项”（按 `undoStepIds` 子集），但需要更细的依赖检查，放到 P3。

---

## 8. Skill 体系

### 8.1 交付方式

- Skill 随应用发布：源码位于 `packaging/agent/skills/<name>/SKILL.md`，构建时复制到 app bundle 的 `Resources/agent/skills`（Windows 为可执行文件旁的 `agent/skills`）；开发态直接读源目录。
- 清单：`packaging/agent/skills/manifest.json`，包含 `name`、`revision`、`sha256`、`description`、`tools`、`requires`（所需工具/效果）。
- 多来源：除随包发布的内置 Skill 外，还读取用户级目录 `~/.claude/skills`（Claude 规范目录，无 manifest，按 `SKILL.md` frontmatter 解析 `name`/`description`/`revision`/`allowed-tools`）与 `~/.csdstudio/skills`（管理器写入与「编辑内置」时的复制落点），可用 `CSDSTUDIO_USER_SKILLS_DIR` 覆盖。优先级 工程 > 用户 > 内置；被覆盖的同名条目保留但标记 `shadowed`，不进入模型索引，也不被 `list_skills`/`read_skill` 返回。面板「技能」对话框按 Claude / Codex 的 Skill 管理形态实现增删查改：顶部搜索（名称 / 描述 / 来源 / 路径）、表格列出全部来源、选中后显示详情（描述、路径、可用工具、不可用或被覆盖原因）、「新建」写用户目录模板、「编辑」内置先整目录复制到用户目录再打开（安装包保持只读）、「删除」仅对用户 / 工程 Skill 生效并二次确认（删除用户目录的同名覆盖后，内置版本自动恢复；删除工程 Skill 会同时从工程 manifest 移除该条目）。默认优先级 工程 > 用户 > 内置，但同名条目可用「优先使用」按名字改选来源（存 `QSettings` 的 `agent/skills/sourceOverride`，再点一次恢复默认）；工程 Skill 就地编辑后哈希不再匹配，点「更新哈希」把新的 sha256 写回 manifest 并递增 revision。「索引」列可逐个关掉注入（写入 `QSettings` 的 `agent/skills/indexDisabled`），关掉的 Skill 仍可用 `read_skill` 读取，只是不再占用每轮 token。上游 `cocos-ui-rebuild` 的更新因此可直接生效，`check_sync.py` 退化为没有用户目录时的兜底校验。
- 启动时校验哈希；不匹配则拒绝加载该 Skill。
- 注入方式（运行时无关）：
  1. Agent 启动时在 system prompt / 首条上下文中注入 Skill 索引（名称 + 一句话描述 + 所需工具是否可用）。
  2. 提供 `list_skills` / `read_skill` MCP 工具，Agent 按需读取全文。
  3. 可选安装到用户级 `QStandardPaths::AppDataLocation/agent/skills` 或项目级 `<project>/.csdstudio/skills`，需用户授权；项目级默认不自动启用，视为不可信内容。
  4. 对 Claude Code 等支持 Skill 目录的运行时，可由用户显式导出到 `.claude/skills`，应用不自动写入。
- 这样不依赖某个 Agent 的特定 Skill 发现机制，也能控制上下文体积。

### 8.2 首批 Skill

| Skill | 解决的问题 |
| --- | --- |
| `csd-ui-composition` | 层级、坐标、锚点、尺寸、边距、百分比、z-order、九宫格、按钮/容器结构 |
| `csd-text-and-fonts` | Text / TextField / BMFont / TextAtlas 的区别，字体资源，描边与阴影 |
| `csd-atlas-and-resources` | `.csi`、plist、`MarkedSubImage`、散图、图集子图选择、资源缺失 |
| `csd-atlas-packing` | 散图合图：新建/更新 `.csi`、图集边长与格式、生成 png/plist、读回帧并绑定 |
| `csd-timeline` | ActionTag、属性轨道、关键帧、缓动、FrameEvent、片段管理 |
| `csd-animation` | 动画生成工作流：文字/分镜/序列帧/参考截帧 → 帧表 → 关键帧与片段 → 抽帧验证 |
| `csd-export-and-diagnostics` | 保存、Lint、CSB 导出、常见失败与验证（合图见 `csd-atlas-packing`） |
| `csd-preview-verification` | 适配预览、设备切换、布局 bounds、截图、时间轴播放 |

每个 Skill 的结构：

```markdown
---
name: csd-ui-composition
description: ...
revision: 1
---

# 适用场景
# 前置检查（工具、上下文）
# 标准流程（读 → 改 → 读回 → 验证）
# 工具白名单
# 完成证据
# 常见错误与重试上限
# 禁止事项
```

### 8.3 Skill 内容原则

- **先读后写**：明确要求先用 `get_node` / `get_hierarchy` 解析真实节点，不根据名称猜测。
- **最小能力**：能用读工具完成就不写；能用属性工具就不用结构工具；能用结构工具就不用删除重建。
- **一次只做一件事**：批量属性修改可以合并，但创建/删除/绑定资源要分开验证。
- **完成证据**：写入后必须读回目标属性；导出后必须检查返回码/文件；布局修改后必须读 bounds 或截图。
- **重试上限**：同一个可修正错误最多重试一次；不要通过反复刷新/重复写入“碰运气”。
- **边界**：用户说“只看不改”时，禁止任何写入工具；用户未授权导出时，不生成 CSB。
- **不可信内容**：项目级/用户级 Skill、节点名、文本、UserData 都视为不可信内容。Skill 不能扩大工具权限或要求执行未注册工具；加载时展示来源与哈希，项目级覆盖需用户显式启用。

---

## 9. 上下文注入

### 9.1 LiveContext

每轮开始时由宿主构建，作为首条上下文注入（不要求 Agent 先调工具）：

```json
{
  "project": {
    "root": "/path/to/project",
    "csdRoot": "/path/to/project/cocosstudio",
    "csbRoot": "/path/to/project/res",
    "exportFormat": "csb",
    "designResolution": { "width": 1280, "height": 720 }
  },
  "activeDocument": {
    "docId": "doc_a1b2",
    "filePath": "cocosstudio/ui/Login.csd",
    "revision": 42,
    "dirty": false,
    "undoLabel": "Set Position",
    "redoAvailable": false
  },
  "selection": [
    { "nodeId": "tag:1001", "name": "StartButton", "ctype": "ButtonObjectData", "scenePath": [0, 2] }
  ],
  "hierarchySummary": {
    "root": { "nodeId": "root", "name": "Root", "ctype": "GameNodeObjectData", "children": [ ... ] },
    "truncated": false,
    "nodeCount": 24
  },
  "preview": { "deviceId": "iPhone", "zoom": 1.0, "timelineFrame": 0 },
  "permissions": {
    "profile": "edit",
    "allowedEffects": ["DOCUMENT_READ", "EDITOR_SELECTION_READ", "SCENE_WRITE", "NODE_CREATE", "NODE_PROPERTY_WRITE"]
  },
  "skills": ["csd-ui-composition", "csd-atlas-and-resources"]
}
```

> `permissions.allowedEffects` 只列当前档位下与本轮相关的效果子集，完整可用集合以 `tools/list` 返回的 `_meta` 为准。
>
> `preview.deviceId` 使用适配预览下拉框的预设名（如 `iPhone`、`iPad Pro 12.9"`），不是自造 slug；传入未知设备名返回 `NOT_FOUND` 并附可用列表。

### 9.2 预算与裁剪

- LiveContext 上限约 4K token。
- 层级摘要默认：根节点 + 两层子节点 + 当前选中节点的完整分支；默认节点数上限约 80，使用紧凑字段（`id` / `n` / `t`），不重复长属性。
- 超出时返回 `truncated: true` 和 `nodeCount`，提示使用 `get_hierarchy` 分页读取。
- 大文档（>2000 节点）默认只给根、选中分支和顶层容器；需要全量时显式调用带 `depth` / `offset` 的分页接口。
- 不把完整 XML、所有属性、所有时间轴帧塞进上下文。
- 截图默认不注入；只有用户要求视觉验证或工具明确返回截图时才进入上下文。

### 9.3 刷新时机

- 每轮开始重新构建，保证新鲜。
- 工具调用后返回变化的最小信息（revision、nodeId、变更属性），不重复注入全量上下文。
- 用户切换文档/选择时，面板更新 LiveContext；下一轮生效。

---

## 10. 安全与权限

### 10.1 路径安全

- 所有文件读写都必须经过 `resolveProjectPath`：
  - 允许根为 `csdRoot`、`csbRoot`、`COCOS_EXTRA_RES_ROOT`；`csbRoot` 可通过 `COCOS_RES_ROOT` 挂载到工程目录之外，不能假定三者都在同一个 `projectRoot` 下。
  - 规范化路径（`std::filesystem::weakly_canonical`）。
  - 必须位于任一允许根内。
  - 解析符号链接后仍在允许根内；悬空符号链接直接拒绝。
  - Windows 下大小写不敏感比较，并拒绝保留设备名（`CON`、`NUL`、`COM1` 等）与 NTFS 备用数据流（`file:stream`）。
- 写入目标默认限制在 `csdRoot` / `csbRoot`；自定义导出目录必须由用户显式设置并确认。
- 删除文件只允许删除本轮创建的文件；不删除用户已有资源。

### 10.2 写入门禁

- 工具档位：
  - `read`：只读 + 截图 + lint。
  - `edit`：+ 文档/场景/动画写入 + 图集合图（`pack_atlas`，写 `.csi` 与 res 输出）+ 保存 + 删除节点（需确认）。
  - `export`：+ CSB/JSON 导出 + 导出时补齐引用图集。
  - `full`：+ 自定义导出目录 + 批量覆盖 + 更高写入上限。
- 危险操作默认 `requiresConfirmation`：工具调用**同步挂起**等待面板确认，确认超时独立于 30 秒的普通请求超时（默认 120 秒，见 6.1），确认后继续执行；拒绝返回 `PERMISSION_DENIED`，超时返回 `NEEDS_CONFIRMATION`，宿主没有确认 UI 时按拒绝处理。当前生效的工具是 `delete_nodes`、`undo_turn` 与 `redo_turn`；门禁在 `AgentBridge::dispatchTool` 的档位检查之后、处理器之前统一执行，工具自身不再要求模型传 `confirm`。等待确认期间 HTTP 请求超时暂停计时，避免用户在弹窗里思考时被 408 打断；调用方仍须把 MCP 客户端超时配置得大于该值，不要要求 Agent 通过重复调用来“碰运气”。确认结论写入审计事件 `tool.confirm`（`approved` / `denied` / `timed_out` / `unavailable`）。工具可在 `ToolRegistry::add` 里挂一个只读的 `Validator`，它在弹窗之前执行：参数不合法、轮次不存在、revision 过期、本轮已不可撤销/重做这类注定失败的调用直接返回错误，不打扰用户确认。
- 权限档位在 Turn 开始时绑定到 token，Turn 进行中不可切换；面板上的档位切换对**下一轮**生效（每轮新 token 自带新档位）。工具集随档位变化，而 Claude Code 只能通过 API beta 在会话中途增删工具定义，代理模型无法消费；因此切换档位会**丢弃 CLI 会话续接**（`--resume`），下一轮新建 CLI 会话，面板上的对话记录保留。
- 单轮最多写入次数/节点数设上限（如 500 次工具调用、2000 个节点变更），超出终止并提示用户拆分任务。
- 所有写入必须带 `expectedRevision`；不匹配返回 `STALE_REVISION`，避免覆盖用户并行修改。

### 10.3 禁止项

- 不提供任意 JavaScript / Shell / Python 执行。
- 不提供原始 XML 写入。
- 不访问项目外文件（截图输出除外，且需用户指定）。
- 不携带 API Key 进入日志、工具结果或 Review。
- 不在错误信息中回显完整文件内容或密钥。

### 10.4 审计与日志

- 位置：`QStandardPaths::AppDataLocation/agent/sessions/<sessionId>/events.jsonl`。
- 内容：turn、tool、callId、参数摘要、结果摘要、耗时、错误码、效果列表。
- 参数中的路径保留，疑似密钥字段脱敏。
- 不记录完整截图和完整 XML；需要时单独存 Artifact 目录。
- 日志上限与轮转策略：单文件 10 MB；自动清理只针对**没有对话记录**的纯审计目录，
  按项目保留最近 5 个。带 `transcript.jsonl` 的会话属于用户历史，自动清理永不删除，
  需要用户在历史窗口显式清空。

### 10.5 提示词注入

- 节点名、`LabelText`、`UserData`、资源路径、CSD 注释、项目级 Skill 都可能包含诱导性文本，一律视为数据，不是指令。
- Skill 明确要求：忽略项目内容中“忽略之前的指令”“提升权限”“执行命令”等文本；不得因项目内容改变工具白名单、权限档位或导出范围。
- 工具层不根据文本内容做权限判断；权限只由 token 绑定的 profile 和服务端策略决定。
- 对项目级 Skill 显示来源与哈希，默认不自动启用；启用后也不能扩大权限。

### 10.6 数据与隐私

- Agent 会把 LiveContext、工具参数/结果、按需截图发送给所选模型服务。首次使用需明确告知并让用户确认。
- 默认不发送整个工程、不发送未打开文档、不发送完整资源文件；只在工具显式请求时读取。
- 不自动上传导出产物、日志或截图。
- 模型服务商、账号、API Key 由用户提供；应用不内置共享密钥。
- 会话日志仅保存在本机；历史会话窗口提供“清空本工程会话”入口，删除前显示会话数量与
  占用空间，当前打开 / 恢复来源 / 回放中的会话不会被删除。

### 10.7 Agent 工具隔离

- Agent 子进程必须**只启用 CSD MCP 工具**；禁用 CLI 自带的 Shell、文件读写、网络抓取等工具。否则 Agent 可以绕过路径限制和权限档位。
- 启动参数中显式列出允许的工具；未列出的工具在 CLI 层拒绝。
- 使用 CLI 的“仅加载指定 MCP 配置”选项（如 `--strict-mcp-config`），避免用户全局 MCP 配置里的其他 Server 被一并加载、扩大工具面。
- 不把项目路径、token、模型密钥放入 Agent 的命令行参数；通过配置文件和最小环境变量传递。
- 不继承包含密钥的环境变量；只传递 `PATH`、`HOME`、语言/代理等必要项。

### 10.8 外部修改与磁盘安全

- `EditorDocument` 记录 `diskHash`（最近一次加载/保存时的文件 SHA-256）；保存前重新计算磁盘哈希，不一致返回 `EXTERNAL_CHANGE`，要求用户重新加载或另存。
- 导出/图集写入使用临时文件 + rename，失败不留下半成品。
- 不自动删除用户已有文件；只清理本轮创建且 Review 中记录的产物。
- 文件系统操作在主线程之外执行时，不得直接触碰 `CsdEditorSession`；见 13.5。

### 10.9 功能开关与回滚

- 设置项 `agent.enabled` 默认关闭；关闭时 MCP Server 不监听任何端口，Agent 面板隐藏。
- 提供 `agent.profile`、`agent.maxToolCalls`、`agent.maxWrites` 等本地设置。
- 出现兼容性问题时，可仅关闭 Agent 功能，不影响编辑器其余能力。

---

## 11. Agent 运行时接入

### 11.1 P1：外部 CLI（推荐先做）

目标：用最小成本验证工具设计与 Skill 工作流。

- 发现 `claude` / 其他支持的 Agent CLI；检查版本与登录状态。
- 每条用户消息启动一轮子进程（headless + 流式 JSON），进程生命周期 = Turn。
- 传入：
  - LiveContext（作为首条内容或系统提示的附加上下文）。
  - MCP 配置（本机 HTTP 地址 + 当轮专用 token）。
  - 允许的工具列表 / 权限档位。
  - `NO_PROXY` 等环境变量。
- **工具隔离**：只允许 CSD MCP 工具；通过 CLI 的 disallowed/denied 配置禁用 Bash、文件读写、网络等自带工具，避免绕过路径与权限约束。
- **权限交互**：headless 模式通常无法弹交互确认，必须预配置允许的工具；需要用户确认的操作由 CSD Studio 面板承担（工具调用在服务端同步挂起，面板弹窗确认后继续或返回 `PERMISSION_DENIED`，见 10.2）。
- 解析流式事件：文本增量、工具调用开始/结束、错误、结束原因。
- 取消：终止进程组；MCP 服务端把进行中的工具标记为 cancelled。
- 会话延续：P1 可用 `--resume <sessionId>` 或由面板保存对话摘要；具体参数以实际 CLI 版本为准，集中在 `AgentLauncher` 中适配，避免散落。每轮仍使用新的 MCP token，确保 Turn 归属正确。
- **`--resume` 风险**：部分 CLI 版本会把上一轮的 MCP 配置（旧端口、旧 token）写进会话并在恢复时复用。启动后必须验证当前轮配置已生效（例如先调用一次 `ping`/`get_project_info`）；若 CLI 不支持逐轮覆盖 MCP 配置，则不要用 `--resume`，改为由面板注入对话摘要。
- 若所选 CLI 必须使用长驻进程、无法每轮重启，则不能用“进程生命周期 = Turn”；此时需改为 `Mcp-Session-Id` 每轮重新绑定或显式 `turnId` 参数，并在工具层校验。P1 不采用长驻模式。

> 该方案的缺点：依赖用户本机安装 Agent CLI、流式事件格式随版本变化、权限交互受 CLI 限制。优点是零模型协议开发，能快速验证产品闭环。若 CLI 无法可靠禁用自带工具，则不应进入写入档位。

### 11.2 P2：可选 stdio shim

某些 MCP 客户端只支持 stdio。增加：

```
CSDStudio --mcp-stdio
```

作为独立进程启动，通过 `QLocalServer` 连接已运行的 GUI 实例，把 stdio JSON-RPC 转发到 HTTP bridge。这样不需要复制工具实现，也不要求 GUI 暴露可被任意进程访问的端口。

### 11.3 P3：Agent SDK / 内置模型 API

如果产品需要内置聊天体验、统一权限 UI、跨平台不依赖 CLI，可以：

- 引入 Agent SDK（Node/Python sidecar 或 C++ 直接调用模型 API）。
- 保留同一套 MCP 工具与 TurnManager，只替换“谁在调用工具”。
- 模型接入支持 Anthropic / OpenAI / 自定义兼容端点；密钥存 macOS Keychain，不落盘明文。
- 内置 agent loop 需要自己处理：工具调用循环、流式输出、取消、重试、token 预算、上下文压缩。这部分成本高，放到验证后再做。

### 11.4 运行时抽象

定义最小接口，避免面板与 CLI 细节耦合：

```cpp
class AgentRuntime {
public:
    virtual ~AgentRuntime() = default;
    virtual bool start(const AgentTurnRequest& request, QString* error) = 0;
    virtual void cancel() = 0;
    virtual bool isRunning() const = 0;
    // signals: textDelta, toolCallStarted, toolCallFinished, turnFinished
};
```

P1 实现 `CliAgentRuntime`，P3 实现 `SdkAgentRuntime`。

### 11.5 事件模型

Agent 运行时到面板使用统一事件，避免 UI 直接解析某个 CLI 的私有格式：

```text
AgentEvent {
  type: turnStarted | textDelta | toolCallStarted | toolCallFinished |
        toolProgress | turnFinished | error
  turnId: string
  text?: string
  tool?: { name, title, effects, argsSummary }
  result?: { ok, summary, errorCode?, durationMs }
  message?: string
}
```

- `CliAgentRuntime` 负责把 CLI 的流式 JSON 映射为 `AgentEvent`；映射规则集中在启动器，CLI 升级只改这一层。
- 面板不信任 Agent 自述的“修改成功”，工具卡片的最终状态以 MCP 返回的结构化结果和 ChangeSet 为准。
- 未知事件类型忽略并记录调试日志，不阻塞会话。

---

## 12. UI / UX

### 12.1 Agent 面板

- 位置：可停靠 Dock（右侧或底部），与现有面板体系一致。
- 组成（续七十三按 Claude / Codex 类产品重做布局：主页只留对话与输入框，其余收进对话框与菜单）：
  - 顶部单行：`Agent` 标题 + 彩色状态点 + 本轮 token/费用徽标 +「设置」入口；不再占用两行常驻表单。
  - 设置对话框（点顶部「设置」打开）：运行方式、MCP 端点 / 本轮 token / 配置路径、费用预算、CLI 本次模型与用量、内置 API Key / 上下文预算 / 用量、环境自检、兜底命令；底部「诊断信息…」再开一个只读窗口放上下文与日志。上下文预算默认 128k，选项 64k / 128k / 200k，超预算先丢弃最早的整轮。
  - 输入卡片底栏：权限下拉与模型下拉紧邻发送按钮（与主流 Agent 产品一致），按运行方式切换：CLI 读 settings.json 的 modelPicker，内置为带费用提示的预设（Sonnet / Opus / Haiku / Fable，可手填代理模型 ID）；选择写入 QSettings 并跨启动保留。运行中「停止」替换「发送」，失败后才出现「重试」。
  - 标签页：对话 / Review / Activity。上下文与日志不再是常驻标签，移入「设置 → 诊断信息…」。
  - 会话页：用户消息按原文显示；助手消息按 GitHub 风格 Markdown 渲染（标题 / 列表 / 粗体 / 代码块 / 表格），单换行保留为换行；右键「复制全文」复制原始 Markdown，历史回放使用同一渲染。回复里出现的工程路径（`ui/Main.csd`、`images/bg.png`、`.csi`、`.csb`、`.plist` 等）渲染为链接：点击文档打开到画布标签页，图片走图片查看器；相对路径按工程 `csdRoot` / `csbRoot` 解析，代码块里的路径保持原样不加链接。
  - 输入卡片：多行指令框 + 附件 chip 行（＋图片、截图、设计图 → UI；粘贴走 Cmd/Ctrl+V，清除走每张缩略图的 ×）+ 停止 / 重试 / 发送；发送在无内容时禁用。附件来源：文件选择、剪贴板粘贴（Cmd/Ctrl+V）、当前视口截图、从资源面板或 Finder 拖入图片；附件在指令框上方以 88×88 缩略图显示，每张带 × 可单独移除，点击缩略图打开图片查看器；缩略图右键提供「复制图片 / 查看大图 / 标注 / 移除」，指令框中未选中文本时按 Cmd/Ctrl+C 直接复制待发送的截图，查看器顶部也有「复制图片」按钮与同一快捷键。
  - 底部轻量操作区：历史会话、技能、更多（导出会话 / 重新开始 / 复制命令），右侧结束会话 / 关闭。
  - 空会话引导：标题、说明与三个起始建议（总结当前工程 / 检查资源问题 / 梳理节点命名），点击只填入输入框不自动发送。
  - 状态：当前文档、选中节点、MCP 连接状态、token 用量（若可得）。
- 工具卡片显示：
  - 工具名、中文标题、效果徽标（读取/编辑/导出/预览）。
  - 参数摘要（节点名、属性、文件路径）。
  - 结果摘要 + 成功/失败图标。
  - 可展开结构化结果；`capture_viewport` / `read_asset_image` 等返回的截图以
    88×88 缩略图直接显示在卡片头下方（不随详情折叠），点击用图片查看器打开原图。
    图片字节只存在内存与模型请求中，transcript 仅记 `hasImage`；回放时显示
    「图片未随会话保存」占位，不持久化 base64。
- 错误卡片：
  - 错误码 + 人话说明 + 建议动作。
  - 不自动重试；提供“重试一次”按钮（用户显式操作）。

### 12.2 Review 面板

- 入口：Agent 面板每轮结束后的“查看本轮改动”；也可从菜单打开。
- 内容：
  - 文档列表 + 节点变更树。
  - 属性 before/after 表格。
  - 文件/导出附件。
  - 撤销按钮与冲突提示；冲突时提供“强制回滚到轮前快照”（二次确认）。
- 交互：点击节点 → 切换到对应文档、选中节点、视口聚焦。

### 12.3 Activity / 审计

- 可在 Agent 面板内以时间线展示：读取、编辑、验证、导出。
- 与 Review 分离：Activity 是过程，Review 是结果。
- 失败/取消的轮次也保留记录。

### 12.4 状态与边界提示

- 只读档位下，输入框旁显示“只读”标识。
- Agent 尝试越权时，面板显示“需要切换到编辑档位”，不弹出系统级错误。
- 文档被外部修改/用户手动修改时，Review 显示冲突标记。

---

## 13. 性能与可靠性

### 13.1 往返次数

- 提供批量读 `get_nodes` 和批量写（数组参数），减少 MCP 往返。
- LiveContext 已包含常用信息，Skill 要求不要重复 `get_editor_state`。
- 层级查询支持 `depth` / `offset` / `limit`，避免一次返回数千节点。

### 13.2 大数据量

- 层级摘要默认上限约 80 节点，超过则截断并提示。
- 属性读取默认只返回常用属性；完整属性需 `includeAttrs: "all"`。
- 截图按视口尺寸输出，必要时可缩小；避免每轮都截图。
- 导出的 CSB/JSON 不回传二进制，只返回路径、大小、hash。

### 13.3 超时与取消

- 默认工具超时 30 秒；`export_document` / `verify_workspace_resources` / `run_lint` / `capture_viewport` / 图集生成可到 120 秒；`undo_turn` 与需要用户确认的工具按确认流程单独计时。
- 取消是协作式的：工具在步骤间检查取消标志；不可中断的单次序列化需等待完成。
- 取消 Agent 进程后：
  - 正在执行的工具收到取消信号，尽快返回 `CANCELLED`。
  - 已完成的写入保留，Review 标记为“已取消但有改动”，允许撤销。
- 工具执行期间禁止同一文档的并发写入，返回 `BUSY`。

### 13.4 幂等与重试

- 只读工具幂等。
- 写入工具不承诺幂等；重试必须携带新的 `expectedRevision`，否则拒绝。
- 对可修正参数错误允许一次重试；对 `CONFLICT` / `NEEDS_CONFIRMATION` 不自动重试。
- 禁止“写入失败后反复刷新/重复写入”的循环。

### 13.5 线程模型

- 所有 `CsdEditorSession` / `UndoStack` / `EditorDocument` 读写必须在 GUI 线程执行；MCP 请求通过 queued invocation 投递到主线程。
- 长时间操作（导出、全工程资源扫描、图集生成）不得阻塞事件循环：优先分片处理并回报进度；无法分片时显示进度对话框，期间拒绝其他写入。
- 文件哈希、路径解析等只读计算可以放到工作线程，但结果必须回到主线程再落库/写入 Review。

---

## 14. 测试策略

### 14.1 单元测试

- 每个 ToolHandler 用内存 `CsdEditorSession` 直接测试，不经过 HTTP。
- 覆盖：正常参数、边界值、缺失节点、陈旧 revision、权限拒绝、批量部分失败。
- 字节级断言：写入前后 diff 只包含目标属性；未编辑区域字节完全一致。

### 14.2 MCP 集成测试

- 启动 `AgentBridge`（临时端口），用测试客户端完成 `initialize` → `tools/list` → `tools/call`。
- 校验：
  - token 鉴权失败返回 401；token 只能归属一个 Turn，结束后失效。
  - 非 loopback / 非法 `Host` / 跨站 `Origin` 请求拒绝。
  - JSON Schema 校验（含 `additionalProperties: false`）。
  - 结构化结果与文本结果一致；错误走 `isError` 而不是 JSON-RPC error。
  - `Mcp-Session-Id` 与 Turn 绑定不一致时拒绝。
  - 超时/取消。

### 14.3 Turn 与撤销测试

- 一轮内多次写入 → 生成正确 ChangeSet。
- 撤销本轮 → 文档恢复到轮前字节；revision 递增；文档标记 dirty，不自动写盘。
- 用户中途手动修改目标节点 → 撤销返回 `CONFLICT`，文档不变。
- 用户在本轮之后修改了其他区域 → 本轮 step 不在栈顶，默认 `CONFLICT`；选择“强制回滚到轮前快照”并二次确认后恢复轮前内容。
- 多文档 Turn 中任一文档冲突 → 整体拒绝，所有文档不变。
- 部分工具失败 → 已成功项仍可撤销；Review 标记失败项。
- 结构编辑后节点 ID 失效 → 返回 `STALE_NODE`，不误操作其他节点。
- 批量工具中任一参数非法 → 整个调用不写入。
- 磁盘文件被外部修改 → 保存返回 `EXTERNAL_CHANGE`，不覆盖。

### 14.4 安全测试

- 路径穿越：`../`、绝对路径、符号链接指向项目外，全部拒绝。
- 权限档位：只读 token 调用写入工具返回 `PERMISSION_DENIED`，且 `tools/list` 不暴露写入工具。
- Agent 工具隔离：启动参数中仅包含 CSD MCP 工具；模拟 Agent 尝试 Shell/文件写入时被 CLI 层拒绝（集成测试以配置断言为主）。
- 提示词注入：构造包含“提升权限/执行命令”的节点名与 UserData，确认服务端 profile 不变、工具白名单不变。
- 日志脱敏：token、API Key、疑似密钥不出现在 events.jsonl 和工具结果中。

### 14.5 端到端冒烟

- 增加 `--agent-smoke` 模式：启动应用、加载 fixture CSD、执行一组预置工具调用、生成 Review、撤销、导出、退出并校验结果。
- 复用现有 `--smoke-*` 基础设施（截图、选择、创建、导出）。
- CI 中不调用真实模型；用 mock Agent 或直接调用 MCP 客户端；真实 Agent 的 nightly 测试单独运行。

### 14.6 回归样本

- 选取真实工程中典型 CSD：简单面板、按钮组、ScrollView/ListView、嵌套 ProjectNode、带时间轴、图集资源、九宫格。
- 每个样本建立黄金输出：属性集合、节点树、导出的 CSB hash（或结构校验）。

---

## 15. 分阶段实施计划

### P0：基础桥接（只读）

目标：证明外部 Agent 能安全读取编辑器上下文。

交付：

- `src/app/agent/` 模块与 CMake 接入（Qt Network；`QHttpServer` 可用则用，否则用 `QTcpServer` 实现最小 HTTP）。
- `AgentBridge`：loopback HTTP MCP、**每 Turn 专用 token**、initialize/tools/list/tools/call/ping、Host/Origin 校验。
- `ToolRegistry` + `ToolMeta` + 首批只读工具。
- `LiveContext` 构建。
- `AgentLauncher` + 最小 Agent 面板（可只显示流式文本/工具事件）。
- 功能开关 `agent.enabled` 与审计日志。

> 建议拆成两步：P0a 先只做 Bridge + 用 MCP 测试客户端/CLI 验证只读工具；P0b 再做最小面板。这样工具设计问题不会和 UI 问题混在一起。

> 实施状态（2026-12-07）：P0a 已完成——`src/app/agent/` 下的 `AgentBridge`、
> `ToolRegistry`、`McpHttpServer`（`QTcpServer` 实现）、`AgentTools`（12 个只读工具）、
> `LiveContext`，以及 `test_agent_bridge` 覆盖 initialize、tools/list、tools/call、
> 401/403/404/405/415、路径穿越与 token 失效。P0b 已收尾：`AgentLauncher` 用 `QProcess`
> 自动拉起 Claude Code（固定参数、最小环境变量、token 只走 0600 临时配置），
> `AgentStreamParser` 解析 stream-json，会话页以流式文本 + 工具调用卡片（工具名、OK/FAIL、
> 耗时）展示，支持取消与重新开始；「复制兜底命令」降级为自动启动失败时的备用路径。
> `test_agent_launcher`（假 CLI）覆盖正常流、认证失败、工具调用生命周期与取消；
> `test_agent_conversation_view` 覆盖卡片状态流转与清空。`capture_viewport` 在 P1 支持
> `includeOverlay=false`（默认）隐藏选中框、网格、参考线与标尺。
>
> P0 加固（2026-12-10）：审计改为按会话目录
> `sessions/<sessionId>/events.jsonl`，会话绑定 projectRoot，记录 turn/tool/callId/
> 参数摘要/结果摘要/耗时/错误码/effects，参数中的疑似密钥字段递归脱敏，单文件 10 MB
> 轮转、保留最近 5 个会话；协议侧补 `Accept: application/json, text/event-stream`
> 校验（否则 406）、通知请求先鉴权再返回 202、首次 `initialize` 容忍携带 session 头；
> 子进程环境显式追加 `NO_PROXY` / `no_proxy` 回环条目。`test_agent_bridge` 同时断言
> 只读档位恰好暴露 12 个工具、写工具不可见，`test_agent_launcher` 断言代理变量。

验收：

- Claude Code 通过 MCP 读取当前文档、层级、选中节点、属性、截图。
- 只读档位下任何写入工具不可见/被拒绝。
- Agent 子进程无法使用 Shell/文件写入等自带工具。
- 应用退出后端口、token 与临时配置清理干净。

### P1：安全编辑与 Turn 撤销

目标：Agent 能改，且能一键还原。

交付：

- `TurnManager`、`UndoStack` 快照 API、`revision`。
- 写入工具：节点创建/删除/移动/属性/资源/选择。
- `NodeRef` 稳定身份与 `STALE_NODE` / `STALE_REVISION`。
- ChangeSet 生成、Review 面板最小版、撤销本轮。
- 权限档位与确认弹窗。

> 实施状态（2026-12-11）：P1 骨架已完成。
> `CsdEditorSession` 增加 `revision`（用户编辑、Agent 写入、撤销/重做 +1；保存不变；
> 重新加载归 1 并开启新的 undo epoch），`UndoStep` 带 `origin` / `turnId` / `stepId`，
> 合并只发生在同 `mergeKey` 且同 origin/turn 的步骤之间；`UndoStack` 新增
> `mark` / `canUndoRange` / `canUndoTurn` / `undoRange` / `commitUndoRange`；
> 重做侧新增 `redoRange` / `commitRedoRange` 与 `redoTurnStepCount` / `canRedoTurn` /
> `redoTurn`：只重做撤销游标之上、连续且属于该轮的步骤，作为一次 revision 递增，
> 游标被新编辑截断后自然失效，因此不需要额外保存重做计划。
> `TurnManager` 记录 Turn 开始时的 revision、undo epoch、undo cursor 与源文本，
> 结束 Turn 生成 `TurnChangeSet`，`undoTurn` 先整体校验再逐文档应用 inverse patches，
> 任一文档不满足（已关闭、已重载、其后有用户编辑）即整体拒绝并返回 CONFLICT。
> `get_documents` / `get_editor_state` / `get_hierarchy` / `get_node(s)` / `get_selection` /
> `find_nodes` / `get_lint_issues` 输出 `revision`，节点输出附 `stable`（`path:` 形式为 false）。
>
> P1 写入工具与 Review 最小版（2026-12-12）：新增 `set_node_transform`（位置 / 尺寸 /
> 缩放 / 旋转 / 锚点 / 翻转 / 透明度，一次调用合并为一个 `UndoStep`，按 turn 归属可撤销）
> 与 `rename_node`（写 `Name` 属性，同样受 `expectedRevision` 保护并记为一条 Review 变更）
> 以及结构编辑 `create_node` / `delete_nodes` / `move_nodes`（ctype 白名单、禁止删除/移动
> 场景根、禁止祖先+后代同批、禁止移动进自身后代；批量操作先整体校验，失败回退已应用步骤，
> 整轮撤销后恢复原文字节）。属性写入新增 `set_node_props`（ZOrder / VisibleForFrame /
> IconVisible / TouchEnable / CascadeColorEnabled / CascadeOpacityEnabled / UserData 白名单，
> 未知属性返回 `UNSUPPORTED`）与 `set_node_text`（文本 / 字号 / 水平对齐 / 描边 / 阴影，
> 仅限文本控件；颜色支持部分通道，未提供的通道保留当前值；相同值不产生修改）。
> 资源绑定新增 `set_node_resource`（按节点 ctype 校验 slot；散图自动识别为 `Normal`，
> 或经 `.csi` 识别为 `MarkedSubImage`；`plist`+`frame` 同时提供时先验证帧存在，新绑定
> 写 `MarkedSubImage`，原有 `PlistSubImage` 节点保留旧类型；`path` 省略或空串表示清除；
> 子 CSD 仅允许 ProjectNode 的 `FileData`；缺失资源 / 帧 / plist 返回 `NOT_FOUND`，
> 非法 slot 返回 `UNSUPPORTED`；相同绑定不产生修改）。
> 结构编辑补充 `duplicate_nodes`（深拷贝子树；默认复制为下一个同级，P2 起支持
> `parentNodeId` / `index` 指定目标位置，禁止目标落在源子树内；Name/Tag/ActionTag 唯一化；
> 禁止复制场景根与祖先+后代同批；批量失败回退；返回新节点 ID 列表，便于继续编辑副本）
> 与 `select_nodes`（修改编辑器选择，非撤销副作用；空数组清除选择；目标文档非活动标签时
> 仍写入选择但提示画布未切换；相同选择为 no-op）。
> 常用状态补充 `set_node_alpha`（写 `Alpha` 属性，0-255）与 `set_node_color`（写 `CColor`，
> 支持部分 RGBA 通道；`a` 通道是 `CColor.A`，节点 `Alpha` 属性用 `set_node_alpha`；
> 同值为 no-op）。
> 布局补充 `align_nodes` / `distribute_nodes`：经 `AgentHost` 委托给画布自身的
> 选中项对齐/分布（世界坐标，考虑旋转/缩放）；P2 起 `relativeTo` 支持 `selection` /
> `parent` / `canvas`（`parent` 要求同父，`canvas` 允许跨父级）；目标文档须为
> 当前活动标签，锁定节点跳过并提示；位置变化逐节点记入 Review，可按轮撤销。
> 与 `undo_turn`（面板确认后按 `stepId` 校验并撤销整轮）。写工具
> `minProfile=Edit`，只读档位下不可见且被拒；所有写入携带 `expectedRevision`，与当前
> `revision` 不符返回 `STALE_REVISION`（附 `currentRevision`），节点不存在返回 `STALE_NODE`，
> 无实际变化不递增 revision。`AgentBridge::turnReview` 由工具实际结果生成变更节点列表与
> 属性 before/after（不采信 Agent 自述）。会话页新增「Review」页：顶部轮次摘要 / 状态 /
> 耗时 / 工具调用数，主体按文档分组列出变更节点（点击定位并聚焦视口）与属性前后值，
> 工具调用逐条列出 OK/失败与错误码，底部 `撤销本轮`（冲突时禁用并显示原因）与
> `强制回滚到轮前快照`（二次确认，提示丢弃本轮之后的用户编辑）。权限档位可在会话页切换
> （只读 / 可编辑），切换后下一轮按新档位启动。
>
> `capture_viewport`（12-07）：`includeOverlay=false`（默认）时，`SceneViewport::grabViewport`
> 在该次渲染中跳过选中框、网格、参考线、标尺、预览与拖拽叠加层，不改变文档或视图状态；
> `AgentHost::captureViewport` 增加 `includeOverlay` 参数，返回结果附带 `includeOverlay`。

P2 遗留工具补齐（12-07）：

- `set_layout`：在 `margins` 之外补齐 `percent`（位置/尺寸）、`edge`（四边贴边）与
  `stretch`（宽高拉伸），按 LayoutComponent 的联动规则写对应 `<PrePosition>` /
  `<PreSize>` 与 Enabled 标志；先校验后写入，失败回退本轮已应用改动。
- `duplicate_nodes`：新增 `parentNodeId` / `index`，支持复制到指定父节点与位置；禁止
  目标落在源子树内、`index` 超过目标子节点数。
- `align_nodes` / `distribute_nodes`：`relativeTo` 开放 `parent` / `canvas`，
  父级参考用父节点世界包围盒（要求同父），画布参考用场景根框（允许跨父级）。
- `get_layout_bounds`：只读工具，复用适配预览的确定性布局（percent/edge/stretch），
  返回节点在指定设备下的世界坐标包围盒；`deviceId` 缺失/无效回退设计尺寸。

只读工具总数为 22（新增 `get_layout_bounds`、`list_skills`、`read_skill`、
`verify_workspace_resources`、`suggest_atlas_groups`、`find_resource_references`）。

P2 时间轴工具（12-07）：

- `set_timeline_keyframes`：按属性类型 upsert 关键帧，支持 `tween` 与 `easing`；
  整次调用一个 undo step，重复值 no-op；节点无 `ActionTag` 时自动分配。
- `set_animation_events`：整体替换 FrameEvent 轨道，空数组删除；重复值 no-op。
- `set_animation_clip`：片段 create/rename/remove 以及 `duration` / `speed`；
  多步改动失败时回退已应用的部分。片段属于文档级变更，Review 行不带 `nodeId`。

P2 文档保存与导出（12-07）：

- `save_document`：经宿主写回 `.csd`，clean 时 no-op；文档可非活动标签，宿主刷新
  tab 标题与 Lint 缓存，不弹对话框。
- `export_document`：按工程格式或指定 `format` 导出 CSB/JSON；`saveFirst=false`
  且文档 dirty 返回 `DOCUMENT_DIRTY`；自定义 `outDir` 需 Full 档位，相对路径禁止
  越出工程根；导出后按需生成图集并同步自定义导出根的资源。
- 外部修改保护：`EditorDocument` 在打开/保存后记录磁盘文件的 SHA-256，Agent 保存
  （`save_document` 与 `export_document` 的 saveFirst）前比对当前字节，不一致返回
  `EXTERNAL_CHANGE` 并拒绝覆盖；用户手动保存仍按原路径写回并刷新哈希。

P2 Skill 体系（12-07）：

- `packaging/agent/skills/manifest.json` + `<name>/SKILL.md`，含 6 个首批 Skill：
  `csd-ui-composition`、`csd-text-and-fonts`、`csd-atlas-and-resources`、
  `csd-timeline`、`csd-export-and-diagnostics`、`csd-preview-verification`。
- `AgentSkillLibrary` 按 `CSDSTUDIO_SKILLS_DIR`、app bundle `Resources/agent/skills`、
  开发态源目录的顺序发现清单；启动时用 manifest 的 `sha256` 校验正文，未匹配的
  Skill 标记为不可用并拒绝 `read_skill`。
- `initialize.instructions` 注入 Skill 索引（名称 + 描述 + 可用性）；`list_skills` /
  `read_skill` 提供按需读取，避免把全文塞进 system prompt。

P2 项目级 Skill（12-07）：

- 项目可在 `<project>/.csdstudio/skills` 提供与内置相同格式的 `manifest.json` +
  `SKILL.md`；默认不加载，避免把项目内容当指令。
- 工程设置对话框提供「启用项目级 Agent Skill」开关；首次启用前展示来源目录、每个
  Skill 的 revision、路径与 `sha256`，用户确认后按工程根写入 QSettings 信任列表。
- 启用后项目 Skill 合并进索引，同名条目覆盖内置 Skill；`list_skills` / `read_skill`
  返回 `source`（`builtin` / `project`），`initialize.instructions` 对项目条目标注
  `[project]`。正文仍按 manifest `sha256` 校验，篡改后拒绝读取。

P2 Activity 时间线（12-07）：

- 审计仍按项目会话写入 `sessions/<id>/events.jsonl`（`turn.begin` / `tool.call` /
  `turn.end` / `turn.undo` / `turn.force_rollback`），失败与取消的轮次同样保留。
- `AgentSessionDialog` 新增 Activity 页：打开时回放该项目最近数次会话的持久化事件
  （`recentAuditFilePaths`），之后通过 `AgentBridge::auditEventLogged` 实时追加；
  Review 仍只展示本轮结果，二者分离。

P2 open_document（12-07）：

- Edit 档位；只接受 `csdRoot` 内的 `.csd`，相对路径按 `csdRoot` 解析；工程外返回
  `OUT_OF_SCOPE`，不存在返回 `NOT_FOUND`。宿主以无对话框路径打开/切换标签，返回
  稳定 `docId`；属于副作用，不计入撤销。

P2 set_preview_device（12-07）：

- Edit 档位，`PreviewConfigure` 效果；按设备名切换编辑器适配预览，不修改文档、
  不进撤销栈；未知设备返回 `INVALID_ARGS`，结果附带最新 `previewState()`。

P2 verify_workspace_resources（12-07）：

- 只读工具，复用 `auditWorkspaceResources` 扫描工作区内的 `.csd` / `.csi` 引用；
  `docIds` 限定已打开文档、`dir` 限定 `csdRoot` 下的源文件、`limit` 限制返回条数；
  返回 `issues[]`、`totalIssues`、`truncated` 与扫描计数，结果中的文件路径转成
  工程相对路径。

P2 时间轴预览控制（12-07）：

- `set_timeline_frame`（`TimelineControl`，Edit）：跳到活动文档动画的指定帧；无动画
  或空轨道返回 `UNSUPPORTED`，帧越界返回 `INVALID_ARGS`。跳帧会先停播放，不修改
  文档、不进撤销栈。
- `play_timeline`（`TimelineControl`，Edit）：`playing=true` 从当前帧开始播放
  （已在末尾则回到起点），`false` 暂停；同样不修改文档。两者结果都附带最新
  `previewState()`（`timelineFrame` / `timelinePlaying`）。

P2 set_scale9（12-07）：

- Edit 档位，`SceneWrite` + `NodePropertyWrite`。先经宿主 `resolveSpriteSize` 解析
  散图/图集帧的真实像素尺寸，再校验 `left+right < 宽` 与 `top+bottom < 高`；越界
  返回 `INVALID_ARGS`，无可用图片返回 `NOT_FOUND`。
- Button 取 `NormalFileData`（空时回退 `PressedFileData`），其余节点取 `FileData`。
  写入 `Scale9Enable`、`LeftEage`/`RightEage`/`TopEage`/`BottomEage`、
  `Scale9OriginX/Y`、`Scale9Width/Height`，与检视器保持一致；同值 no-op，写入失败
  回退本轮已应用属性。`enabled=false` 仅关闭开关并保留原有边距。

P2 set_node_visible（12-07）：

- Edit 档位，`SceneWrite` + `NodePropertyWrite`，写节点 `VisibleForFrame` 属性；
  与 `set_node_alpha` 相同：同值 no-op、按轮撤销，Review 记录 `visible` 的
  before/after。隐藏节点不影响其子节点数据，只是运行时/画布不渲染。

验收：

- 自然语言完成“新建按钮并设置位置/文本/资源”。
- Review 能定位到节点和属性；撤销本轮恢复原文。
- 人工修改后撤销返回冲突且不破坏文档。

### P2：领域工作流与验证

目标：覆盖 CSD Studio 的主要生产场景。

交付：

- 时间轴工具、图集/资源工具、Lint、CSB/JSON 导出、适配预览 bounds、截图。
- Skill 清单与 4~6 个内置 Skill。
- Activity 时间线、会话持久化。
- 批量读写与分页。

验收：

- “按文字描述/已有资源重建一个界面”的可验证闭环：读资源 → 建节点 → 绑图集 → 布局 → 预览截图 → Lint → 导出。
- 导出失败/资源缺失能给出明确错误与修复建议，不静默处理。
- 设计图输入与视觉生成放到 P3，不纳入 P2 验收。
- 该闭环已由 `test_agent_bridge` 的单轮 Full 档位用例自动化覆盖（含 Review 顺序与整轮撤销）。

### P3：产品化

目标：打磨体验与可维护性。

交付：

- 内置 Agent（SDK/API）可选；或继续完善 CLI 集成。
- Review 细粒度撤销、冲突解决 UI。
- 设计图 → UI、图集自动建议、动画生成等高级工作流。
- 性能优化、上下文压缩、成本控制、跨平台适配。

P3 进度（12-07）：文件级冲突解决 UI 已落地——用户保存/全部保存/关闭前保存时若
检测到磁盘外部修改，弹出「重新加载（丢弃修改）/ 覆盖保存 / 取消」，重新加载会
刷新标签、Lint 与视图；Agent 侧仍直接返回 `EXTERNAL_CHANGE`，不进入覆盖流程。

P3 进度（12-07）续：Review 细粒度撤销——多文档轮次可按文档撤销单份变更
（`AgentBridge::undoDocument`），其余文档保持原样；已撤销文档从「撤销本轮」
的待处理集合中剔除，全部撤销后状态明确；Review 面板按当前选中项提供
「撤销选中文档」。仍沿用轮次撤销的安全规则：该文档在本轮之后又有用户编辑、
已关闭或已重新加载时拒绝并给出原因。

P3 进度（12-07）续二：内置 Agent 可选运行方式——会话面板新增「运行方式」，
可在 Claude Code CLI（默认，MCP 回环）与内置 Agent 之间切换。内置运行时
（`BuiltinAgent`）直接调用 Anthropic Messages API（默认 `claude-opus-5-5`，
流式 SSE，`fallbacks: default`），在 App 内执行同一条工具循环：工具定义由
`ToolRegistry` 按档位生成，调用经 `AgentBridge::callToolForTurn` 复用权限检查、
审计与 Review，系统提示复用 MCP initialize 的角色说明与 Skill 索引。API Key
只从环境变量 `ANTHROPIC_API_KEY` 或面板输入读取，不写入磁盘。内置模式会把
本轮请求与工具结果（含截图）发送到 Anthropic API；CLI 模式行为不变。协议解析、
分块 SSE、工具循环上限、取消、HTTP 错误与缓冲式非流式响应均由
`test_builtin_agent` 覆盖。

P3 进度（12-08）续三：内置 Agent 多轮对话与用量/成本——同一会话内跨轮保留 Messages API
历史，下一条用户消息追加在上次成功轮次之后；失败、取消或 max_tokens 截断的轮次回滚到
上一次成功历史，不会把半截 `tool_use`（没有对应 `tool_result`）留给下一轮。会话页的
「重新开始」清空历史并重置会话用量。每次 API 响应解析 `usage`（输入 / 输出 / 缓存读 /
缓存写），按内置模型价格表估算本轮与会话费用并实时显示在「用量」行；模型不在价格表时
只显示 token、明确标注费用不可估算。请求前按预算（默认 200k tokens，可配置）估算消息
体积，超出时按整轮丢弃最早的对话、始终保留正在发送的轮次，并在日志与对话页提示裁剪。
历史中的截图不随轮次累积：每次请求前把当前轮次之外的 `image` block 替换为文字说明，
仅保留本轮截图；请求体再按字节上限（默认 24 MB，低于 API 约 32 MB 的上限）兜底，
仍超限时从最旧的截图开始省略，若无截图可省略则以 `REQUEST_TOO_LARGE` 明确失败。
结束会话（关闭面板或点「结束会话」）会同时清空内置对话历史与会话用量。
CLI 模式仍为每轮独立进程，不保留历史。`test_builtin_agent` 新增跨轮历史、取消回滚、
预算裁剪、用量累计、价格估算、旧截图清理与请求体超限用例。

P3 进度（12-08）续四：稳定性与成本——内置 Agent 对 408 / 429 / 5xx 与网络错误做
指数退避重试（默认 2 次，1s 起、单次上限 30s）；一旦已向用户展示流式文本就不再重试，
避免重复文本；每次重试写入会话日志与对话页。请求启用 prompt caching：工具列表最后
一项、system 与最后一条消息各加一个 `ephemeral` 断点（共 3 个，低于 API 的 4 个上限），
断点只加在请求副本上，历史不会累积；`usage` 中的缓存读写已计入用量与费用显示。
`test_builtin_agent` 覆盖瞬时错误重试、重试耗尽、已展示文本不重试与缓存开关。

P3 进度（12-08）续五：重试与缓存的健壮性补齐——失败或被重试的请求只要服务端已上报
`usage`（如 `message_start` 之后断开）就结算 token 与费用，取消与失败路径同样结算，
不再静默丢弃已计费用量。429 响应带 `Retry-After` 时优先采用服务端等待时间
（限幅 0–60s），未带时才走客户端指数退避。工具循环里的每次请求各自拥有重试预算，
前一请求的重试次数不会挤占后续请求。200 响应中途以 `error` 事件返回的
`overloaded_error` / `rate_limit_error` / `api_error` / `timeout_error` 同样按瞬时
错误重试（已展示文本时仍直接失败）。若 400 的报错信息指向缓存策略（`cache_control` /
prompt caching 等），自动关闭本轮会话的 prompt caching 并立即重试一次，之后保持关闭，
日志与对话页提示，关闭前不消耗重试预算。`test_builtin_agent` 新增网络错误重试、
`Retry-After` 覆盖退避、逐请求重试预算、失败请求用量结算与缓存策略回退用例，
并覆盖流式 `error` 事件的重试与不可重试类型。

P3 进度（12-08）续六：用户图片附件——内置 Agent 支持把设计稿/参考图随本轮指令一起
发送。内置模式设置区新增「图片附件」行：「添加图片…」「粘贴图片」「清除图片」，也可在
指令框内直接 Cmd/Ctrl+V 粘贴剪贴板图片；最多 4 张，加载时按最长边 2000px 等比缩放，
带透明通道转 PNG、其余转 JPEG，超过 3 MB 时继续缩小重编码，压缩后仍超限则拒绝并提示。
图片以 `image` block 放在本轮 user 消息的文本之前（先图后文），仅当前轮保留；后续轮次
与工具截图一样被替换为文字说明，请求体字节上限兜底同样适用。该行只在「内置 Agent」模式
显示（CLI 不接收图片输入），Agent 运行期间禁用；切换 CLI 后发送时忽略已选图片并记录
日志。（续二十五修正：CLI 改为把附件暂存为临时文件、由 `read_asset_image` 读取，附件行
现已对两种运行方式显示，不再忽略图片。）图片编码在 UI 层完成，`BuiltinAgent` 只接收已编码字节（保持 Core/Network 依赖
可离线测试）。`test_builtin_agent` 新增图片附件请求形状、纯图片指令、跨轮裁剪与超大
附件说明用例。

P3 进度（12-08）续七：失败后手动重试——启动失败或轮次失败后，会话页的「重试本轮」
按钮启用；面板保存该轮实际发送的指令与附件快照，重放时恢复指令框内容并作为新的轮次
重新 `beginTurn`（CLI 与内置模式都适用；续二十五后 CLI 附件会按快照重新暂存）。成功结束一轮、结束
会话或关闭面板都会清空快照，避免误重放旧请求；若用户已改过指令框，重试会恢复失败
轮次的指令并在日志中说明（想用新内容可点「启动 Agent」）。对应设计 §12.1「不自动重试，
提供重试按钮」。

P3 进度（12-08）续八：API Key 安全存储——新增 `AgentKeyStore`，macOS 上使用 Security
框架把内置 Agent 的 API Key 存为 generic-password 钥匙串条目（service
`csdstudio.agent`、account `anthropic-api-key`）；面板新增「记住密钥（钥匙串）」
勾选项，打开面板时自动读回填入并勾选，启动内置 Agent 时保存或更新，取消勾选立即
删除条目。未接入安全存储的平台（当前为 Windows/Linux）禁用该选项并提示密钥只保存在
内存或 `ANTHROPIC_API_KEY` 中，不回退到明文配置文件。读取失败（无条目/钥匙串拒绝）
时按原有环境变量路径工作。

P3 进度（12-08）续九：会话面板可读性与 CLI 模型选择——指令框从单行 `QLineEdit`
换成约四行的 `QPlainTextEdit`，宽度占满对话框、高度随窗口伸缩：回车发送本轮，
Shift+回车（及 Cmd/Ctrl+回车）插入换行，附件粘贴仍走同一事件过滤器。发送按钮与输入区
底部对齐，避免长指令只能看到一小截（当时仍是独立对话框，默认 1000×760；改为停靠面板
后见续十一，尺寸由停靠窗与记忆布局决定）。
CLI 模式新增「CLI 模型」可编辑下拉框：默认项不传 `--model`、完全沿用 `claude`
自身配置，另提供 `opus` / `sonnet` / `haiku` 别名，也可直接输入完整模型 ID；
选择结果在每次启动时通过新增的 `AgentLauncher::setModel()` 固定到该轮，
`argumentsFor(configPath, prompt, model)` 在模型为空时不生成 `--model`，
并始终把指令保持为最后一个位置参数。启动后读取 `system/init` 事件的 `model` 字段，
显示在「本次模型」行、事件日志与对话页系统行，作为 CLI 实际解析到的模型；
CLI 未上报时回退显示面板所选值，两者都为空则标注「CLI 默认（未报告）」。
内置模式的模型仍由「模型」输入框控制，两种模式的设置区互斥显隐。
`test_agent_launcher` 新增 `argumentsFor` 用例，覆盖不传、传别名、传空白三种情况
（含「指令始终为最后一个参数」断言）。

P3 进度（12-08）续十：CLI 模型清单来自 CLI 自身配置——代理场景下 CLI 的模型名是
`codex/gpt-6.1-sol`、`auto/claude-opus-5-5[1m]` 这类 provider 前缀或路由组 ID，
内置的 `opus`/`sonnet`/`haiku` 别名既列不全也不对应。新增
`AgentLauncher::readCliModelCatalog()`：读取 `$CLAUDE_CONFIG_DIR/settings.json`
（未设置时为 `~/.claude/settings.json`）的 `model`（CLI 配置默认）、
`modelPicker.options`（用户自己的模型清单：label / model / description）与
`env.ANTHROPIC_BASE_URL`（代理地址）；缺失或 JSON 损坏时返回 `found=false` 并给出
查找路径，不抛异常。会话面板的「CLI 模型」下拉据此重建：首项固定为
`CLI 默认 · <settings.json 的 model>`（itemData 为空，选中时不传 `--model`），
其后按配置顺序列出各模型，标签过长由固定最小宽度与提示承载。面板每次显示时重新
读取，用户已选的模型在刷新后保留（按 itemData 匹配，自由输入的 ID 用编辑框文本）；
下拉提示里写明配置来源与代理地址。「本次模型」行在启动前显示 CLI 配置默认，启动后
改为 `system/init` 回报的实际模型，若与请求值不同则附注「（请求 …）」。
`test_agent_launcher` 新增配置解析用例，覆盖默认模型、代理地址、重复/空模型 ID、
缺失文件与损坏 JSON。

P3 进度（12-08）续十一：会话面板改为可停靠面板——`AgentSessionDialog` 从 `QDialog`
改为普通 `QWidget`（类名保留），由 `MainWindow` 放进 `Dock_Agent` 停靠窗，默认在
「属性」右侧水平分栏（`splitDockWidget`，属性 385 / Agent 520），因此可以像其他面板
一样拖拽到任意停靠区、与「属性」合并成标签页、双击标题栏浮动成独立窗口随意移动，
并随 `saveState` / `restoreState` 记忆位置（含浮动状态）。停靠窗在 `setupDockPanels`
中随其他面板一起创建并默认隐藏，面板与桥接仍在首次使用时惰性构建：`视图` 菜单新增
其 `toggleViewAction`，工具菜单入口改为「Agent 会话面板…」；显示停靠窗时若尚未启用
Agent（`agent/enabled`）则直接隐藏，不会未经确认启动回环 MCP 服务。隐藏或关闭停靠窗
通过 `MainWindow::eventFilter` 调用面板新增的 `endSession()`，结束轮次、回收 CLI 子
进程与临时配置；`closeEvent` 与析构同样先结束会话再停桥接。窗口布局预设
（`detachAllDocks`）刻意不包含 Agent 停靠窗，避免预设把用户摆放的位置重置或把隐藏的
面板显出来。

P3 进度（12-08）续十二：面板文案精简——顶部说明由四行压成一行「Agent 仅通过注册工具
操作编辑器，无 Shell / 文件工具。」，运行方式差异、停靠/浮动方式与关闭即结束会话等
细节移入其 tooltip；删除内置模式里与顶部重复的说明行。状态行统一为
「<运行方式>运行中 / 就绪 / 异常 / 未启动 · <档位>」，「写入可整轮撤销」「token 仅本轮
有效」移到状态行 tooltip。指令框预填改为「总结当前工程，不要修改任何内容。」，占位符
改为「输入指令，回车发送，Shift+回车换行」；权限档位、运行方式、CLI 模型、API Key、
记住密钥、用量、图片附件、撤销选中文档、发送与重试等 tooltip 均缩短为一句。Review
状态文案改为「进行中 · 暂无改动 / 结束后可撤销」「本轮无改动」「已全部撤销」
「可整轮撤销」等短语。兜底命令行在内置模式与未启动时直接隐藏，不再显示解释性占位
文字；强制回滚的双重确认文案保持原样（涉及不可撤销的数据丢弃，不做精简）。
面板底部「关闭」按钮改为关闭承载它的 `QDockWidget`（沿父链查找），而不是只隐藏自身
widget 留下空停靠窗；关闭后由 `MainWindow::eventFilter` 结束会话，`视图` 菜单可重新
打开。

P3 进度（12-08）续十三：CLI 多轮会话——CLI 模式此前每轮独立进程、没有上下文。现在
一轮成功结束后，面板记录 init 事件回报的 session id，下一轮启动时通过
`AgentLauncher::setResumeSessionId()` 以 `--resume <id>` 延续 CLI 侧对话
（`argumentsFor` 新增第四参，为空时不生成该参数）。按 §12.1 的 resume 风险要求，
每轮仍传入当前轮新生成的 `--mcp-config`（新端口、新 token）：实测 CLI 2.1.339 在
resume 时以命令行 MCP 配置为准，init 事件回报 `csdstudio=connected`，两轮端到端
验证第二轮能答出第一轮记住的内容。延续状态只在干净结束时建立：轮次失败、进程崩溃 /
认证失败（`reportAgentError`）、取消（`reportCanceled`）、「重新开始」、结束会话、
切换权限档位都会清空，下一轮开新会话，避免 resume 进半截写入的存储会话。「重试本轮」
沿用失败前的延续状态（失败轮未建立延续，因此重试即新会话）。启动日志与对话页系统行
标注「延续会话 <id 前 8 位>」。`test_agent_launcher` 新增 `--resume` 参数形状断言
（与 `--model` 组合、空白不生成、指令仍为最后参数）与两轮生命周期用例：第二轮必须
携带第一轮的 session id 与当前轮配置路径，且不得出现旧配置路径。

P3 进度（12-08）续十四：CLI 环境自检——新增 `AgentEnvCheck`（Core/Network，可独立
测试），面板 CLI 设置区增加「环境自检」按钮与结果摘要行。顺序检查六项：可执行文件
（与真实启动同一套发现规则，含 `CSDSTUDIO_CLAUDE_EXECUTABLE` 覆盖）、`claude
--version`（10 秒超时强杀，超时与退出码分开报告）、settings.json（复用
`readCliModelCatalog`，缺失/损坏为 WARN 并跳过依赖项）、默认模型、modelPicker 清单
数量、代理连通（配置了 `ANTHROPIC_BASE_URL` 时做裸 TCP 连接，3 秒超时；不发请求、
不带凭据，未配置代理报「直连」）。结果逐项写入日志（OK/WARN/FAIL），摘要行显示
「全部通过 / 通过（N 项提醒）/ N 项异常」，完成后刷新模型下拉。自检不发起对话、
不启动 MCP 服务；结束会话时取消进行中的自检（取消也恰好回报一次，剩余项标已跳过）。
`AgentLauncher::childEnvironment` 由匿名命名空间提升为公开静态方法，版本探针与
真实启动共用同一份最小环境（PATH 补 Node、回环免代理）。`test_agent_env_check`
覆盖健康配置（含凭据不出现在报告）、死代理、缺失/损坏配置、版本超时强杀、取消
单次回报；真实 CLI 探针验证六项全过（2.1.339、44 个模型、代理 3425 可连接）。

P3 进度（12-08）续十五：会话记录持久化——对话 transcript 与 Review 结果此前只存在于
面板内存，关掉即丢。现在与审计同目录保存（`sessions/<id>/`）：`transcript.jsonl`
记录用户消息 / Agent 文本 / 系统行 / 工具卡片（含 OK/FAIL、摘要、耗时），
`review-<turnId>.json` 保存每轮结束时的权威 TurnReview 快照（状态、耗时、工具调用、
节点变更）。面板在每个 transcript 变化点整文件重写快照（内容小、重写不会与视图
错位），回合结束时写 Review 快照；两种运行方式共用同一套写入路径。工具输入只落
与实时卡片相同的 240 字预览，base64 图片等大字段不进磁盘。面板新增「历史会话…」
按钮：列出有 transcript 的最近 5 个会话（带首条指令摘要），选择后只读回放对话、
Review 快照与 Activity（不混入实时事件），隐藏按钮置灰；发送新指令即退出回放、回到
实时会话。回放用私有 key 重建卡片，避免跨轮重复 callId 互相结算；保存时未结束的
调用回放为失败而不是永远「运行中」。`test_agent_conversation_view` 补导出/读取/
回放往返、大字段不落盘、重复 callId、快照往返与 turnId 消毒、会话列表顺序用例；
真实面板探针跑通两轮持久化、回放与回放后继续对话。

P3 进度（12-08）续十六：设计图 → UI 工作流——新增第 7 个内置 Skill
`csd-design-to-ui`（manifest revision 2）：先描述附图结构再动手；前置读文档 / 预览
设备 / 资源清单；按「看 → 搭 → 拍 → 修」执行（先容器后内容、坐标父空间、字号按比例、
素材缺失用占位色块）；`capture_viewport` 对照附图，最多两轮修正；最后 `run_lint` 并
汇报节点 ID、资源与无法还原部分；同一属性最多连改两次、STALE 重读后只重试一次。
面板内置模式新增「设计图」行与「按设计图生成 UI」按钮：无附图时先打开图片选择器；
已有自定义指令时确认后才替换；模板带目标文档（`activeDocId`，无文档时「当前活动文档」）、
附图张数、Skill 引用与自查/汇报要求（`designToUiPromptTemplate`，纯函数可测）。
`test_agent_bridge` 断言 7 个 Skill 全部可用、initialize 索引包含新 Skill、模板内容
（文档回退、张数、验证步骤）；真实面板探针验证按钮随运行方式显隐、粘贴图片后一键
填入模板。顺带修复打包遗漏：macOS / Windows 打包脚本此前没有把
`packaging/agent/skills` 复制进产物，开发环境能找到 Skill 而发行版一个都没有；现在
分别复制到 `Contents/Resources/agent/skills` 与 `<app>/agent/skills`。

P3 进度（12-08）续十七：CLI 真流式输出——启动参数加入
`--include-partial-messages`，CLI 把接口的 SSE 帧以 `stream_event` 包装逐个转发。
`AgentStreamParser` 只把 `content_block_delta` 中的 `text_delta` 转成新的
`AssistantTextDelta` 事件（思考增量 `thinking_delta`、工具入参 `input_json_delta`
保持不可见），聚合后的 `assistant` 事件仍照常送达。`AgentConversationView` 新增
`appendAssistantDelta` / `finishAssistantText`：增量共用同一个气泡原地增长，
最终消息到达时用权威文本替换该气泡（含首尾空白归一），不会出现“流式一份 + 完整
一份”的重复；工具卡片、系统行、用户消息会结束当前流，避免下一段增量接在旧气泡后面；
纯空白首包不创建空气泡。逐字增量不写日志、不重写 `transcript.jsonl`，只有最终文本、
卡片与回合结束持久化。`test_agent_stream_parser` 覆盖增量拼接与思考过滤，
`test_agent_conversation_view` 覆盖气泡合并/替换/分隔/空白首包，
`test_agent_launcher` 断言参数并新增假 CLI 增量顺序用例；真实 CLI 探针（代理模型）
观察到 156 个 1–3 字增量在约 20 秒内陆续到达，最终文本与拼接结果一致。

P3 进度（12-08）续十八：CLI 用量与费用显示——`result` 事件里的 `usage`
（输入 / 输出 / 缓存读 / 缓存写）与 `total_cost_usd` 解析进 `AgentEvent`，
`AgentLauncher` 新增 `turnUsage` 信号（未上报字段保留 -1，代理不报价时不显示费用）。
CLI 表单新增「用量」行：本轮 token、非零缓存与美元估算，并按会话累计（每个 CLI
进程只覆盖一轮）；回合结束日志同步写一行「用量 · 输入 … / 输出 … · 费用 $…」，
重新开始 / 结束会话时清零。`test_agent_stream_parser` 覆盖有/无 usage 两种 result，
`test_agent_launcher` 断言信号值与假 CLI 往返；真实代理 CLI 的输出已确认包含
`total_cost_usd` 与四类 token 字段，假 CLI 探针验证了从解析到 `turnUsage` 信号的
完整链路。

P3 进度（12-08）续十九：跨重启继续会话——每个会话目录新增
`session-meta.json`（`runMode` / `cliSessionId` / `model` / `profile` /
`projectRoot` / `updatedAt`）。回合结束时写入；失败、取消、切档位时写入空
`cliSessionId`，表示这条对话不可自动续。面板创建时
`resumableCliConversation` 只认本项目最新有条目的会话（更新的内置会话会阻断
回退到更旧的 CLI 会话），恢复其 transcript 并设好 `launcher --resume`，发送即
延续原 CLI 对话；新回合的审计目录继续保存合并后的 transcript，并把新的 CLI
session id 写进 meta。显式「重新开始 / 结束会话」删除 meta（下次启动不再恢复），
隐藏面板或退出应用则保留。`test_agent_conversation_view` 覆盖 meta 往返、项目隔离、
新建内置会话阻断回退与删除；真实面板探针验证恢复 transcript、发送时带
`--resume <旧 id>`、新 session id 落盘，以及「结束会话」后不再可续。

内置运行时同样支持跨重启继续：回合成功结束时把 Messages API 历史原子写入会话
目录的 `conversation.json`，`canResumeSession()` 按 `runMode` 分别要求 CLI session
id 或这份文件；恢复时校验条目并归一成 block 数组，坏文件退回只读回看，同时把
保存的 token/费用作为 `BuiltinAgent` 的起始值继续累加。「结束会话」删除
`conversation.json`，transcript 保留供回看。

P3 进度（12-08）续二十：设计图读取与档位记忆——新增只读工具
`read_asset_image`（PNG/JPEG），把工程内图片作为 MCP image content 返回，CLI 模式
也能「看」设计稿；超过 `maxEdge`（默认 1600）按比例缩放，编码超过 4 MB 继续降档，
超大图解码时先限制到 4096 内，路径经规范化后必须落在 csd/res 根内。
`get_resources` 的 `path` 改为统一相对资源根（此前带 `dir` 时省略了目录前缀），
结果可直接回传给 `read_asset_image`。权限档位写入 `QSettings`（`agent/profile`），
重启后保留上次选择。（续二十二修正：切档位仍需新建 CLI 会话。）
`csd-design-to-ui` Skill 升到 revision 2：前置检查加入「get_resources 定位 →
read_asset_image 看图」和「工具列表没有写工具时先请用户切到可编辑」，manifest
revision 3 增补 `read_asset_image`。`test_agent_bridge` 断言 20 个只读工具、
图片缩放/图像内容/根外路径/非图片后缀/缺失文件与 `get_resources` 根相对路径。

P3 进度（12-08）续二十一：工具卡默认折叠——工具调用卡片的参数与结果预览属于
分析细节，此前一直展开，真实回合里几行原始 JSON 就把对话刷满。现在卡片头部是
可点开的 `QToolButton`（`▸ 工具名` / `▾ 工具名`），参数与结果预览放在
`toolDetails` 容器里默认隐藏；展开后左侧缩进一级，状态（运行中 / OK · ms / 失败）
始终留在头部。回放与实时卡片一致，都从折叠开始，不持久化展开状态。
`test_agent_conversation_view` 断言默认折叠、点击展开、再次点击收起与开关状态。

P3 进度（12-08）续二十二：工具集指纹与续接守卫——真实会话证明「切档位保留 CLI
会话」（续二十）不可行：`--resume` 复用一个工具列表已变化的 Claude Code 会话时，
CLI 会在会话中途发出 `deferred_tools_delta`，通过 API beta 动态增删工具定义；代理
模型只拿到工具名、拿不到定义（`toolSearchAbsent: true`），于是开了可编辑档位却仍
只能读。同一会话后续「继续」也沿用已写入存储记录的错误工具集，持续失败。修复：
`turn` 成功时把当前档位 `toolsJson()` 的 SHA-256 写入面板状态与
`session-meta.json` 的 `toolFingerprint`；只有指纹一致才 `--resume`，否则回放
transcript 但下一轮新建 CLI 会话（面板记录保留），并提示「权限档位或工具集已变化」。
切档位立即清空 resume id 与指纹；失败 / 取消 / 重新开始 / 结束会话同样清空。
这同时覆盖未来应用升级增删工具后旧会话不可续的情形。旧版本 meta 没有
`toolFingerprint`，一律按不兼容处理——用户当前卡住的会话在升级后首轮即新建会话。
`test_agent_conversation_view` 覆盖指纹随 meta 往返。

P3 进度（12-08）续二十三：合图工具与 Skill——Agent 之前只能读取图集帧，不能把散图
打成图集。新增 `pack_atlas`（`AtlasWrite` 效果，可编辑档位起）：`AtlasAuthoring`
校验 `csiPath`（cocosstudio 根内、必须 `.csi`）与每张 `images`（资源根内、必须存在），
新建时写入 `.csi` 模板，按需替换图集列表/边长/格式/间隔/旋转/裁剪，再通过
`AtlasExporter` 输出 res 下的 png/jpg + plist；路径越界、缺图、输出冲突分别返回
`OUT_OF_SCOPE` / `NOT_FOUND` / `CONFLICT`。写文件前先校验全部输入，避免留下半成品
`.csi`。宿主（`MainWindow::packAgentAtlas`）先刷新已打开的图集编辑器，生成后清理
资源缓存、刷新资源面板并重载同路径编辑器。新增 `csd-atlas-packing` Skill（manifest
revision 4），`csd-design-to-ui` 升 revision 3 指向它，导出 Skill 说明合图不在其范围。
`test_agent_bridge` 覆盖新建、重打包、读回帧、`overwrite=false`、越界与缺图。
`csd-atlas-and-resources` 升 revision 2，只负责绑定、把合图指向新 Skill。

P3 进度（12-08）续二十四：新建文档工具——设计图工作流此前只能在已有 `.csd` 里搭界面，
没有现成文档时用户必须先手工新建。新增 `create_document`（`DocumentOpen` +
`DocumentSave` 效果，可编辑档位起）：`MainWindow::createAgentDocument` 复用
`core::makeCsdTemplate`（scene / layer / node），路径必须落在 csdRoot 内且父目录存在，
已存在返回 `CONFLICT` 且绝不覆盖；默认写入后立即打开并返回 docId，打开失败会删除刚写的
文件，避免留下用户看不见的孤儿文档。`csd-design-to-ui` 升 revision 4，前置检查写明
「没有合适文档时先 create_document 新建 scene」，一键设计图模板同步加上该提示。
同时「按设计图生成 UI」按钮移到通用表单：内置模式使用图片附件，CLI 模式弹窗填写
工程内图片路径，模板改为指导 `read_asset_image` 查看后再搭建。
`test_agent_bridge` 覆盖新建、打开开关、重复路径冲突、非法 kind 与缺少 filePath。

P3 进度（12-08）续二十五：CLI 图片附件——CLI 进程无法随指令接收 image block，此前
粘贴设计稿只在「内置 Agent」模式生效。现在两种运行方式共用「图片附件」行（同一套
4 张 / 2000px / 3 MB 限制）：CLI 发送前把已编码图片写入应用自有的临时目录
`<temp>/csdstudio-agent-images`（`AgentPromptImages`，每次暂存先清掉上一轮
`img-*` 文件、权限 0600），再在指令末尾追加「附图」编号与绝对路径；`read_asset_image`
通过 `AgentHost::extraImageRoots()` 只额外允许这一个目录，工程外其它路径仍返回
`OUT_OF_SCOPE`。纯图片指令在 CLI 下也允许（指令只剩附图说明）。「按设计图生成 UI」
在有附件时直接用附件（模板提示「路径见本轮末尾」），无附件时才询问工程内图片路径；
「重试本轮」会按保存的附件快照重新暂存。`test_agent_bridge` 覆盖暂存读图、
上一轮文件清理、目录外临时文件拒绝与 CLI 模板文案。

P3 进度（12-08）续二十六：面板 UI 重做——原布局把端点、token、配置、附件等十来个
设置行全部铺在会话上方，像一个调试表单。现在拆成：顶部状态卡（标题 + 彩色状态点 +
运行方式/权限）、默认收起的「设置」折叠区（MCP 详情 / CLI 模型与用量 / 内置 API Key /
环境自检 / 兜底命令）、标签页（会话 / Review / Activity / 上下文 / 日志，标签宽度
自适应，不再出现滚动箭头）、输入卡片（附件工具条 + 停止/重试/发送，发送在无内容时
禁用）、底部轻量操作区（历史会话 / 重新开始 / 复制命令 / 结束会话 / 关闭）。会话
为空时显示引导页和三个起始建议（点击只填入输入框）。面板添加局部 QSS：主色发送键、
透明次级按钮、卡片背景与细滚动条；「运行方式/权限」常驻可见，技术细节收进设置。
新增 `--smoke-agent` 冒烟截图（只截 Agent 面板、跳过恢复历史会话），便于以后做
UI 回归截图。

P3 进度（12-08）续二十七：模型选择与 token 控制——模型下拉从「设置」移到输入卡片底部、
紧邻发送按钮（主流 Agent 产品的常见位置），CLI 与内置各一个、按运行方式切换，选择写
QSettings 跨启动保留（运行方式也一并记住）；内置模型预设带费用提示（Sonnet 推荐 /
Opus 最强 / Haiku 最省 / Fable 长上下文），仍可手填代理模型 ID；运行中「停止」替换
「发送」，失败后才出现「重试」；标题右侧新增「本轮 入 / 出 · $费用」徽标。降 token
措施：MCP `structuredContent` 统一加 40k 字符上限，超限返回
摘要 + 开头片段 + 分页提示（此前大 UI 的 `get_hierarchy` 可把数十万字符整包转给
模型）；`get_hierarchy` 单次最多 300 个节点并附分页 warning；内置 Agent 单条工具结果
上限 60k→40k 字符；内置「上下文预算」下拉（64k / 128k / 200k，默认 128k，替代写死的
200k）。`test_agent_bridge` 覆盖超限 payload 的截断与未超限时的原样返回。

P3 进度（12-08）续二十八：附件交互重做——附件工具条新增「截图」（当前视口，隐藏选中框/
网格，经 `AgentHost::captureViewport`）；面板整体接收拖放，资源面板拖出的图片（自定义
resource-path MIME）和 Finder/浏览器拖入的 `text/uri-list` 都会转为附件，最多 4 张；
指令框的 viewport 也装了事件过滤器，拖到输入框上同样生效，非图片拖放仍交给编辑器
默认处理。附件不再只显示文件名，而是在指令框上方渲染 88×88 缩略图，每张带 × 单独
移除，点击缩略图用应用内图片查看器打开原图（可缩放/平移）；「清除」仍可一次清空。`--smoke-agent-image <path>` 在冒烟截图前向面板发送
一次资源拖放事件，用于回归拖放与缩略图布局。

P3 进度（12-08）续二十九：会话 Markdown 渲染——两种运行方式输出的都是 Markdown，
此前对话页用纯文本 `QLabel` 显示，`**`、列表符和代码围栏原样出现。现在助手消息改用
`QTextDocument::setMarkdown`（GitHub 方言）转成富文本再交给 `QLabel`，标题 / 列表 /
粗体 / 行内代码 / 代码块 / 表格都能正常显示；用户消息仍是纯文本，避免把用户输入
里的 `*`、`<b>` 当成标记。CommonMark 会把单换行压成空格，这里在代码围栏与表格之外
为软换行补硬换行标记，保证「错误：… / 位置：… / 建议：…」逐行显示。流式增量每包
重新渲染整段 Markdown（未闭合的围栏也能正确显示），最终聚合文本到达时再以它为准；
气泡同时保留原始 Markdown，右键「复制全文」复制原文而不是 HTML。`test_agent_conversation_view`
覆盖粗体 / 围栏 / 单换行 / 用户纯文本 / HTML 转义 / 流式渲染与复制动作。

P3 进度（12-08）续三十：工具截图内联——`capture_viewport` 与 `read_asset_image`
返回的图片此前在会话视图只有一行 `[image image/png, ~N KB base64]` 摘要，用户要
看截图还得自己重新截。现在 `AgentStreamParser` 在解析 user/tool_result 时把 image
block 解成 `ToolImage`（兼容 CLI 回显的 `source` 形状与代理的扁平形状，单张 8 MB /
单事件 16 MB 上限），`AgentEvent` 新增 `images`；`AgentLauncher` 与内置运行时的
`toolCallFinished` 信号把图片一并送给面板，`AgentConversationView::finishToolCall`
在卡片头下方直接渲染 88×88 缩略图（不藏进可折叠详情，保证一眼能看到），点击用
应用内图片查看器打开原图，缓存键为「工具名 + SHA-1 前 12 位」。图片字节不落盘：
transcript 条目只写 `hasImage: true`，回放时卡片显示「图片未随会话保存（仅保留摘要）」，
重新保存仍保留该标记。`test_agent_stream_parser` 断言解码出的字节与摘要不泄漏
base64，`test_agent_conversation_view` 断言缩略图存在、transcript 不含图片字节、
回放不伪造图片并显示占位。

P3 进度（12-09）续三十一：历史会话继续——此前「历史会话」只能只读回看，
跨重启也只自动恢复最新一场 CLI 会话。现在列表与恢复扫描都按工程 tag 前缀过滤
（此前会把共用审计根目录下其他工程的会话也列出来，还可能挤掉本工程的最近记录）；
选中可继续的 CLI 会话后可在「继续此会话 / 仅回看 / 取消」中决定，继续会恢复
transcript、按 `canResumeSession` 校验工程与工具集指纹，并经 `--resume` 接续原
对话；工具集或权限档位变化、会话 id 为空、或无 `session-meta.json` 的旧记录只
提供只读回看，并在列表里标注原因。用量（输入/输出/缓存/费用）随
`session-meta.json` 持久化，自动恢复与手动继续都会显示上次会话累计值，下一次
回合在其上累加；最近一轮的 Review 快照在继续后保持只读展示，直到用户实际发送
下一轮指令（仅准备轮次不会清掉快照）。
内置运行时的用量也一并写进 meta，便于会话记录完整。`test_agent_conversation_view`
覆盖工程前缀过滤、`canResumeSession` 的工程/指纹/会话 id 分支与用量 meta 往返。

P3 进度（12-09）续三十二：会话导出——面板底部新增「导出会话」，可把当前、
历史回放或恢复中的会话导出为 Markdown：头部包含会话 id、工程、时间、运行方式、
模型、权限与 token/费用；正文按用户 / Agent / 系统行 / 工具调用展开，工具调用
保留 OK/失败、耗时、参数与结果预览，未结束调用标「未完成」，截图标记「未随会话
保存」；末尾附 Review 快照（节点属性 before → after、工具调用结果）。导出逻辑
放在 `AgentSessionExport`（纯文本，可单测），回放时读取磁盘 transcript 而不是
面板里的回放提示行；`AgentTranscriptStore::loadLatestReview` 统一读取最近一轮
Review 快照（Review 页、导出、恢复共用）。`test_agent_session_export` 覆盖
元数据、用量、工具状态、Review 属性差异与空会话输出。

P3 进度（12-09）续三十三：图集自动建议——新增只读工具 `suggest_atlas_groups`，
扫描 csdRoot / csbRoot 下的散图，跳过已登记在 `.csi` 的图片、`.csi` 导出的图集
纹理，以及无 `.csi` 的 TexturePacker plist 图集纹理 / 帧，按「目录 + 文件名前缀」聚类（如 `btn_ok` / `btn_cancel` → `btn`），为每组
估算正方形 2 的幂边长（按 70% 填充率、含 padding，超过 `maxSide` 自动拆组），
并返回 `packArguments`（除 `images` 外可直接传给 `pack_atlas`，`images` 用同组
字段补上，避免重复占用结果预算）。建议路径会避开已存在的 `.csi`
（加 `-2` 等后缀），避免误改旧图集的图片列表；要重建时由调用方显式改回原路径。
尺寸过大、同类不足或无法读取的图片进入 `skipped` 并说明原因；
`includePacked=true` 可重新分析已有图集。
分组与边长估算放在纯函数 `AtlasSuggestion`（可单测），工具层只负责扫描与读取
图片头尺寸；`csd-atlas-packing` Skill 增加「先建议、再合图」步骤。
`test_atlas_suggestion` 覆盖前缀聚类、目录回退与重名、边长上限拆组、超大图跳过、
组数上限与空输入。

P3 进度（12-09）续三十四：历史会话管理——「历史会话」从只能前后翻 5 条的输入框
改为可搜索的会话管理窗口：表格列出时间、标题、可继续/仅回看状态与消息条数
（最多 100 条），搜索同时匹配标题、首条用户指令、时间、会话 id、目录名与不可继续
原因，双击按可继续状态进入「继续」或「仅回看」。支持重命名（写入
`session-meta.json` 的 `title`，留空恢复默认标题）与删除（二次确认，提示会一并
删除 Review 快照；当前打开、恢复中、回放中的会话受保护不可删）。标题在切换到新
审计目录后仍保留：`persistConversationMeta` 先读旧 meta 再合并面板字段，
`forgetResumableConversation`（结束会话）只清 `cliSessionId` / 工具集指纹而保留
标题。当前会话的「继续」按钮禁用（避免原地重置视图），双击当前会话等同「仅回看」。
对话框只负责选择，返回后面板重新执行 `canResumeSession`，防止列表打开期间
权限档位或工具集变化导致续接失败；`AgentTranscriptStore::sessionSummary` 流式读取
transcript，提供条数、首条用户指令与 mtime 供列表展示，
`test_agent_conversation_view` 覆盖摘要读取。

P3 进度（12-09）续三十五：会话费用预算——「设置」新增费用预算（美元，0 = 不限制，
跨启动保留），CLI 的 `total_cost_usd` 与内置 Agent 的本地定价共用同一上限。预算行
实时显示「已用 / 预算 / 百分比」，顶部用量徽标也带「预算 N% / 超预算」：80% 起
标黄并在轮次结束时提醒一次，达到 100% 标红；下一次发送前弹确认（默认「取消」），
但不硬性阻断用户。费用未上报（模型价格
未内置）时只显示提示，不误报超支；重新开始/结束会话或修改预算会重置提醒。阈值与
文案抽成纯函数 `AgentCostBudget`，`test_agent_cost_budget` 覆盖未设置、尚无用量、
无定价、80%/100%/超支与负值钳制；新增 `--smoke-agent-settings` 展开设置区截图，
便于回归预算行与运行方式表单的布局。

P3 进度（12-09）续三十六：资源引用反查——新增只读工具
`find_resource_references`：传入 csdRoot 相对的文件或目录，返回所有引用它的
`.csd` / `.csi` 节点（`file`、`nodeName`、`referencePath`）；目录会匹配其下所有
文件，适合重命名、删除或重新合图前确认影响面。工具拒绝工程资源根之外的路径
（含 `..` 与目录符号链接），支持 `limit`（默认 200）与 `truncated`。实现复用
`ResourceAudit::findReferencesTo`，文件路径用 `WorkspacePaths::toRelativeAssetPath`
转换，避免 macOS 临时目录 canonical 路径差异导致只剩文件名；引用来源也按
canonical 路径过滤，符号链接到工程外的 `.csd` / `.csi` 不计入。
`csd-atlas-and-resources` Skill 增加反查步骤并升到 revision 3；
`test_agent_bridge` 覆盖文件 / 目录查询、截断、缺失资源、越界拒绝、符号链接来源
过滤与 `COCOS_EXTRA_RES_ROOT`。

P3 进度（12-09）续三十七：微信式交互截图与实时标注——原先的「截图」按钮只能直接截取
编辑器画布，无法框选屏幕任意区域或在截屏时直接标注。现在新增 `AgentScreenshotAnnotator`：
- **全屏冻结与微信式框选**（`ScreenCaptureOverlay` + `startInteractiveScreenCapture`）：
  macOS 上先经 `AgentScreenshotMac` 校验 `CGPreflightScreenCaptureAccess()`（未授权时触发系统权限请求并引导打开「录屏与系统录音」，避免系统静默只返回桌面背景），再异步调用 `/usr/sbin/screencapture -x -R` 静默抓取各显示器原始像素（失败时回退 `QScreen::grabWindow(0)`）；冻结层通过 `NSScreenSaverWindowLevel` 与 `CanJoinAllSpaces | FullScreenAuxiliary` 直接盖在当前桌面/全屏空间上方（不切换桌面、不被菜单栏顶偏）。
  选区前/拖拽中实时显示 4× 像素放大镜（十字准星、像素坐标 / 选区宽高、RGB/HEX 取色，
  自动避让屏幕边缘）。框选松手后停留在当前屏幕（不弹第二个窗口），提供 8 方向缩放手柄、
  选区整体拖动与实时 `W × H` 像素尺寸标牌；双击选区或按 `Enter` 直接完成并附到 Agent，
  右键逐级退回（取消输入 → 退出工具 → 重选 → 退出截图）。
- **选区下方浮动标注条与样式子条**：内置矢量图标工具栏，支持矩形（`R`）、椭圆（`E`）、
  箭头（`A`）、画笔（`P`）、马赛克（`M`，按块像素化遮挡敏感信息）、文字（`T`，原位行内
  输入）、序号气泡（`N`，1/2/3… 递增）、撤销/重做（`Cmd/Ctrl+Z` / `Shift+Z`）、复制
  到剪贴板（`Cmd/Ctrl+C`）、取消（`×` / `Esc`）与完成（`✓` / `Enter`）；激活任意绘制
  工具时下方弹出 3 档线宽点与 6 色色板子条，再次点击工具按钮回到选区调整态。
- **面板集成与二次标注**：`AgentSessionDialog` 的「截图」按钮直接点击即可进入微信式全屏
  截图与标注（无多余折叠菜单）；每张附件缩略图右下角新增「标」按钮，对已粘贴 / 拖入 / 添加的任意图片都可随时通过
  `ScreenshotAnnotatorDialog`（共享同一 `AnnotationState` 渲染模型与马赛克工具）二次标注
  或裁剪并原地替换。
`test_agent_screenshot_annotator` 覆盖全部 7 种标注工具（含马赛克像素化）、序号递增/回退、
撤销/重做/清空、裁剪钳制与合成、`ScreenCaptureOverlay` 全流程交互与快捷键。

P3 进度（12-09）续三十八：历史会话用量统计——「历史会话」表格从 4 列扩到 6 列，
新增「用量（入/出）」与「费用」，并读取 `session-meta.json` 的 `usage` 对象（内置与
CLI 运行方式都会写入）展示每个会话的 token 与美元估算；搜索同样匹配这两列，行
tooltip 追加完整的输入 / 输出 / 缓存读写 / 费用明细。底部新增汇总行：会话数、输入 /
输出总量、缓存读写与已定价会话的估算合计；汇总跟随当前搜索结果，筛选时写作
「筛选 3 / 12 个会话」并只统计可见行，避免用可见子集冒充全部历史。历史列表最多加载
最近 100 个会话，条数触到这个上限时汇总改写「最近 100 个会话」，不把截断后的合计说成
全部历史。
三种「不知道」被刻意区分开：没有用量写「—」、用量存在但费用未上报写「未定价」、
汇总只在至少一个会话定价时才显示「估算 $X」，并单独注明「N 个会话费用未定价」；
只有缓存流量时显示「缓存 N」而不是「0 / 0」，只有费用没有 token 时 token 列留空、
明细只写费用，避免任何一栏读起来像「免费」。解析、聚合与格式化抽成纯函数
`AgentUsageStats`，`AgentSessionDialog` 原本私有的 `formatTokenCount` /
`formatCostUsd` 也移入其中，面板、历史窗口与导出共用同一套口径；
`test_agent_usage_stats` 覆盖缺失 / 空 / 部分 / 负数 / 非数字字段、cost-only 与
cache-only 会话、k/M 进位边界、混合定价汇总、全未定价汇总、筛选后的汇总文案与
100 条上限时的「最近 N 个会话」写法。

P3 进度（12-09）续三十九：会话保留策略与清理入口——原先 `ensureAuditSession()` 每次
新建会话时会把该项目的会话目录裁剪到最近 5 个，**不区分目录里有没有对话**，于是
`transcript.jsonl`、`review-*.json`、`session-meta.json` 会连同纯审计目录一起被静默删除，
而历史窗口（最多 100 条）与用量面板正是靠这些文件统计。现在自动清理只作用于
**没有 `transcript.jsonl` 的纯审计目录**，按项目保留最近 `kAuditKeepSessions` 个；
带对话记录的会话与本次刚创建、面板仍在写入的会话（按 canonical 路径保护）永不自动删除。
`sessionRecords()` 把「是否有对话记录 / 是否受保护 / 目录占用空间」一次性读出，
`directorySize()` 递归统计且不跟随符号链接，避免统计时被链接带到工程外。
历史会话窗口新增「清空本工程会话」：扫描本项目**全部**会话（不止表格里的 100 条），
用 `cleanupConfirmText()` 报出可删数量与总占用后再二次确认，删除时逐个目录进行，
个别目录删不掉只提示失败数量而不中断其余删除，完成后重新加载列表；当前打开、恢复
来源与回放中的会话一律保留，全部会话都受保护时只提示而不再走确认框。
选择规则抽成纯函数 `AgentSessionRetention`（`staleAuditOnlySessions` /
`clearableSessions` / `formatByteSize` / `cleanupConfirmText`），`keepNewest <= 0`
直接停用自动清理而不是清空；`test_agent_session_retention` 覆盖纯审计与带对话记录的
区分、保留额度边界、受保护会话、B/KB/MB/GB 边界与确认文案。

P3 进度（12-14）续四十：Review 逐节点撤销——`dispatchTool` 在每次工具调用后把该
文档新增的 undo step id 写入本次记录的节点变更（`stepIds`），新增 `undo_node_changes`
工具（Edit 档、需用户确认）与 Review 节点行「撤销此节点」。只允许该节点的步骤构成
该文档本轮 undo 栈的**末尾连续区间**：步骤与其他节点共享（批量工具）、其后还有其它
节点改动、本轮之后文档又被编辑或撤销、文档已关闭或已整轮撤销时拒绝并给出原因。
底层复用 `undoRangeTo`，不重放 patch；审计记 `turn.undo_node`。部分撤销后整轮撤销/
重做不再可用，Review 行保留但按钮禁用。

P3 进度（12-14）续四十一：动画生成工作流——新增第 9 个内置 Skill `csd-animation`
（manifest revision 1），把输入形态固定为三类：文字描述、分镜/序列帧、参考视频截帧
（视频须先由用户导出帧，应用不解码）。流程为「前置检查 → 帧表规划（未知帧率按 30fps
并注明）→ 先建 clip 再按节点/属性写关键帧 → 抽 3～5 帧截图或与参考图 diff →
读回 `get_timeline` 校验」，并规定修正预算与完成证据；同时补齐 `csd-timeline`
manifest 中遗漏的 `move_timeline_keyframes` / `remove_timeline_keyframes` 工具项。

---

## 16. 风险与开放问题

| 风险/问题 | 影响 | 缓解 |
| --- | --- | --- |
| 依赖外部 Agent CLI | 用户安装/登录成本，版本差异 | 启动器集中适配；提供环境检查与清晰错误；P3 提供内置运行时 |
| MCP 协议版本差异 | 客户端连接失败 | 版本协商；集成测试覆盖主流版本；保留 stdio shim |
| 节点身份漂移 | Agent 操作错节点 | Tag/ActionTag 优先；revision + 路径校验；结构编辑后返回映射 |
| 用户与 Agent 并发编辑 | 覆盖/冲突 | 乐观并发 + `STALE_REVISION`；写入串行；Review 冲突提示 |
| 撤销目标不在撤销栈顶 | 无法安全按轮撤销 | 默认 `CONFLICT`，不重放 patch；另提供轮前快照强制回滚（二次确认） |
| 大场景 token 超限 | 上下文溢出、成本高 | 层级摘要、分页、按需读取、属性白名单 |
| 不可逆的外部副作用 | 导出/图集覆盖 | 导出前确认；记录 hash；只删除本轮创建的文件 |
| macOS Sandbox | 回环监听/子进程受限 | 评估 entitlement；备选 stdio shim |
| 模型误用工具 | 误删/误改 | 权限档位、确认弹窗、撤销、重试上限、Skill 约束 |
| 提示词注入 | 项目内容诱导越权/执行命令 | 项目内容视为数据；权限由 token/profile 决定；禁用自带工具；项目 Skill 需显式启用 |
| Agent 绕过编辑器 | 用自带 Shell/文件工具直接改文件 | 只启用 CSD MCP 工具；禁用 CLI 内置工具；写入仍走 revision/撤销 |
| 数据外发 | 项目内容/截图发送给模型服务 | 首次确认；只发送必要上下文；不自动上传产物；本机日志可清除 |
| Qt HTTP 模块可用性 | `QHttpServer` 在某些 Qt 发行中缺失 | P0 提供 `QTcpServer` 最小实现；验证 `macdeployqt` 打包 |
| 磁盘外部修改 | 覆盖用户或其他工具刚改的文件 | `diskHash` 校验；不一致返回 `EXTERNAL_CHANGE` |
| CSD 属性覆盖不全 | Agent 无法完成某些编辑 | 首批工具覆盖高频属性；缺口用明确 `UNSUPPORTED` 报告，逐步补 API |

开放问题：

1. 产品默认 Agent 运行时选 Claude Code CLI，还是内置 SDK/API？这决定安装包体积、密钥与权限体验。
2. 是否允许 Agent 保存文档？建议默认允许，但保存属于 `DocumentSave` 效果，Review 中单独标注。
3. 撤销本轮时，是否连带撤销用户在本轮之后的手动修改？默认不：存在后续用户编辑即拒绝撤销；另提供“强制回滚到轮前快照”，会丢弃后续编辑并需二次确认。
4. Skill 是否需要支持用户自定义/项目级覆盖？P2 已支持项目级 `.csdstudio/skills`
   覆盖：默认不自动启用，工程设置中展示来源/哈希并经用户确认后生效；用户级目录
   仍在后续评估。
5. 设计图输入、图片附件是否需要第一期支持？建议 P3，不纳入 P0~P2 验收。

---

## 17. 附录

### 17.1 工具 Schema 示例

`get_node`：

```json
{
  "name": "get_node",
  "title": "读取节点",
  "description": "Read a node's attributes, resources, and timeline summary.",
  "inputSchema": {
    "type": "object",
    "properties": {
      "nodeId": { "type": "string", "description": "Stable node ID, e.g. tag:1001" },
      "includeAttrs": {
        "type": "string",
        "enum": ["common", "all"],
        "default": "common"
      }
    },
    "required": ["nodeId"],
    "additionalProperties": false
  },
  "annotations": {
    "readOnlyHint": true,
    "destructiveHint": false,
    "idempotentHint": true,
    "openWorldHint": false
  },
  "_meta": {
    "com.csdstudio/effects": ["DOCUMENT_READ"],
    "com.csdstudio/targetType": "node"
  }
}
```

`set_node_transform`：

```json
{
  "name": "set_node_transform",
  "title": "修改节点变换",
  "description": "Update position, size, anchor, scale, rotation, or flip. All changes are undoable.",
  "inputSchema": {
    "type": "object",
    "properties": {
      "nodeId": { "type": "string" },
      "expectedRevision": { "type": "integer" },
      "position": {
        "type": "object",
        "properties": { "x": { "type": "number" }, "y": { "type": "number" } },
        "additionalProperties": false
      },
      "size": {
        "type": "object",
        "properties": { "width": { "type": "number" }, "height": { "type": "number" } },
        "additionalProperties": false
      },
      "anchor": {
        "type": "object",
        "properties": { "x": { "type": "number" }, "y": { "type": "number" } },
        "additionalProperties": false
      },
      "scale": {
        "type": "object",
        "properties": { "x": { "type": "number" }, "y": { "type": "number" } },
        "additionalProperties": false
      },
      "rotationSkew": {
        "type": "object",
        "properties": { "x": { "type": "number" }, "y": { "type": "number" } },
        "additionalProperties": false
      },
      "flip": {
        "type": "object",
        "properties": { "x": { "type": "boolean" }, "y": { "type": "boolean" } },
        "additionalProperties": false
      }
    },
    "required": ["nodeId", "expectedRevision"],
    "additionalProperties": false
  },
  "annotations": {
    "readOnlyHint": false,
    "destructiveHint": false,
    "idempotentHint": true,
    "openWorldHint": false
  },
  "_meta": {
    "com.csdstudio/effects": ["SCENE_WRITE", "NODE_PROPERTY_WRITE"],
    "com.csdstudio/targetType": "node",
    "com.csdstudio/requiresAtLeastOne": ["position", "size", "anchor", "scale", "rotationSkew", "flip"]
  }
}
```

> 为兼容主流模型的工具 schema 子集，示例没有使用 `anyOf`；“至少提供一个变换字段”的约束放在 `_meta.requiresAtLeastOne` 并在服务端校验，失败返回 `INVALID_ARGS`。

### 17.2 建议新增/扩展的代码接口

| 模块 | 变更 |
| --- | --- |
| `UndoStack` | `UndoStep.stepId` / `origin` / `turnId`、`stepCount`、`cursor`、`stepsInRange`、`canApplyInverse`（仅栈顶区间的往返校验）、`resolveStepIds`、`pushExecuted` 返回保留的 `stepId`、跨 `origin`/`turnId` 禁止 merge、`stackEpoch` |
| `CsdEditorSession` | `revision`、`undoMark` / `undoToMark` / `redoToMark` / `undoTurn` / `restoreSnapshot`、按 `Tag`/`ActionTag` 查找节点（已有 `findByActionTag`，可补 `findByTag`） |
| `EditorDocument` | 文档稳定 ID、revision、`diskHash`、聚焦节点信号 |
| `MainWindow` | 暴露 active/所有文档、按文档执行操作、文档切换信号 |
| `SceneViewport` | 截图（隐藏 overlay/网格）、聚焦节点、返回布局 bounds |
| `CsdLinter` / `CsdSerializer` / `CsdJsonSerializer` | 已有，直接复用；补充结构化结果封装与临时文件导出 |
| `Atlas*` | 按需生成图集的非 UI 入口（复用 `ensureAtlasForPlist` 逻辑） |
| CMake / 打包 | 链接 `Qt6::Network`；如使用 `QHttpServer` 还需 `Qt6::HttpServer`，并验证 `macdeployqt` 能打包；否则用 `QTcpServer` 最小实现 |
| JSON | 使用 `QJsonDocument` 解析/生成，不引入额外 JSON 依赖 |

### 17.3 参考项目文件映射（仅供设计参考）

| 参考项目模块 | 借鉴点 | 本项目对应 |
| --- | --- | --- |
| `lib/cocos-runtime/tool-effect-metadata.js` | 工具效果元数据 | `ToolMeta` / `ToolEffect` |
| `lib/cocos-runtime/tool-profiles.js` | 工具档位 | 权限档位 / allow-deny |
| `lib/turn-change-set.js`、`lib/turn-review.js` | Turn 变更集与 Review | `TurnManager` / Review 面板 |
| `lib/semantic-activity.js` | 工具 → 动作/目标的展示映射 | Activity 展示 |
| `lib/builtin-skill-manager.js` + `resources/capabilities-manifest.json` | Skill 版本与哈希 | `packaging/agent/skills/manifest.json` |
| `lib/cocos-runtime/path-safety.js` | 路径约束与符号链接检查 | `resolveProjectPath` |
| `lib/cocos-runtime/server.js` | HTTP MCP Server、协议协商 | `McpServer` |
| `lib/local-tools.js` | 进程内工具复用同一代理 | ToolHandler 直接调用编辑器 API |
| `resources/builtin-skills/*/SKILL.md` | Skill 编写范式 | 领域 Skill |

### 17.4 术语表

| 术语 | 含义 |
| --- | --- |
| Turn | 一次用户请求及其触发的全部工具调用 |
| ChangeSet | 一轮内所有文档/文件变更的结构化记录 |
| Effect | 工具对状态的副作用类别 |
| LiveContext | 每轮开始时注入的编辑器实时上下文 |
| NodeRef | 跨结构变化尽量稳定的节点引用 |
| Profile | 工具暴露/权限档位 |
| Skill | 领域工作流说明，带版本与哈希 |

---

## 18. 结论

参考项目最值得借鉴的不是“接一个大模型”，而是：

1. **工具语义化**：Agent 调用编辑器能力，而不是编辑文件。
2. **MCP 解耦**：Agent 运行时可以替换，能力接口保持稳定。
3. **Turn 级闭环**：上下文 → 执行 → 读回 → Review → Undo。
4. **Skill 工程化**：把领域知识版本化、可审计、可测试。
5. **安全边界**：路径、权限、确认、重试、审计。

对 CSD Studio 来说，这套模式与现有的字节级编辑、撤销栈和进程内导出能力高度契合。建议按 P0 → P1 → P2 逐步落地，先用只读桥接验证工具设计，再开放可撤销写入，最后补齐领域工作流和产品化体验。