# Agent 后续开发与优化 TODO（v3）

> 制定：2026-12-11
> v3 基于：代码逐项核对、全量测试、临时性能测量、真实审计日志统计。
> 关联文档：[Agent 功能设计文档](agent-design.md)、[Agent 下周工作计划](agent-plan-next-week.md)。

## 0. 结论（先说重点）

Agent 功能本身已经比较完整，当前真正值得先做的不是「补功能」，而是两个**已量化**的性能点和一个平台缺口：

1. **`verify_workspace_resources` 的 `dir` / `docIds` 只过滤输出，不缩小扫描范围。**
   实际会话里 139 次调用中 **136 次传了 `dir`、1 次传了 `docIds`、只有 2 次是 full
   scan**；但实现仍先全量扫描 1079 个文档 / 30226 处引用，再按目录过滤。结果是
   平均 **2.10s**、中位 **1.29s**、p90 **2.78s**、最长 **73.6s**、累计 **292.5s**
   的 UI 阻塞，且每次扫描规模都一样。
2. **流式回复每个 delta 都整段重渲染 Markdown。** 实测 100 / 300 / 500 个 delta
   （约 5.6k / 16.8k / 28k 字符）分别耗时 **86ms / 774ms / 2176ms**，
   是明确的 O(n²)，并且每个 delta 都强制滚到底。
3. **Windows 是发布平台，但 Agent CLI 路径基本没测。** `test_agent_launcher`
   与 `test_agent_env_check` 在 Windows 上整体跳过；npm 安装通常是 `claude.cmd`，
   QProcess 能否直接启动 `.cmd` 需要实测；`AgentKeyStore` 也只有 macOS 实现。

之前提过、但经测量后应降级的点：

- transcript 每次整文件重写：5000 条仅 **8ms**，收益不足以支撑 append-only 改造。
- 长会话视图构建：1000 条消息（500 轮）**178ms**，暂不需要虚拟化。
- MCP 30 秒超时：同步长工具执行期间事件循环被占住，定时器**不会**触发，
  所以它不会「误杀」长工具；只有在工具开始让出事件循环后才需要处理。
- MCP `notifications/cancelled`：同步工具无法在阻塞中响应取消，单独实现收益很低；
  应和「资源扫描异步化」一起做。

## 1. 测量数据

| 测量项 | 方法 | 结果 |
| --- | --- | --- |
| 全量测试 | `ctest --test-dir build-debug` | **35/35 通过**，约 40s |
| 工具面（Read） | `toolsJson(Profile::Read)` | 22 个工具，16.3 KB，约 **4.1k tokens** |
| 工具面（Edit） | `toolsJson(Profile::Edit)` | 52 个工具，50.3 KB，约 **12.6k tokens** |
| 工具面（Export/Full） | `toolsJson(Profile::Export/Full)` | 53 个工具，51.3 KB，约 **12.8k tokens** |
| transcript 写入/读取 | 临时基准（已还原） | 1000 条 1ms/2ms；5000 条 **8ms/10ms** |
| 长会话视图构建 | 临时基准（已还原） | 100 轮 15ms；500 轮 82ms；1000 轮 **178ms** |
| 流式增量渲染 | 临时基准（已还原） | 100 delta **86ms**；300 delta **774ms**；500 delta **2176ms** |
| 真实工具耗时 | 本机 `events.jsonl` 聚合 | `verify_workspace_resources` 139 次，avg **2.10s**，中位 **1.29s**，p90 **2.78s**，max **73.6s**，合计 **292.5s** |
| 资源扫描规模 | 审计日志 `resultSummary` + `params` | 136 次传 `dir`、1 次 `docIds`、2 次 full；但每次都扫描 1079 个文档 / 30226 处引用（先全扫再过滤） |

> 说明：工具面 token 是按字符数估算（≈4 字符/token），真实值以 API `usage` 为准。
> 工具定义有 prompt caching 兜底，所以它的主要影响是**上下文容量**，不是美元成本。

## 2. 与 v1 / v2 的修正

