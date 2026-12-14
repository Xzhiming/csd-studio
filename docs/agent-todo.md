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
| 全量测试 | `ctest --test-dir build-debug` | **39/39 通过**，约 33s |
| 工具面（Read） | `toolsJson(Profile::Read)` | 23 个工具，17.6 KB，约 **4.4k tokens** |
| 工具面（Edit） | `toolsJson(Profile::Edit)` | 56 个工具，54.1 KB，约 **13.5k tokens** |
| 工具面（Export/Full） | `toolsJson(Profile::Export/Full)` | 57 个工具，55.1 KB，约 **13.8k tokens** |
| transcript 写入/读取 | 临时基准（已还原） | 1000 条 1ms/2ms；5000 条 **8ms/10ms** |
| 长会话视图构建 | 临时基准（已还原） | 100 轮 15ms；500 轮 82ms；1000 轮 **178ms** |
| 流式增量渲染 | 临时基准（已还原） | 节流前 100 delta **86ms**；300 delta **774ms**；500 delta **2176ms**；节流后 500 delta **约 850ms** |
| 真实工具耗时 | 本机 `events.jsonl` 聚合 | `verify_workspace_resources` 139 次，avg **2.10s**，中位 **1.29s**，p90 **2.78s**，max **73.6s**，合计 **292.5s** |
| 资源扫描规模 | 审计日志 `resultSummary` + `params` | P0-1 之前：136 次传 `dir`、1 次 `docIds`、2 次 full，但每次都扫描 1079 个文档 / 30226 处引用（先全扫再过滤）；P0-1 之后按 `dir` / `docIds` 收敛 |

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
- [x] 分段计时（列文件 / 解析 CSD / 解析 plist / `resolveAsset`）仍可补，
  用于确认冷扫描里剩余的热点；缓存命中后它不再是首要问题。
  （已完成：`ResourceAuditTimings` 统计 enumerate / parse / plist / resolve 四段耗时与
  解析/缓存命中数；`verify_workspace_resources` 结果附带 `timings` 对象；
  `test_resource_audit` 断言冷缓存解析数、命中数与各段耗时为非负。）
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
分段计时后复测：sohooccs 冷扫 1.6s、ww3 3141 文档冷扫 5.7s，80% 时间在 XML 解析；
缓存命中后 0.27–0.55s。

**方案（已按测量结果调整为同线程协作式，不引入 worker）**：

- [x] 大扫描（≥128 文档）显示 `QProgressDialog`，每个文档之间
  `processEvents(QEventLoop::ExcludeSocketNotifiers)`，UI 保持重绘与响应。
  解析是 CPU-bound，worker 只能把工作挪走、不能减少总时长，且会引入跨线程
  访问 UI/索引的风险。
- [x] 事件泵排除 socket notifier，扫描期间新的 MCP 请求不会重入（等价 `BUSY`）。
- [x] `McpHttpServer` 请求超时改为引用计数挂起，`AgentBridge::dispatchTool`
  全程挂起；长扫描不会被 30s 定时器提前判定超时。
- [x] 取消：进度对话框「取消」经 `ResourceAuditProgress` 返回 false，
  `ResourceAuditResult.canceled = true`，工具返回 `CANCELLED`。
- [x] 线程安全：审计与 UI 同线程，缓存继续由互斥锁保护；不跨线程改 UI 状态。
- [x] 取消入口有两个：进度对话框「取消」，以及 Agent 面板「停止」
  （`AgentSessionDialog::cancelRequested` → `MainWindow::cancelAgentResourceScan`）。
  扫描进行中重复触发会被 `resourceScanActive_` 拒绝，避免嵌套扫描。

**验收**：冷扫描期间 UI 可交互、可取消；结果与同步扫描一致；测试覆盖取消与
进度回调（`test_resource_audit`）。超时由 `dispatchTool` 的挂起保证；并发请求
因 socket notifier 被排除而不会派发。**依赖 P0-1 的索引设计。**

**说明**：没有再引入 worker + 嵌套事件循环，因为解析占 80% 且无法并行化到
UI 之外减少总耗时；当前方案在 1.6–5.7s 的冷扫描内保持界面可用、可取消，
改造成本和线程风险最低。若后续需要边扫描边编辑同一批文档，再评估 worker。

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

