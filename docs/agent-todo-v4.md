# Agent 后续开发与优化 TODO（v4）

> 制定：2026-12-15
> v4 基于：对照 [IvanMurzak/Unity-MCP](https://github.com/IvanMurzak/Unity-MCP) 的三轮源码复核，以及本机真实审计日志统计。
> 关联文档：[TODO v3](agent-todo.md)、[Agent 功能设计文档](agent-design.md)。

## 0. 结论（先说重点）

当前最大的耗时是**模型串行写入的往返**，不是工具定义体积，也不是查询能力：

1. 同一轮里「写 → 写」连续出现 **94 次**，间隔中位 **4s**，合计约 **431s**，几乎全是模型往返。
   最长连续写入 **22 / 20 / 15 / 15** 次。
2. 典型模式是 `create_node` → `set_node_resource` → `set_node_props`：新建一个节点要 3 次调用。
   62 个被写过的节点里，**17 个**被不止一个工具改过。
3. 开了 shell 权限的会话里，`approve_permission` 被调用 **142 次**（Bash 41、Read 9、
   参数格式未解析出工具名 92），模型经常绕开编辑器工具。

所以 v4 的方向是：**减少写入调用次数**，并**查清模型为什么要用 shell**。

## 1. 测量数据

数据来源：`~/Library/Application Support/CSDStudio/**/events.jsonl`。

| 项 | 结果 |
| --- | --- |
| 样本 | 28 个会话、1075 条事件、804 次 `tool.call`、22 轮有工具调用 |
| 时间范围 | 2026-12-09 ~ 2026-12-14（12-09: 589 次，12-10: 105 次，12-11: 110 次） |
| 报错 | `NOT_FOUND` 176、`INVALID_ARGS` 3、`BUSY` 3、`PERMISSION_DENIED` 2、`OUT_OF_SCOPE` 2 |
| `STALE_REVISION` | **0 次**：模型严格串行写，每次带 +1 的 revision |
| 调用量前列 | `get_resources` 245、`approve_permission` 142、`verify_workspace_resources` 140、`set_node_resource` 42、`set_node_transform` 35、`read_asset_image` 29、`get_nodes` 17、`capture_viewport` 15 |
| 每轮调用数 | 中位 15、p90 44、最大 364 |
| 连续写入间隔 | 94 次，中位 4s，合计 431s |
| `approve_permission` 耗时 | 最长 5.2s / 6.0s / 6.0s / 11.3s / 22.1s |

> 样本偏小，且被一轮 364 次调用（221 次 `get_resources` + 138 次
> `verify_workspace_resources`，均在 12-09）严重拉偏。

## 2. 与早期判断的修正

| 早期判断 | v4 结论 |
| --- | --- |
| 照 Unity-MCP 做工具动态隐藏 / 按需展开 | **不做**。工具列表上有 `cache_control` 断点，会话中途增删工具会让缓存失效；v3 也已确认代理模型不能热加载工具定义。 |
| 同批并发写会被 `STALE_REVISION` 误杀 | **不成立**。日志里 0 次；只有将来改成并行执行时才需要处理。 |
| `find_nodes` 过滤太弱，是 token 黑洞 | **暂无数据支持**。`find_nodes` 不在前 25；`get_nodes` 17、`get_hierarchy` 9。 |
| `set_node_props` 与外观工具重复 | **不重复**。它只收 7 个杂项属性，管不了位置、尺寸、资源、文本、颜色、透明度。 |
| `get_resources` 猜目录、`verify_workspace_resources` 慢 | **已修**。176 次 `NOT_FOUND` 和 139 次 verify 都在 12-09，早于 v3 的按目录扫描（12-11）和目录提示（12-14）。需要复测，不需要再改。 |

## 3. 任务

### P0-1 `patch_nodes`：多节点、多属性、一次撤销

**问题**：除 `select_nodes` / `align_nodes` / `distribute_nodes` / `delete_nodes` /
`move_nodes` / `duplicate_nodes` 外，节点写工具都只接受单个 `nodeId`，且每个工具只管一类属性。
改 N 个节点的 M 类属性要 N×M 次调用、N×M 个撤销步骤。

**方案**：

- [x] 新增 `patch_nodes(docId, expectedRevision, patches[])`，每项
  `{nodeId, ...}`，字段覆盖 `name / position / size / anchor / scale / rotationSkew /
  flip / alpha / visible / color / text / fontSize / align / outline / shadow / props /
  resource / layout / scale9`。
- [x] 字段语义、校验和错误码复用现有单项工具的处理函数，不另写一套
  （`AgentNodePatch.cpp` 派发到子工具 handler）。
- [x] **先整体校验再写入**：任一项失败则整批不写，返回失败项下标与原因；
  语义错误（资源不存在等）在写入后失败时回滚整个合并步骤。
- [x] 整批合并为**一个撤销步骤**（`mergeKey`），撤销标签为「批量修改节点」；
  Review 整批成功后才按子工具产生的顺序逐条记录。
- [x] 设上限 200 项，防止一次调用撑爆撤销栈和 Review。
- [x] 现有单项工具保留，不改契约。
- [x] Skill（`csd-ui-composition`、`csd-design-to-ui`）改为优先用 `patch_nodes` 批量改。
- [x] 测试：多节点多属性（含 text / layout / scale9 / flip / anchor / scale）、
  部分非法时整批回滚且不留 redo、一次撤销完整还原、Review 记录完整、
  失败结果带 `currentRevision`、工具面字节回归上限同步更新。

**验收**：日志中 15+ 次的连续写入能压到 1~3 次调用；一次 `undo_turn` / Ctrl+Z 完整还原。
（实现完成，待 P1-2 复测确认实际压缩比。已知取舍：多节点共用一个撤销步骤，
Review 暂不支持对其中单个节点单独撤销。）

### P0-2 `create_node` 支持初始属性

**问题**：`create_node` 只接受 `name / ctype / position / size`，新建后必须再调
`set_node_resource`、`set_node_props` 等补属性。

**方案**：

- [x] `create_node` 增加可选初始字段，与 `patch_nodes` 共用同一套字段解析
  （`name / position / size` 仍是原有顶层参数，其余字段同 `patch_nodes`）。
- [x] 创建与初始属性合并为一个撤销步骤；初始属性失败时连创建一起回滚，
  且不破坏已有 redo 分支。
- [x] 测试：带资源 / alpha / visible / props 创建后一次撤销还原、
  非法资源时不创建节点、未知字段拒绝、`currentRevision` 回传。

**验收**：「新建 + 补资源 + 补属性」从 3 次调用变为 1 次。

### P1-1 查清模型用 Bash / Read 做了什么

**问题**：shell 权限会话里 Bash 权限请求 41 次、Read 9 次，另有 92 次参数格式未解析。
这些很可能对应编辑器工具缺的能力。

**方案**：

- [x] 补全 `approve_permission` 的审计字段，统一记录 `tool_name` 与命令摘要（脱敏），
  解决 92 次未解析的问题。
  （`tool.call` 与 `tool.confirm` 增加 `cliTool` / `cliSummary` 字段；命令里的
  `--token xxx`、`Bearer xxx`、`token=xxx` 在写入审计前统一脱敏。）
- [x] 从现有 transcript 中统计 Bash / Read 的具体命令，按用途归类
  （读 plist？查文件？批量改 XML？跑脚本？）。
- [x] 每类给出结论：补编辑器工具 / 写进 Skill / 保持用 shell。

**现有数据归类**（12-10 ~ 12-11，共 142 次 `approve_permission`，其中 Bash 68 次、
Read 16 次；旧日志 params 截断导致其中 7 次 Read 只能按残留的 `file_path` 识别，
统计脚本现已做同样的 `command`/`file_path` 兜底推断）：

| shell 用途 | 次数 | 处理方式 |
| :--- | ---: | :--- |
| 读工程源码 / 文本、目录探查（grep/sed/head/ls/git） | 47 | 保持用 shell（读外部工程代码，编辑器工具不应替代） |
| Skill 目录 / 脚本定位、读 Skill 文档与源码 | 40 | 写进 Skill：明确脚本路径与常用命令，减少模型自己找目录 |
| Spine / 图集文件检查（atlas、skeleton json） | 19 | 引导用 Skill 的 `inspect_spine.py`，并把它写进 Skill 常用命令 |
| 图片裁剪 / 放大后 Read 查看（sips/PIL） | 16 | **立项 P2-1**：`capture_viewport` 支持 `nodeId` / 区域截图，免去手工裁剪 |
| 读 Skill 产出的 layout / bindings JSON | 7 | 保持用 shell；Skill 里说明产出位置 |
| 直接解析 / 搜索 CSD XML | 5 | 部分可由 P3 `find_nodes` 属性 / 资源过滤覆盖，暂不单独立项 |
| 查 Claude 历史 transcript | 6 | 保持用 shell（CLI 自身行为） |
| 运行 Skill 脚本、复制 plist | 2 | 保持用 shell |

**结论**：没有大块“编辑器工具缺失”的证据。最明确的一项立项是「图片裁剪后读图」
（16 次），正好对应 P2-1；其余主要是模型不熟悉 Skill 脚本位置，应在 Skill 层面解决。

**验收**：得到一张「shell 用途 → 处理方式」的表，并据此立项。

### P1-2 修复后复测

**问题**：现有数据集中在 12-09 的一个重度会话，早于 v3 的多项修复。

**方案**：

- [ ] 用 v3 修复后的版本，跑 3~5 个典型任务（新建面板、按设计稿还原、批量换资源、
  做一段动画、资源校验）。
- [x] 复用本次的统计口径：每轮调用数、连续写入次数与间隔、报错分布、
  `get_resources` 的 `NOT_FOUND`、`verify_workspace_resources` 耗时。
  （已固化在 `scripts/agent_audit_stats.py`。）
- [ ] P0 完成后再跑一次同样的任务，对比调用数和总耗时。
- [x] 把统计脚本放进 `scripts/`，以后每次改工具面都能复跑。
  （`scripts/agent_audit_stats.py`，支持默认审计目录、指定路径、`--since/--until`、
  `--top`、`--json`。）

**验收**：有一份 P0 前后对比数据。

### P2-1 `capture_viewport` 增强

**依据**：`read_asset_image` 29 次、`capture_viewport` 15 次，用得不少但不是瓶颈。
P1-1 另有 16 次 shell 用途是“裁剪截图后用 Read 看细节”，说明整图返回后模型需要
自己放大局部。

- [x] 支持 `nodeId`：只截目标节点或子树（可选隔离渲染、透明底）。
- [x] 支持 `devices[]`：多个预览分辨率拼成一张图，一次看完适配。
- [x] 支持 `frames[]`：时间轴多个关键帧拼成一张图。

（实现：`SceneViewport::renderOffscreen` 离屏渲染，不依赖当前平移缩放；
`capture_viewport` 新增 `nodeId / transparent / devices / frames / maxEdge / docId`，
`AgentCaptureGrid` 负责网格拼图与标签；`devices × frames` 可组合，上限 24 画面。）

### P3 暂缓（没有数据支持，属于产品方向选择）

- [x] `find_nodes` 增加按资源 / 字体 / 可见性 / 文本过滤、指定返回字段、只返回数量。
- [x] `batch_edit`：支持 `$ref` 引用本批新建节点、`dryRun`。（在 `patch_nodes` 上实现：项内 `parentNodeId`+`ctype` 创建节点，`ref` 占位供后续 `nodeId: "$ref:<ref>"` 引用；`dryRun` 预演后回滚。）
- [ ] 放宽同批写入的 revision 检查（只在改成并行执行时才需要）。
- [x] `LiveContext.activeDocument` 补 `revision`（一行改动，收益小，可顺手做）。
- [x] 外部 MCP 持久模式：token 不随轮次失效、外部写入的撤销 / Review 归属、
  `GET /mcp` 返回 405 的客户端兼容性、一键生成 `.mcp.json` / `.cursor/mcp.json`。
  （实现：面板「更多 → 生成外部 MCP 配置」复用当前轮 token，向工程根写入并合并
  `.mcp.json` / `.cursor/mcp.json`（0600，保留其他 server；结束会话时恢复原文件、删除本次
  新建文件）；外部工具调用仍归入该轮 Review，可整轮撤销；生成后暂停面板发送，需「停止会话」
  结束外部连接；`GET /mcp` 405 + `Allow` 已有测试。token 生命周期仍是「面板会话内」而非
  应用重启后持久。）
- [x] 无头 CLI：统一 `lint / audit / export / render` 子命令，`--json` 输出（`CSDStudio --cli ...`，无显示环境自动用 offscreen）。
- [x] 模态弹窗看门狗：主线程被模态窗口卡住时快速返回 `EDITOR_BLOCKED_BY_MODAL`。

## 4. 建议顺序

1. P1-2 先用当前版本跑一轮基线（半天）。
2. P0-2 → P0-1（`create_node` 改动小，先做；字段解析写好后 `patch_nodes` 直接复用）。
3. P1-1 与 P0 并行。
4. P0 完成后再跑一次 P1-2，对比数据，决定 P2 / P3 做不做。

## 5. 进度记录

- 2026-12-15：P0-1、P0-2 实现完成（分支 `docs/agent-todo-v4`）。核心改动：
  `UndoStack` 支持 `mergeKey` 合并 + `discardRedo()`；
  `AgentNodePatch` 共享字段 schema / 校验 / 派发；`patch_nodes` 注册于
  `AgentToolsPatch.cpp`；`create_node` 接受初始字段。工具面 Edit 57 个 / 58010 字节、
  Full 58 个 / 58991 字节（预算 60000 / 61000 内）。39 项测试全部通过。
  下一步：P1-2 基线复测。
- 2026-12-15：P1-2 统计脚本落地（`scripts/agent_audit_stats.py`）。在现有历史日志上
  跑通（28 个会话 / 804 次工具调用 / 22 个有调用的轮次）：连续写入相邻对 99 次、
  中位间隔 4.0s、合计约 461s、最长连续写 44 次；`get_resources` NOT_FOUND 176 次
  （集中在 12-09 旧会话）；`verify_workspace_resources` 140 次（139 次带耗时统计、
  1 次失败），中位 1.3s、最长 73.6s。另加 `scripts/test_agent_audit_stats.py` 覆盖
  时间过滤、空 `turnId`、缺失耗时和 `--top` 校验。这批数据早于 v3 修复和 P0 改动，
  只作为脚本口径验证，不作为 P0 前后对比基线。
- 2026-12-15：P1-1 完成。`approve_permission` 的 `tool.call` / `tool.confirm` 审计新增
  `cliTool`（Bash/Read 等）与 `cliSummary`（脱敏后的命令摘要），命令内联密钥统一脱敏；
  统计脚本新增 `permissionTargets`。历史 142 次请求归类见表，结论：除“裁剪截图读图”
  16 次应归入 P2-1 外，其余主要是 Skill 脚本位置不清晰，不是编辑器工具缺口。
  下一步：P1-2 新基线采集 或 P2-1。
- 2026-12-16：P2-1 完成。`SceneViewport::renderOffscreen` 离屏渲染整场景 / 节点子树，
  支持设备预览布局覆盖、动画帧采样、透明底与 `maxEdge` 限幅；`capture_viewport` 新增
  `nodeId / transparent / devices / frames / maxEdge / docId`，多画面由
  `AgentCaptureGrid` 拼成网格并加设备/帧标签（`devices × frames` 可组合，上限 24）；
  三个 Skill（preview-verification / design-to-ui / animation）补充优先用法。测试：
  `test_scene_viewport` 覆盖整图/透明/节点隔离/帧采样/设备适配与状态还原，
  `test_agent_bridge` 覆盖参数校验、设备/帧拼图与组合；工具面 Edit 57 个 / 58996 字节、
  Full 58 个 / 59977 字节。下一步：P1-2 新基线采集，或按复测结果决定 P3。
- 2026-12-16：P3 顺手项：`LiveContext.activeDocument` 新增 `revision`，与写入工具返回的
  revision 口径一致；`test_agent_bridge` 补充断言。
- 2026-12-16：P3 `find_nodes` 扩展：新增 `resource / font / text / visible` 过滤、
  `fields` 指定返回字段与 `countOnly` 只返回数量；工具面 Edit 57 / 59510 字节、
  Full 58 / 60491 字节（预算 60000 / 61000 内）。
- 2026-12-16：P3 模态弹窗看门狗：`AgentBridge::dispatchTool` 检测到
  `QGuiApplication::modalWindow()` 时直接返回 `EDITOR_BLOCKED_BY_MODAL`，避免在
  模态弹窗嵌套事件循环中执行/写入；工具面字节不变，`test_agent_bridge` 补充断言。
- 2026-12-16：P3 `batch_edit` 完成（`patch_nodes` 扩展）：支持创建项
  （`parentNodeId`+`ctype`，可选 `ref` 占位）与后续 `$ref:<ref>` 链式引用，创建/修改
  仍合并为一个撤销步骤；新增 `dryRun` 预演（应用后回滚、成功或失败都还原 revision、不写
  Review，且无实际写入时不提示 redo 风险）。审查后补充 `NodeCreate` 效果标记。
  工具面 Edit 57 / 59640 字节、Full 58 / 60621 字节（预算 60000 / 61000 内）。
- 2026-12-16：P3 无头 CLI：新增 `CSDStudio --cli <lint|audit|export|render>`，支持 `--json` 机器输出、退出码 0/1/2、无显示环境自动切 offscreen；`scripts/test_headless_cli.py` 由 CTest 覆盖 lint / export / render / 错误路径（40/40 通过）。
- 2026-12-16：P3 外部 MCP 持久模式：新增 `AgentBridge::writeExternalMcpConfig` / `restoreExternalMcpConfig` 合并写入并快照 `.mcp.json` / `.cursor/mcp.json`（0600、保留其他 server、损坏 JSON 不改写，结束会话恢复原文件/删除新建文件），`AgentSessionDialog` 增加「更多 → 生成外部 MCP 配置」，复用当前轮 token，外部调用归入同一轮 Review/撤销；生成后暂停面板发送/重新开始，需停止会话结束外部连接；`GET /mcp` 405 兼容性已有测试。审查补充原文件备份恢复、consume 轮次换新 token、面板互斥。40/40 通过。