| 早期判断 | v3 结论 |
| --- | --- |
| 跨平台截图只做了 macOS | 不准确。标注/框选/覆盖层是通用 Qt；只有原生冻结与屏幕录制权限是 macOS 专属。 |
| 缺少「现有 CSD 局部改造」工作流 | 不准确。`csd-design-to-ui` 已明确「不删除重建已有节点，只改目标节点」。 |
| 并行执行只读工具可降延迟 | 不建议。工具处理器都在 UI 线程并读写编辑器状态。 |
| `tools/list_changed` 可解决切档位丢会话 | 不保证。当前重开会话是针对代理模型无法热加载工具定义的已知规避。 |
| transcript 整文件重写是缺陷 | 实测 5000 条 8ms，收益不足，暂不改造。 |
| MCP 30 秒超时会误杀长工具 | 不成立。同步工具阻塞事件循环，定时器无法触发；异步化后才需要处理。 |
| MCP 取消应优先做 | 降级。同步工具无法响应取消；应和资源扫描异步化一起做。 |
| 工具定义成本应优先裁剪 | 降级。12.8k tokens 有缓存兜底；先解决真正的阻塞和重渲染。 |
| 会话视图需要虚拟化 | 降级。1000 条 178ms，暂不需要。 |

## 3. 任务

### P0-1 工作区资源索引（最高优先级）

**问题**：`verifyAgentWorkspaceResources` 先调用 `auditWorkspaceResources(paths_)`
全量解析所有 `.csd` 和 plist，再按 `docIds` / `dir` 过滤输出。因此：

- 实际会话中 136/139 次调用都传了 `dir`，但扫描规模仍是整个工作区的 1079 个文档；
- 同一工程 139 次调用重复解析同样的 1079 个文档；
- `find_resource_references` 也走同一套全量解析。

**方案**：

- [x] 新增 `WorkspaceResourceIndex`（或扩展 `ResourceAudit`）：
  按文件 `(mtime, size)` 缓存 `forEachReference` 的解析结果与 plist 解析结果；
  每次查询只重新解析变化/新增的文件，删除的文件不再出现在目录枚举中
  （旧条目在下一次容量淘汰时清掉；打开失败的文件不缓存空结果）。
  （已完成：`ResourceAudit.cpp` 内加互斥保护的文档引用缓存与 plist 解析缓存；
  键为绝对路径 + mtime + size；上限 8192 / 4096 条，超限逐条淘汰；
  `auditDocumentFiles`、`findReferencesTo`、`collectReferencedAssets`、
  `collectDocumentAssets` 全部走同一缓存，目录枚举也统一为一次遍历。）
- [x] `auditWorkspaceResources` / `findReferencesTo` /
  `verifyAgentWorkspaceResources` 共用这份索引。
- [ ] 分段计时（列文件 / 解析 CSD / 解析 plist / `resolveAsset`）仍可补，
  用于确认冷扫描里剩余的热点；缓存命中后它不再是首要问题。
- [x] `verify_workspace_resources` 传 `docIds` 时只扫对应文档；传 `dir` 时只扫该目录，
  不要先全扫再过滤。**这一步独立可做，先于缓存**；按当前日志，136/139 次调用都能直接受益。
  （已完成：新增 `auditDocumentFiles(paths, files)` 与 `resourceDocumentsUnder(path)`，
  `MainWindow::verifyAgentWorkspaceResources` 按 `docIds` / `dir` 组合扫描列表，
  两者同时给出时取交集；`test_resource_audit` 覆盖单文档、`.csi`、目录枚举。）
- [x] Skill / initialize instructions 明确：优先扫描当前文档，只有需要全工作区结论时才 full scan。
  （已完成：MCP initialize 指令与工具描述都写明 `docIds` / `dir` 用于缩小范围，
  full scan 更慢。）
- [x] 新测试覆盖：缓存结果一致性、单文件修改后失效、`docIds` / `dir` 只扫目标。
  （失效测试用“同尺寸 + 显式改 mtime”证明按 mtime 失效；没有缓存命中计数器，
  无法从测试区分“命中”与“重新解析后结果相同”。新增/删除文件没有单独断言：
  目录枚举每次重新列文件，新增自然进入、删除自然消失。）