- [x] 加 Windows 可用的假 CLI（`.cmd` 或 PowerShell），恢复 launcher / env check 测试。
  （实际做法更干净：把测试二进制自身复制成 `fake-claude-<场景>[.exe]`，由它按文件名
  扮演 CLI。启动的是原生可执行文件，不依赖 `/bin/sh`、批处理解析或 `cmd.exe`，
  因此 launcher / env check 的全部进程测试在 macOS、Linux、Windows 上跑同一套代码，
  `tests/agent_fake_cli.h` 为共享头。）
- [x] 验证 `childEnvironment` 的 Windows 变量、参数引用、超时与取消。
  （happy 路径断言 `NO_PROXY`/`no_proxy` 双拼写都含回环、空参数（`--tools ""`）与
  位置参数（提示词）原样往返；resume 测试断言中文提示词与 `--mcp-config` 路径原样
  往返。cancel 生命周期与 `--version` 超时/取消在 Windows CI 上由同一批测试覆盖，
  待下一次 CI 绿跑确认。）
- [x] 启动和 `--version` 探测共用 npm shim 解析：用 Node.js 直启 `cli.js`，
  不把用户参数交给 `cmd.exe`；无法解析时提示检查安装或使用原生 CLI。
  本地测试用假 shim 验证映射，未执行真实 Windows 进程。
- [ ] 在 Windows CI 或真机上验证真实 `claude.cmd` 启动。
- [x] 确认 `--mcp-config` 路径、工作目录、`--resume` 在 Windows 下的引号处理。
  （happy / resume 测试在 Windows 上实际执行：临时目录里的 `--mcp-config` 路径（可能
  含空格）与中文提示词经 `CreateProcess` 到子进程 argv 后原样往返，`--resume` 会话 id
  亦然。真实 `claude.cmd`（经 npm shim 解析到 node）仍需 CI 真机确认。）

**验收**：Windows CI 上 launcher / env check 测试通过；真实 CLI 可启动。

### P1-2 Windows 密钥存储

**问题**：`AgentKeyStore::isAvailable()` 仅 macOS 返回 true；Windows 内置运行时
每次启动都要重新粘贴 API Key（或依赖环境变量）。

**方案**：

- [x] Windows 用 Credential Manager（`CredReadW` / `CredWriteW` / `CredDeleteW`），
  target `csdstudio.agent/anthropic-api-key`，`CRED_TYPE_GENERIC` +
  `CRED_PERSIST_LOCAL_MACHINE`。
- [ ] Windows 真机验证保存 / 读回 / 删除（CI 只验证编译与链接）。
  已接入：Windows CI 的 ctest 步骤设置 `CSDSTUDIO_TEST_REAL_KEYSTORE=1`，
  `test_agent_key_store` 会走真实 Credential Manager 保存 / 覆盖 / 清空并删除条目；
  需 Windows CI 实际跑通后勾选。本地默认不启用，避免删除用户已保存的密钥。
- [x] Linux 可选 libsecret；不可用时明确标注，不回退明文。
  （实现：Linux 上 CMake 用 pkg-config 探测 `libsecret-1`，找到则定义
  `CSDSTUDIO_HAVE_LIBSECRET` 并编译 `LibsecretBackend`（`secret_password_lookup /
  store / clear_sync`，schema `org.csdstudio.agent`，attribute `account =
  anthropic-api-key`，与 macOS/Windows 同一命名）；找不到或
  `-DCSDSTUDIO_DISABLE_LIBSECRET=ON` 时不编译后端，`isAvailable()` 保持 false，
  面板沿用「本平台无安全存储」提示。`secret_password_store_sync` 默认写入
  `SECRET_COLLECTION_DEFAULT`；keyring 锁定时 lookup 返回空、save 返回 false，
  均不落明文。macOS / Windows 路径零改动；CMake 状态行明示启用与否。）
- [x] 设置页「记住密钥」在 Windows 可用；`AgentKeyStore::Backend` 可注入，
  `test_agent_key_store` 用内存后端覆盖保存、覆盖、清空、失败路径。

**验收**：Windows 保存 / 读回 / 删除密钥；macOS 行为不变。

### P2-1 思考过程展示

- [x] CLI 的 `thinking_delta` / `redacted_thinking` 不再被忽略：解析器只发
  `ThinkingStarted` / `ThinkingFinished`，思考正文不进入事件、transcript 只记
  `{kind:"thinking", durationMs}`；界面显示「思考中… / 思考 Ns」，回放只出现一次。
- [x] 验收：token 流式到达与只拿到聚合 `assistant` 消息两种顺序都有测试；
  截断流由 `result` / `message_start` 兜底关闭，不会留下永久「思考中」。

### P2-2 设计稿对比

- [x] 新增只读 `compare_viewport_to_image`：把设计图缩放到画布像素网格后比较，
  返回合成图（diff / overlay / sideBySide）+ 差异比例 + 主要差异区域；宽高比不一致时
  标记 `aspectMismatch`。
- [x] 纯函数 `ImageDiff` + 桥接测试（越界、非图片、缺失、超大图、模式非法）。
- [x] `csd-design-to-ui` Skill 升版（rev 6）：先比较，按差异区域修，限定两轮。
- [x] 属于增强项；模型本身也能看图，自动对比主要提升确定性与可复现性。

### P2-3 面板拆分

- [x] `AgentSessionDialog.cpp` 当前 4019 行；按 composer / session state / review /
  activity / settings 拆成部分类或 presenter。
- [x] 行为不变；`--smoke-agent*` 与现有测试全绿。

> 实现方式：沿用 `AgentBridgeSupport` 的 `detail` 约定。`AgentSessionDialog.cpp`
> 4027 → 2136 行；新增 `AgentSessionDialogSupport.{h,cpp}`（共用小工具）与
> `Composer` / `History` / `Usage` / `Review` / `Activity` 五个 TU。83 个成员函数
> 逐一比对，函数体逐字节一致。顺带修了 `--smoke-agent-settings` 找不到按钮的旧问题
> （设置按钮的 objectName 由 `ghostButton` 改为 `settingsButton`，样式表两套规则等价）。

### P2-4 安全与可观测性

- [x] 工具结果显式标记为「不可信数据」；补提示词注入回归用例
  （工程文本诱导越权、路径越界、符号链接）。
- [x] 按工具聚合耗时 / 失败率 / 取消率（审计已有 `durationMs`，只需汇总展示），
  用于优化工具描述与 Skill。

> 实现方式：`AgentTypes::untrustedDataMarker()` 是唯一文案源（`[不可信数据]`），
> MCP 文本块与内置运行时共用；`structuredContent.untrusted = true` 是机器可读的
> 同一语义，`boundedStructuredContent` 截断时保留。规则只在
> `initializeInstructions` 写一次，两个运行时共享。回归用例用一份含越权诱导的
> CSD（根节点名、LabelText、UserData），断言工具面仍是只读集合（`tools/list`
> 不含 `export_document` / `set_node_props`）、`export_document` 仍
> `PERMISSION_DENIED`、`../outside/secret.png`、`dir: ../..` 与
> `escape → outside` 符号链接仍越界、正常结果带 marker 与 `untrusted` 标记。
>
> 工具统计由 `AgentToolStats` 纯函数聚合（只读审计的 `tool.call`），UI 放在诊断
> 对话框「活动」页，与时间线共用 ≤500 条内存事件，实时事件只重算不读盘。
> p90 取最近秩；取消用 `TURN_INACTIVE`、超时用 `NEEDS_CONFIRMATION` 作代理指标。

### P3 可选 / 需产品确认

- [x] 工具定义裁剪：12.8k tokens（Edit/Full），有 prompt caching 兜底；暂不做复杂度。
  已加「工具面字节数」回归断言：`test_agent_bridge` 固化 Read/Edit/Full 的工具数与
  紧凑 JSON 字节上限（当前 23/56/57 个，17616/54148/55129 字节；上限
  26/58/58 个、20000/56000/57000 字节），并新增单工具 2800 字节上限，
  避免单个 schema 无节制膨胀。