**验收**：1079 文档工程重复扫描 < 100ms（缓存命中）；修改一个文件后只重解析该文件，
结果正确；`find_resource_references` 同样受益。

### P0-2 冷扫描不阻塞 UI

**问题**：第一次 full scan（实测 73.6s）在执行期间完全阻塞 UI，且无法取消。

**方案**：

- [ ] 把资源扫描放到 worker（`QThread` / `QtConcurrent`），主线程在受控事件循环里等待。
- [ ] 等待期间拒绝并发的 MCP 写请求（沿用 `BUSY` 语义），避免事件重入。
- [ ] `McpHttpServer` 对长工具暂停/续期超时（异步化后 30s 定时器会真正触发）。
- [ ] 支持取消：把 `notifications/cancelled` 或面板「停止」接到扫描的取消标志上。
- [ ] 索引的线程安全：在 worker 内构建快照，或给索引加锁；不要跨线程直接改 UI 状态。

**验收**：冷扫描期间 UI 可交互、可取消；结果与同步扫描一致；测试覆盖取消、
超时、并发请求。**依赖 P0-1 的索引设计。**

**暂缓理由（2026-12-11）**：P0-1 完成后，136/139 次调用只扫目标文档/目录，且
未改动文档的解析结果全部命中缓存；只有模型主动要求全工作区结论时才会冷扫。
先观察线上 `events.jsonl` 中 full scan 的频率与耗时，再决定是否值得引入
worker + 嵌套事件循环 + MCP 超时挂起这套复杂度。

### P0-3 流式渲染节流

**问题**：`AgentConversationView::appendAssistantDelta` 每个 delta 都调用
`QTextDocument::setMarkdown` 整段重排，并强制 `scrollToBottom()`。实测 500 个
delta 耗时 2.18s，且用户向上滚动会被拽回底部。

**方案**：

- [x] 增量只累积文本；用约 50ms 的定时器合并渲染。
- [x] 最终文本、工具事件、系统行到达时立即 flush，保证收尾完整。
- [x] `scrollToBottom` 只在用户位于底部附近时自动滚动；用户上滚后不再强制到底。
- [x] 测试覆盖：增量合并、flush、最终文本替换。
  （已完成：`appendAssistantDelta` 只累积并更新 transcript entry，由
  `flushStreamRender` 每 50ms 渲染一次；`finishAssistantText` 先 flush 再替换；
  底部 24px 内才自动跟随，delta / 系统行 / 工具分组 / 最终文本都尊重
  `followStream_`，只有用户自己发消息时强制到底。500 delta 实测
  2.18s → 0.85s（含每 delta 的 `processEvents`），Markdown 重排从 500 次降到
  约 20 次。未做滚动位置单测：`followStream_` 来自真实滚动条事件，widget 测试
  里构造稳定断言容易受布局时序影响。）

**验收**：500 delta 的 UI 更新耗时显著下降；流式内容与最终内容无重复、无丢失。

### P1-1 Windows Agent 启动路径

**问题**：Windows 是发布平台，但：

- `test_agent_launcher` 在 Windows 上整体 `return 0`（假 CLI 依赖 `/bin/sh`）；
- `test_agent_env_check` 在 Windows 上整体跳过；
- npm 安装通常是 `claude.cmd`，`QProcess::setProgram("...claude.cmd")`
  能否直接启动需要实测；若不能，应使用 `cmd.exe /c` 包装。

**方案**：

- [ ] 加 Windows 可用的假 CLI（`.cmd` 或 PowerShell），恢复 launcher / env check 测试。
- [ ] 验证 `childEnvironment` 的 Windows 变量、参数引用、超时与取消。
- [x] 启动和 `--version` 探测共用 npm shim 解析：用 Node.js 直启 `cli.js`，
  不把用户参数交给 `cmd.exe`；无法解析时提示检查安装或使用原生 CLI。
  本地测试用假 shim 验证映射，未执行真实 Windows 进程。
- [ ] 在 Windows CI 或真机上验证真实 `claude.cmd` 启动。
- [ ] 确认 `--mcp-config` 路径、工作目录、`--resume` 在 Windows 下的引号处理。

**验收**：Windows CI 上 launcher / env check 测试通过；真实 CLI 可启动。