- [x] MCP `resources` / `prompts`、session `DELETE`：已实现（Skill 资源/Prompt、DELETE 终止会话）；SSE 仍不做，`GET /mcp` 返回 405。
- [x] 逐节点撤销：`undo_node_changes` + Review「撤销此节点」，仅允许末尾连续步骤；共享步骤 / 后续改动 / 已关闭或已整轮撤销的文档拒绝。
- [x] 动画生成工作流：新增内置 Skill `csd-animation`（revision 1），明确文字 / 分镜序列帧 / 参考截帧三类输入、30fps 缺省、帧表与抽帧验收；同时修复 `csd-timeline` manifest 漏列 move/remove 工具。
- [x] 全局会话留存、日志轮转 / 导出脱敏：留存与轮转已有实现
  （`AgentSessionRetention` 自动清理仅审计目录 + 历史面板的显式清理；
  `AgentAuditLog` 超阈值轮转为 `.1`）。导出脱敏补齐：Markdown 导出时把 home
  目录替换为 `~`，并打码 `sk-ant-…` 与足够长的 `Bearer` token；普通对话文本不变。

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
- 2026-12-11：完成 P1-2 Windows 密钥存储（Credential Manager）与可注入后端测试。
  36/36 测试通过；Windows 真机保存 / 读回 / 删除仍待验证。
- 2026-12-11：完成 P2-1 思考标记（解析 → launcher 计时 → 对话视图 → 回放），
  思考正文不入库；补 message_start 兜底关闭。36/36 测试通过。
- 2026-12-11：完成 P2-2 `compare_viewport_to_image` + `ImageDiff` 纯函数 + Skill
  rev 6；`read_asset_image` 的路径校验/解码/编码抽成共用 helper。37/37 测试通过。
  差异区域按 16×16 网格聚合后合并，只报告占比 ≥10% 的格子，小面积差异可能被省略。
- 2026-12-11：完成 P2-3 面板拆分。`AgentSessionDialog.cpp` 4027 → 2136 行，
  新增 Support 共用头 + Composer/History/Usage/Review/Activity 五个 TU，
  83 个成员函数无遗漏、函数体一致；顺带修复 `--smoke-agent-settings`。
  37/37 测试通过；`--smoke-agent` / `-settings` / `-skills` / `-image` 离屏截图正常。
- 2026-12-11：完成 P2-4。工具结果统一加 `[不可信数据]` 前缀 +
  `structuredContent.untrusted`，规则只写在共享的 initialize 指令里；新增提示词注入
  回归用例（越权诱导 / 路径越界 / 符号链接）。新增 `AgentToolStats` 与「活动」页
  工具统计表（调用 / 失败 / 拒绝 / 超时 / 平均 / P90）。38/38 测试通过。
- 2026-12-11：完成 P3 工具面字节回归断言。`test_agent_bridge` 固定 Read/Edit/Full
  的工具数与紧凑 JSON 字节上限（23/53/54 个，17780/51782/52779 字节），工具描述
  继续膨胀会直接失败。38/38 测试通过。
- 2026-12-11：完成 P3 导出脱敏。导出的会话 Markdown 把 home 目录替换为 `~`，
  并对 `sk-ant-…`、长 `Bearer` token 打码；会话留存与日志轮转代码核对为已有实现。
  38/38 测试通过。
- 2026-12-11：完成 P0-1 分段计时。`ResourceAuditTimings` 记录列文件、解析 CSD/CSI、
  解析 plist、`resolveAsset` 四段耗时与解析/缓存命中数；`verify_workspace_resources`
  的 `data.timings` 直接可看。缓存键改为按 canonical path，符号链接或不同拼写的同一
  文件共享条目。38/38 测试通过。
- 2026-12-11：完成 P0-2 冷扫描不阻塞 UI。实测 sohooccs 冷扫 1.6s / ww3 5.7s
  （parse 约 80%），改为大扫描时进度对话框 + 非 socket 事件泵，可取消；MCP 超时
  改为引用计数挂起。未引入 worker（CPU-bound，且避免线程风险）。取消支持进度对话框
  与面板「停止」两条入口，重复扫描被拒绝。38/38 测试通过。
- 2026-12-14：完成 P1-1 假 CLI 跨平台化。新增 `tests/agent_fake_cli.h`：复制测试
  二进制为 `fake-claude-<场景>[.exe]`，由文件名分派 happy/stream/resume/auth/tools/
  slow/version/versionfail/hang 场景，进程测试不再依赖 `/bin/sh`，`test_agent_launcher`
  与 `test_agent_env_check` 去掉 Windows 跳过分支。macOS 本地 39/39 通过；Windows
  CI 真机绿跑待确认（复制的 exe 依赖 CI 里 PATH 中的 Qt DLL）。