### P1-2 Windows 密钥存储

**问题**：`AgentKeyStore::isAvailable()` 仅 macOS 返回 true；Windows 内置运行时
每次启动都要重新粘贴 API Key（或依赖环境变量）。

**方案**：

- [ ] Windows 用 Credential Manager（`CredReadW` / `CredWriteW` / `CredDeleteW`），
  target 如 `csdstudio.agent/anthropic-api-key`。
- [ ] Linux 可选 libsecret；不可用时明确标注，不回退明文。
- [ ] 设置页「记住密钥」在 Windows 可用；测试使用可注入后端。

**验收**：Windows 保存 / 读回 / 删除密钥；macOS 行为不变。

### P2-1 思考过程展示

- [ ] CLI 的 `thinking_delta` / `redacted_thinking` 目前被解析器忽略。
  折叠显示「思考中 / 思考 Ns」；不把思考正文写入 transcript（只写摘要或标记）；
  回放不重复。
- [ ] 验收：流式与最终文本两种到达顺序都正常。

### P2-2 设计稿对比

- [ ] 新增只读 `compare_viewport_to_image`：按设计分辨率 / 预览设备 / 截图 DPR
  归一化对齐，返回合成图（并排 / 叠加 / 差异）+ 差异比例 + 主要差异区域。
- [ ] 纯函数 `ImageDiff` + 桥接测试（越界、非图片、缺失、超大图）。
- [ ] `csd-design-to-ui` Skill 升版：截图后先比较，按差异区域修，限定轮数。
- [ ] 属于增强项；模型本身也能看图，自动对比主要提升确定性与可复现性。

### P2-3 面板拆分

- [ ] `AgentSessionDialog.cpp` 当前 4019 行；按 composer / session state / review /
  activity / settings 拆成部分类或 presenter。
- [ ] 行为不变；`--smoke-agent*` 与现有测试全绿。

### P2-4 安全与可观测性

- [ ] 工具结果显式标记为「不可信数据」；补提示词注入回归用例
  （工程文本诱导越权、路径越界、符号链接）。
- [ ] 按工具聚合耗时 / 失败率 / 取消率（审计已有 `durationMs`，只需汇总展示），
  用于优化工具描述与 Skill。

### P3 可选 / 需产品确认

- 工具定义裁剪：12.8k tokens（Edit/Full），有 prompt caching 兜底；先不做复杂度。
  可加一个「工具面字节数」回归断言，防止继续膨胀。
- MCP `resources` / `prompts`、session `DELETE`、SSE：对当前 CLI 主路径收益低。
- 逐节点撤销（`undoStepIds` 子集）：依赖检查复杂，等真实需求。
- 动画生成工作流：先定义输入形态（参考视频 / 序列帧 / 文字）与验收标准。
- 全局会话留存、日志轮转 / 导出脱敏。

## 4. 明确不做（除非后续数据推翻）

- transcript append-only：5000 条 8ms，收益不足。
- 会话视图虚拟化：1000 条 178ms，暂不需要。
- 并行工具执行：UI 线程与撤销安全。
- 把 `tools/list_changed` 当作切档位丢会话的修复：不保证客户端支持。
- 把 30 秒 MCP 超时当 bug：同步长工具不会触发；异步化后再处理。
- 单独实现 `notifications/cancelled` 而不改同步工具：实际无法取消。

## 5. 执行约定

1. 每个任务独立提交；先补测试或验收用例，再改实现。
2. 不改变现有工具协议与撤销语义，除非任务明确要求。
3. 任务完成后勾选，并追加一行进度（日期 + 结果 + 测试数）。
4. 度量优先：先拿数据，再决定是否做；若数据否定某项，直接标记「不做」并写明。

## 6. 进度

- 2026-12-11：完成 P0-1 作用域扫描 + 解析缓存、P0-3 流式渲染节流、
  P1-1 `.cmd` 启动映射（优先 node + cli.js）。复审后补：环境自检复用同一映射、
  工具/系统行不再强制滚动、缓存上限、`dir` 不存在时报错、目录只遍历一次、
  同尺寸 + mtime 失效测试。35/35 测试通过；Windows 真机/CI 验证仍待补。