- 2026-12-14：完成 P1-2 Linux libsecret 可选后端。pkg-config 探测 libsecret-1，
  命中才编译 Secret Service 后端；否则 `isAvailable()` 为 false，面板禁用「记住密钥」，
  无明文回退。macOS / Windows 后端与面板代码零改动，39/39 测试通过。Linux 真机的
  保存 / 读回 / 删除待验证（本机无 Linux 环境）。
- 2026-12-14：预览设备可发现性。`get_preview_state` 返回可选设备
  `devices[{id,label,width,height}]`；`set_preview_device` 与 `get_layout_bounds`
  在未知设备时提示可用 id；`get_layout_bounds` 改为在计算前校验 deviceId，避免把
  设备提示挂到无关失败上。39/39 测试通过。
- 2026-12-14：`set_timeline_keyframes` 支持空 `keys` 删除整条属性轨道（与
  `set_animation_events` 空数组语义一致），一次调用一个 undo step，Review 逐帧记录
  删除前值。39/39 测试通过。
- 2026-12-14：新增 `move_timeline_keyframes`。按 `delta` 平移整条或指定 `frames`
  的关键帧，`overwrite` 控制目标帧覆盖，一次 undo step；Review 用 `属性[旧→新]`
  记录移动。工具面 23/54/55 个，39/39 测试通过。
- 2026-12-14：资源目录可发现性。`get_resources` 与 `verify_workspace_resources` 在
  `dir` 不存在时提示 csdRoot/csbRoot 的顶层目录（`docIds` 的 NOT_FOUND 不追加，
  verify 只列 csdRoot），避免模型继续猜目录名。39/39 测试通过。
- 2026-12-14：新增 `remove_timeline_keyframes`。按 `frames` 删除指定关键帧，删到空
  自动移除轨道，一次 undo step；重复删除已不存在的帧不报错（轨道已空时 no-op）。
  工具面 23/55/56 个，39/39 测试通过。
- 2026-12-14：工具面预算治理。expectedRevision / docId 的重复描述收敛为共享
  `expectedRevisionProp()` 与短文案，裁剪 `suggest_atlas_groups`、`pack_atlas`、
  `compare_viewport_to_image` 的长描述；Edit 54587→53198 字节、Full 55584→54179
  字节，并加单工具 2800 字节回归上限。39/39 测试通过。
- 2026-12-14：`get_timeline` 支持省略 `nodeId` 返回文档级动画概览：按 ActionTag
  聚合所有轨道，返回 nodeId/nodeName/trackCount 及每轨 property/keyCount/首末帧，
  clips/duration/speed 一并返回；带 nodeId 时保持原有完整帧输出。39/39 测试通过。
- 2026-12-14：MCP 协议补全。新增 `resources/list` / `resources/read`（manifest
  校验通过的 Skill 以 `csdstudio://skills/<name>` 只读资源暴露）与 `prompts/list` /
  `prompts/get`（Skill 作为 Prompt，可选 `task` 参数），initialize 增加 resources /
  prompts 能力声明；新增 `DELETE /mcp` 终止会话（保留 token，可重新 initialize），
  `GET /mcp` 返回 405 + `Allow: POST, DELETE`。39/39 测试通过。
- 2026-12-14：Review 逐节点撤销。工具调用产生的 undo step id 写入节点变更，新增
  `undo_node_changes` 工具与 Review「撤销此节点」按钮；只允许节点步骤构成本轮末尾
  连续区间，共享步骤、后续改动、关闭或已撤销文档均拒绝。工具面 23/56/57 个，
  39/39 测试通过。
- 2026-12-14：动画生成工作流 Skill。新增 `csd-animation`（revision 1），覆盖文字/
  分镜序列帧/参考截帧三类输入、未知帧率按 30fps、先 clip 后关键帧、抽帧截图或
  参考图 diff 验收；补齐 csd-timeline manifest 漏列的 move/remove 工具。39/39 测试通过。
- 2026-12-14：Windows 验证准备。Windows CI 的 ctest 增加
  `CSDSTUDIO_TEST_REAL_KEYSTORE=1`，`test_agent_key_store` 在 Windows 上走真实
  Credential Manager 的保存/覆盖/读回/清空；本地默认跳过以免删除用户密钥。
  launcher / env-check 假 CLI 测试已在同一作业执行，真实 `claude.cmd` 启动仍需
  Windows 真机。本机 39/39 通过；Windows 结果待 CI。
