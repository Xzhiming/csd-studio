# Agent 下周工作计划

> 周期：2026-12-08（周一）～ 2026-12-12（周五）
> 当前状态：P0a / P0b / P0 加固、P1 全部写入工具与 P2 工具面均已完成并提交；设计文档中的工具已全部注册，下一步转入端到端工作流验收与体验打磨。
> 关联文档：[Agent 功能设计文档](agent-design.md) 第 15 节分阶段实施计划。

## 周目标

P0b 收尾，让 Agent 能在 App 内一键拉起并完成真实只读会话；同时搭好 P1 的 Turn/撤销骨架，周五完成「读 → 改 → 撤销」演示。

## 周一 12-08 · P0b：AgentLauncher

- 新增 `src/app/agent/AgentLauncher.{h,cpp}`，用 `QProcess` 拉起 `claude`：
  - 参数：`--mcp-config <临时配置> --strict-mcp-config --tools "" -p --output-format stream-json --verbose`
  - 最小环境变量；token 只走配置文件，不进命令行
  - 找不到 `claude`、认证失败、启动超时都要有明确错误态
- 解析 stream-json 事件：`system/init`、assistant 文本、`tool_use`、`tool_result`、`result`
- 进程退出 / 窗口关闭 / App 退出时统一回收子进程并删除临时配置
- 验收：面板点「启动 Agent」后进程启动并收到 init 事件

## 周二 12-09 · P0b：会话界面与生命周期

- 会话页展示流式文本 + 工具调用卡片（工具名、OK/FAIL、耗时），支持取消和重新开始
- 把「复制命令」降级为兜底，主路径改为 App 内启动
- 用假 CLI（输出固定 stream-json 的脚本）做解析与生命周期测试
- 验收：真实 Claude Code 在 `SeaViewScene.csd` 上完成一次会话；退出 App 后无残留进程、端口、配置

## 周三 12-10 · P0 加固与验收

- 审计升级到设计 §10.4：按会话目录 `events.jsonl`，补 `callId`、参数/结果摘要、effects
- 补协议边角：通知请求鉴权顺序、`initialize` 携带 session 头的处理
- 跑完整 P0 验收清单（读文档 / 层级 / 选择 / 属性 / 截图；写工具不可见；无 shell / 文件工具；退出清理）
- 更新设计文档 P0 实施状态
- 验收：验收清单全过；全量测试 + 新增测试通过

## 周四 12-11 · P1：TurnManager 与 revision

- `CsdEditorSession` 增加 `revision`（用户编辑、Agent 写入、撤销/重做都 +1）
- 新增 `TurnManager`：开始/结束 Turn、保存 UndoStack 快照、支持「撤销本轮」
- `NodeRef` 稳定身份，补齐 `STALE_NODE` / `STALE_REVISION`
- 验收：revision 正确递增；本轮撤销后文件字节级还原；已关闭文档的 undo 明确禁用

## 周五 12-12 · P1：首批写入工具与 Review 最小版

- 首批写入工具：`set_node_transform`（位置 / 尺寸 / 缩放 / 旋转 / 锚点 / 透明度），视进度加 `rename_node`
- 写入全部走现有 `BytePatch` + `UndoStack`；权限档位与同步确认流程接通
- Review 面板最小版：变更节点列表、应用、撤销本轮
- 验收：读 → 改一个节点 → 撤销的完整演示；只读档位调用写工具被拒并有审计

## 本周不做

- P2 的适配布局（百分号 / 边缘 / 拉伸）、Skill 工程化
- `.csi` 编辑、Spine/Particle 内部数据

## 风险与处理

| 风险 | 处理 |
| --- | --- |
| Claude CLI 版本漂移 | stream-json 解析器保持宽容，假 CLI 测试兜底 |
| 子进程认证 | 沿用本机已登录的 Claude Code，不保存密钥；最小环境变量若影响认证，改为只剥离敏感项 |
| 撤销边界 | 关闭/重开文档无法跨会话撤销，按设计保持禁用 |
| 双仓纪律 | Agent 改动只提交私有库，公开库继续走 `public-local` 同步 |

## 周末验收清单

- [x] App 内一键拉起 Agent，会话流式显示工具调用
- [x] 只读档位下 12 个工具可用，写入工具不可见 / 被拒
- [x] 子进程无内置 Shell / 文件读写工具
- [x] 退出 App 后无残留进程、监听端口、临时配置
- [x] P1 首批写入工具可撤销，且撤销后 CSD 字节级还原

## 进度备注

- 12-08～12-10（P0b / P0 加固）：已完成并提交（`7c54d48`、`71bfcd1`、`3d22b59`）。
- 12-11（P1 骨架）：`revision`、`UndoStep` 归属、`TurnManager`、ChangeSet、`STALE_NODE`
  已完成，核心测试覆盖 revision 递增、轮次撤销字节级还原、已关闭文档禁用撤销。
- 12-12（P1 写入与 Review）：`set_node_transform`、`undo_turn`、`expectedRevision` /
  `STALE_REVISION`、`AgentBridge::turnReview`、会话页 Review 标签页（变更列表 /
  定位 / 前后值 / 撤销本轮 / 强制回滚）已完成；`test_agent_bridge` 覆盖只读拒写、
  STALE_NODE / STALE_REVISION、写后撤销与轮次撤销演示。
- 12-07 补：`rename_node`（写 `Name` 属性，Edit 档位、`expectedRevision` 校验、按轮撤销，
  Review 记录 before/after；同名调用为 no-op 不递增 revision）已完成并补测试。
- 12-07 续：结构编辑 `create_node`（ctype 白名单）/ `delete_nodes`（禁止根与祖先+后代）/
  `move_nodes`（禁止移入自身后代）已完成；批量先校验、失败回退，整轮撤销字节级还原，
  桥接测试覆盖创建、删除、移动、拒绝路径与撤销。
- 12-07 再续：`set_node_props`（属性白名单、未知属性拒绝、同值 no-op）与 `set_node_text`
  （文本/字号/对齐/描边/阴影，仅文本控件，颜色支持部分通道）已完成并补测试。
- 12-07 续三：`set_node_resource`（按 ctype 校验 slot、散图/图集自动识别、显式帧校验、
  清除槽位、同值 no-op；子 CSD 仅限 ProjectNode）已完成并补测试。
- 12-07 续四：`capture_viewport` 默认隐藏叠加层（选中框/网格/参考线/标尺），
  `includeOverlay=true` 时保留；`SceneViewport::grabViewport` 测试覆盖叠加层开关。
- 12-07 续五：`duplicate_nodes`（深拷贝为下一个同级，Name/Tag/ActionTag 唯一化，
  返回新节点 ID；禁止根与祖先+后代；批量失败回退）已完成并补测试。
- 12-07 续六：`select_nodes`（设置/清除编辑器多选，非撤销副作用，相同选择 no-op）
  已完成并补测试。
- 12-07 续七：`set_node_alpha`（Alpha 属性）与 `set_node_color`（CColor 部分 RGBA）
  已完成并补测试；`a` 通道不等同于节点 Alpha。
- 12-07 续八：`align_nodes` / `distribute_nodes`（委托画布选中项对齐/分布，
  `relativeTo=selection`，锁定节点跳过；位置逐节点记入 Review，可按轮撤销）
  已完成并补桥接与 SceneViewport 测试。
- 12-07 续九：只读补全 `get_atlas_frames`（图集帧矩形/源尺寸/偏移/旋转）、
  `get_timeline`（剪辑与按 ActionTag 过滤的轨道/关键帧）、`run_lint`
  （重新执行 CsdLinter 并刷新缓存）已完成并补桥接测试；只读工具现为 15 个。
- 12-07 续十（P2 遗留补齐）：`set_layout` 补 `percent` / `edge` / `stretch`；
  `duplicate_nodes` 补 `parentNodeId` / `index`；`align_nodes` / `distribute_nodes`
  补 `relativeTo=parent/canvas`；新增只读 `get_layout_bounds`（按预览设备的确定性
  布局返回世界包围盒）。均已补 `test_agent_bridge` 与 `test_scene_viewport` 覆盖；
  只读工具现为 16 个。
- 12-07 续十一（P2 时间轴写入）：`set_timeline_keyframes`（按属性类型 upsert，
  支持 tween/easing，无 ActionTag 时自动分配）、`set_animation_events`
  （整体替换 FrameEvent 轨道）与 `set_animation_clip`（片段增删改 + duration/speed）
  已完成并补桥接测试；整轮撤销后 CSD 字节级还原。
- 12-07 续十二（P2 保存与导出）：`save_document`（写回 `.csd`、clean no-op）与
  `export_document`（CSB/JSON、saveFirst、DOCUMENT_DIRTY、自定义 outDir 需 Full）
  已完成并补桥接测试；`diskHash` 外部修改校验见续二十三。
- 12-07 续十三（P2 Skill 体系）：新增 `AgentSkillLibrary` 与
  `packaging/agent/skills/manifest.json`，首批 6 个内置 Skill（UI 布局、文本字体、
  图集资源、时间轴、导出诊断、预览验证）；`initialize.instructions` 注入索引，
  `list_skills` / `read_skill` 按需读取，正文按 manifest `sha256` 校验，篡改后
  拒绝加载。只读工具现为 18 个。
- 12-07 续十四（P2 分页）：`get_hierarchy` 新增 `offset` / `limit`，对
  `rootNodeId` 的直接子节点分页，返回 `totalChildren` / `childrenReturned` /
  `hasMore`；不传分页参数时保持原有完整树结构。批量读已有 `get_nodes`，批量写
  已有 `move_nodes` / `delete_nodes` / `duplicate_nodes`。
- 12-07 续十五（P2 Activity）：新增 `AgentActivity` 读取审计 JSONL 尾部，
  `AgentBridge::auditEventLogged` 实时广播与 `recentAuditFilePaths` 回放最近会话；
  会话面板增加 Activity 页，打开时回放历史、之后实时追加，Review 与会话过程分离。
  会话持久化复用已有的 `sessions/<id>/events.jsonl`。
- 12-07 续十六（P2 open_document）：新增 `open_document`（Edit 档位），只允许
  `csdRoot` 内 `.csd`，相对路径按 csdRoot 解析；宿主无对话框打开/切换标签并返回
  稳定 `docId`。越界 `OUT_OF_SCOPE`、缺失 `NOT_FOUND`；已补桥接测试。
- 12-07 续十七（P2 set_preview_device）：按设备名切换适配预览（PreviewConfigure，
  Edit 档位），不修改文档、不进撤销栈；未知设备 `INVALID_ARGS`。已补桥接测试。
- 12-07 续十八（P2 verify_workspace_resources）：只读扫描工作区资源引用，支持
  `docIds` / `dir` / `limit`，返回问题列表、扫描计数与截断标记；路径输出为工程
  相对路径。只读工具现为 19 个。已补桥接测试。
- 12-07 续十九（P2 时间轴预览）：新增 `set_timeline_frame` / `play_timeline`
  （TimelineControl，Edit 档位），驱动活动文档动画预览的跳帧与播放/暂停；均不
  修改文档、不进撤销栈，结果附带 `previewState()`。已补桥接测试。
- 12-07 续二十（P2 set_scale9）：按宿主解析的图片/图集帧尺寸校验九宫格边距，
  写入与检视器一致的属性组；同值 no-op、失败回退，支持 `enabled=false` 关闭开关。
  已补桥接测试。
- 12-07 续二十一（P2 set_node_visible）：写 `VisibleForFrame`，同值 no-op、按轮
  撤销，Review 记录 before/after。已补桥接测试。
- 12-07 续二十二（P2 端到端验收）：`test_agent_bridge` 新增单轮 Full 档位闭环用例，
  依次跑通 `get_resources` → `create_node` → `set_node_resource`（图集帧）→
  `set_layout` → `set_scale9` → `capture_viewport` → `run_lint` →
  `export_document` → `verify_workspace_resources`，并校验 Review 顺序与整轮撤销
  后的字节级还原。
- 12-07 续二十三（P2 外部修改保护）：`EditorDocument` 打开/保存后记录源文件
  SHA-256；Agent 保存与导出 saveFirst 前检测磁盘变化，不一致返回
  `EXTERNAL_CHANGE` 且不覆盖；用户手动保存照常写回并刷新哈希。已补桥接测试。
- 12-07 续二十四（P2 项目级 Skill）：支持 `<project>/.csdstudio/skills`，默认关闭；
  工程设置中展示来源目录与各 Skill 的 revision/路径/sha256，用户确认后按工程根
  持久化信任；启用后同名覆盖内置，`list_skills` / `read_skill` 返回 `source`。已补
  单元测试。
- 12-07 续二十五（P3 冲突解决 UI）：用户保存、全部保存、关闭前保存时检测磁盘外部
  修改，提供「重新加载（丢弃修改）/ 覆盖保存 / 取消」；重新加载刷新标签、Lint 与
  视图。Agent 保存仍直接返回 `EXTERNAL_CHANGE`。
- 12-07 续二十六（P3 细粒度撤销）：`TurnManager::undoDocument` /
  `AgentBridge::undoDocument` 支持按文档撤销一次多文档轮次中的单份变更，其余
  文档不变；已撤销文档从整轮撤销中剔除，全部撤销后状态明确。Review 面板新增
  「撤销选中文档」，沿用轮次撤销的安全检查。已补核心与桥接测试。
- 12-07 续二十七（P3 内置 Agent）：新增 `BuiltinAgent`（Messages API + SSE，
  可注入传输层便于离线测试）与会话面板「运行方式」切换。内置模式复用
  `ToolRegistry` 工具面、`AgentBridge::callToolForTurn` 的权限/审计/Review、
  MCP initialize 的说明与 Skill 索引；默认模型 `claude-opus-5-5`，启用
  `fallbacks: default`。API Key 取自 `ANTHROPIC_API_KEY` 或面板输入且不落盘。
  `test_builtin_agent` 覆盖请求形状、分块 SSE、工具循环、轮次上限、取消、
  HTTP 错误与缓冲式响应。
- 12-08 续二十八（P3 多轮对话与用量）：内置 Agent 在同一会话内跨轮保留
  Messages API 历史；失败 / 取消 / max_tokens 截断的轮次回滚到上次成功历史。
  解析每次响应的 `usage`，累计输入 / 输出 / 缓存读 / 缓存写，按内置价格表
  估算本轮与会话费用，会话页「用量」行实时显示；未知模型只显示 token。
  请求前按预算（默认 200k tokens）估算上下文，超出时按整轮裁剪最早对话并在
  日志与对话页提示；「重新开始」清空历史与会话用量。CLI 模式仍每轮独立。
  历史截图不随轮次重复发送：非当前轮次的 `image` block 替换为文字说明；请求体
  另有字节上限（默认 24 MB），超限时从最旧截图开始省略，无图可省则返回
  `REQUEST_TOO_LARGE`。结束会话同样清空内置历史。「用量」行与 token 显示边界
  一并修正。`test_builtin_agent` 已补跨轮历史、取消回滚、裁剪、价格估算、
  旧截图清理与请求体超限覆盖。
- 12-08 续二十九（P3 稳定性与成本）：内置 Agent 对 408 / 429 / 5xx 与网络错误
  指数退避重试（默认 2 次，1s 起、上限 30s），已展示流式文本后不再重试；
  重试写入日志与对话页。请求加 prompt caching：tools 末尾 / system / 最后一条
  消息共 3 个 `ephemeral` 断点，仅作用于请求副本，历史不累积；缓存读写已计入
  用量与费用。`test_builtin_agent` 已补重试、重试耗尽、不重复文本与缓存开关。
- 12-08 续三十（P3 重试 / 缓存健壮性）：失败或被重试的请求只要已上报 `usage` 就结算
  token 与费用（取消、失败路径同样结算）；429 的 `Retry-After` 优先于指数退避，
  限幅 0–60s；工具循环内每次请求各自拥有重试预算；流式 `error` 事件中的
  `overloaded_error` / `rate_limit_error` / `api_error` / `timeout_error` 也按瞬时错误
  重试；400 且报错指向缓存策略时自动关闭 prompt caching 并立即重试一次，本会话保持
  关闭且不消耗重试预算。会话页新增对应日志与系统行。`test_builtin_agent` 已补网络
  错误重试、`Retry-After`、逐请求预算、失败请求用量、流式错误事件与缓存回退覆盖。
- 12-08 续三十一（P3 图片附件）：会话页支持添加/粘贴图片作为本轮指令附件（最多 4 张，
  最长边 2000px、单张压缩后 ≤3 MB），图片先于文本放入 user 消息，仅当前轮保留；
  CLI 模式禁用并忽略。`BuiltinAgent::start` 新增带 `PromptImage` 的重载，编码留在 UI
  层以保持运行时只依赖 Core/Network。`test_builtin_agent` 已补相应用例。
- 12-08 续三十二（P3 重试本轮）：启动失败或轮次失败后启用「重试本轮」，按保存的
  指令与附件快照重放为新的轮次；成功、结束会话或关闭面板清空快照，改过指令框时
  恢复原指令并记录日志。
- 12-08 续三十三（P3 Keychain）：`AgentKeyStore` 在 macOS 用 Security 框架保存 API Key，
  面板「记住密钥（钥匙串）」自动读回/保存/删除；其他平台禁用该选项，不回退明文存储。
- 12-08 续三十四（P3 指令框与 CLI 模型）：指令框由单行 `QLineEdit` 换成 4 行左右的
  `QPlainTextEdit`（回车发送、Shift+回车换行，高度随对话框伸缩），面板放大到
  1000×760，发送按钮贴在输入区右下角。CLI 模式新增「CLI 模型」可编辑下拉框
  （CLI 默认 / opus / sonnet / haiku，也可填完整模型 ID），启动时作为 `--model`
  传入；`AgentLauncher::argumentsFor` 增加可选 `model` 参数，为空时不传 `--model`，
  沿用 CLI 自身配置。init 事件里的 `model` 显示在「本次模型」行与日志、对话页系统行，
  CLI 未上报时回退到面板所选值。`test_agent_launcher` 新增 `argumentsFor` 的
  有/无/空白模型断言。
- 12-08 续三十五（P3 CLI 模型列表与代理）：新增 `AgentLauncher::readCliModelCatalog`，
  读取 `~/.claude/settings.json`（或 `$CLAUDE_CONFIG_DIR`）的 `model`、`modelPicker.options`
  与 `env.ANTHROPIC_BASE_URL`；「CLI 模型」下拉改为列出这份真实清单（含
  `provider/model[1m]` 形态的路由组），默认项标注 `CLI 默认 · <model>`，仍不传
  `--model`。面板每次显示时重新读取，选中项在刷新后保留；「本次模型」优先显示 init
  事件回报的实际模型，启动前显示 CLI 配置默认，代理地址写进下拉框提示。
  `test_agent_launcher` 新增配置解析用例（默认模型、代理、去重、空 ID、缺失/损坏文件）。
- 12-08 续三十六（P3 会话面板可停靠）：`AgentSessionDialog` 改为 `QWidget`，由
  `MainWindow` 的 `Dock_Agent` 承载，默认在「属性」右侧分栏；可拖拽到任意停靠区、
  与属性合并标签页、浮动成独立窗口，位置随布局记忆恢复。面板/桥接仍惰性创建，
  未启用 Agent 时显示停靠窗会自动隐藏；隐藏或关闭即 `endSession()` 回收进程与配置。
  视图菜单加入该面板开关，工具菜单入口改名「Agent 会话面板…」，布局预设不动它。
- 12-08 续三十七（P3 文案精简）：面板顶部说明压成一行（细节移入 tooltip），删除内置
  模式重复说明行；状态行简化为「运行中 / 就绪 / 异常 / 未启动 · 档位」，撤销说明移到
  tooltip；指令框预填与占位符、各按钮与下拉 tooltip、Review 状态文案一并缩短；
  内置模式与未启动时隐藏兜底命令行，不再显示解释性占位文字；「关闭」按钮改为关闭
  承载面板的停靠窗，避免只隐藏 widget 留下空停靠窗。
- 12-08 续三十八（P3 CLI 多轮会话）：CLI 模式成功结束一轮后记录 session id，下一轮
  以 `--resume` 延续对话（`AgentLauncher::setResumeSessionId` / `argumentsFor` 第四参），
  每轮仍传当前轮的新 `--mcp-config`（新端口新 token），实测 resume 不复用旧配置。
  失败 / 取消 / 崩溃 / 重新开始 / 结束会话 / 切换权限档位都会清空延续状态，下一轮
  开新会话；日志与对话页标注「延续会话」。`test_agent_launcher` 补 `--resume` 参数
  形状与两轮生命周期用例（第二轮必须带新配置路径、不带旧路径）。
- 12-08 续三十九（P3 CLI 环境自检）：新增 `AgentEnvCheck` 与面板「环境自检」按钮，
  顺序检查可执行文件、`--version`（10s 超时）、settings.json、默认模型、模型清单、
  代理 TCP 连通（3s 超时，不发请求不带凭据）；结果逐项进日志，摘要行显示通过/提醒/
  异常计数，完成后刷新模型下拉。不发起对话；结束会话取消自检且恰好回报一次。
  `AgentLauncher::childEnvironment` 公开化供探针共用。`test_agent_env_check` 覆盖
  健康/死代理/缺失/损坏/版本超时/取消六类场景，真实 CLI 探针六项全过。
- 12-08 续四十（P3 会话记录持久化）：`transcript.jsonl` 与 `review-<turnId>.json`
  写入审计同目录 `sessions/<id>/`，每个 transcript 变化点整文件重写，回合结束写
  Review 快照；工具输入只存实时卡片同款 240 字预览。面板「历史会话…」列出最近 5 个
  有记录的会话（带首条指令摘要），只读回放对话/Review/Activity，发送即退出回放。
  回放用私有 key 重建卡片（重复 callId 不互串），未结束调用回放为失败。
  `test_agent_conversation_view` 补往返/大字段/消毒/排序用例，真实面板探针跑通两轮
  持久化、回放与回放后继续对话。
- 12-08 续四十一（P3 设计图 → UI）：新增内置 Skill `csd-design-to-ui`（看 → 搭 → 拍
  → 修，含迭代预算与完成证据），manifest 升到 revision 2、共 7 个 Skill；面板内置模式
  增加「按设计图生成 UI」按钮，无附图先选图，模板带目标文档、张数、Skill 引用与
  自查/汇报要求（已有自定义指令需确认覆盖）。`test_agent_bridge` 补 Skill 数量/可用性、
  initialize 索引与模板断言；真实面板探针验证显隐与模板填充。打包脚本补复制
  `packaging/agent/skills`（此前发行版缺全部 Skill）。
- 12-08 续四十二（P3 CLI 真流式输出）：启动参数加 `--include-partial-messages`，
  `AgentStreamParser` 把 `stream_event` 的 `text_delta` 转成 `AssistantTextDelta`
  （思考 / 工具入参增量忽略），聚合后的 `assistant` 仍照常送达。对话页新增
  `appendAssistantDelta` / `finishAssistantText`：增量在同一气泡内原地增长，最终
  文本到达时替换气泡，不产生重复；工具卡片 / 系统行 / 用户消息结束当前流，空白首包
  不建空气泡。逐字增量不写日志、不重写 transcript，只在最终文本与回合结束落盘。
  `test_agent_stream_parser` / `test_agent_conversation_view` / `test_agent_launcher`
  补增量解析、气泡合并与假 CLI 顺序用例；真实 CLI（代理模型）探针实测 156 个增量
  在约 20 秒内陆续到达。
- 12-08 续四十三（P3 CLI 用量与费用）：`result` 事件的 `usage` 与
  `total_cost_usd` 解析进 `AgentEvent`，`AgentLauncher` 新增 `turnUsage` 信号；
  CLI 表单加「用量」行（本轮 token / 缓存 / 美元估算 + 会话累计），回合日志同步
  输出一行用量，重新开始 / 结束会话清零。未上报字段保持 -1，无报价的代理不显示
  费用。`test_agent_stream_parser` 覆盖有/无 usage，`test_agent_launcher` 断言
  信号值与假 CLI 往返。
- 12-08 续四十四（P3 跨重启继续会话）：会话目录新增 `session-meta.json`
  （运行方式 / CLI session id / 模型 / 档位 / 项目根 / 时间）。回合结束落盘，
  失败、取消、切档位写空 id 表示不可自动续；面板创建时只恢复本项目最新会话的
  transcript，并设好 `--resume`，发送即延续原 CLI 对话，新回合把合并后的
  transcript 与新的 session id 写入新审计目录。显式「重新开始 / 结束会话」删除
  meta，隐藏面板 / 退出应用保留。测试补 meta 往返、项目隔离、内置会话阻断回退、
  删除；真实面板探针验证恢复、`--resume` 旧 id、新 id 落盘与结束清除。
- 12-08 续四十五（P3 设计图读取与档位记忆）：新增只读工具 `read_asset_image`，
  支持 PNG/JPEG，按 `maxEdge` 缩放（默认 1600，超 4 MB 继续降档，解码先限制到
  4096），返回 MCP image content，CLI 模式下也能查看设计稿；路径规范化后必须位于
  csd/res 根内。`get_resources` 的路径改为相对资源根，可直接回传给读图工具。
  权限档位记入 `QSettings`，重启后保留；切档位保留同一 CLI 会话（档位按轮生效），
  不再为了开写权限丢掉上下文。`csd-design-to-ui` Skill 升 revision 2，前置检查
  写明读图与写权限步骤；manifest revision 3。`test_agent_bridge` 覆盖 20 个只读
  工具、缩放/图像内容、根外路径、非图片、缺失与根相对资源路径。
- 12-08 续四十六（P3 工具卡折叠）：工具卡头部改为可点的 `QToolButton`
  （`▸ 工具名` / `▾ 工具名`），参数与结果预览放进默认隐藏的 `toolDetails`
  容器，展开后缩进一级；运行中 / OK · ms / 失败状态始终留在头部。实时与回放
  卡片都默认折叠，不保存展开状态。`test_agent_conversation_view` 覆盖默认折叠、
  点击展开、再次收起与开关状态。
- 12-08 续四十七（P3 工具集指纹）：真实会话发现切档位保留 `--resume` 会让 Claude
  Code 在会话中途用 `deferred_tools_delta` 增删工具定义（API beta），代理模型只
  拿到名字、没有定义，开了可编辑仍只能读。现在 turn 成功时把当前档位
  `toolsJson()` 的 SHA-256 存入面板状态与 `session-meta.json` 的
  `toolFingerprint`；恢复会话时指纹不一致只回放 transcript，不设 `--resume`，
  下一轮新建 CLI 会话并在对话里说明。切档位、失败、取消、重新开始、结束会话
  都清空指纹；旧 meta 无指纹按不兼容处理。`test_agent_conversation_view` 覆盖
  指纹往返。
- 12-08 续四十八（P3 合图）：新增 `pack_atlas`（`AtlasWrite`，可编辑档位起）与
  `AtlasAuthoring`：校验 csiPath/images 在工程根内且存在，新建 `.csi` 模板或更新
  已有列表/边长/格式/间隔/旋转/裁剪，再由 `AtlasExporter` 生成 res png/plist；
  越界、缺图、输出冲突分别映射 `OUT_OF_SCOPE` / `NOT_FOUND` / `CONFLICT`，写文件前
  先校验全部输入。`MainWindow::packAgentAtlas` 先刷新打开的图集编辑器，生成后清
  资源缓存、刷新资源面板并重载编辑器。新增 `csd-atlas-packing` Skill，manifest
  revision 4；`csd-design-to-ui` revision 3 指向合图流程。`test_agent_bridge` 覆盖
  新建、重打包、读回帧、overwrite=false、越界与缺图。
- 12-08 续四十九（P3 新建文档）：新增 `create_document`（`DocumentOpen` +
  `DocumentSave`，可编辑档位起）：`MainWindow::createAgentDocument` 用
  `core::makeCsdTemplate` 生成 scene/layer/node 文档，路径必须在 csdRoot 内、父目录
  存在，已存在返回 `CONFLICT` 不覆盖；默认打开并返回 docId，打开失败删除刚写文件。
  `csd-design-to-ui` 升 revision 4，写明没有合适文档时先新建 scene；设计图一键模板
  同步提示。`test_agent_bridge` 覆盖新建、open 开关、重复路径、非法 kind 与缺参。
  另外「按设计图生成 UI」按钮移出内置表单：CLI 模式弹窗输入工程内图片路径，模板
  指导 get_resources + read_asset_image 查看后再搭建，不再只有内置模式可用。
- 12-08 续五十（P3 CLI 图片附件）：CLI 无法随指令接收 image block，此前附件只在
  内置模式生效。现在「图片附件」行移到通用表单，CLI 发送前把已编码图片暂存到
  `<temp>/csdstudio-agent-images`（`AgentPromptImages`：每轮先清理上一轮 `img-*`
  文件、权限 0600），并在指令末尾列出编号与绝对路径；`read_asset_image` 通过
  `AgentHost::extraImageRoots()` 只额外允许该目录，其余临时路径仍 `OUT_OF_SCOPE`。
  纯图片指令在 CLI 下也允许；「按设计图生成 UI」有附件时直接用附件（模板提示
  「路径见本轮末尾」），无附件才询问工程内图片路径；「重试本轮」按附件快照重新暂存。
  命令行附件行不再随运行方式隐藏，粘贴事件也不限于内置模式。`test_agent_bridge`
  覆盖暂存读图、上一轮清理、目录外拒绝与 CLI 模板文案。
- 12-08 续五十一（P3 面板 UI 重做）：原 Agent 面板把端点/token/配置/附件等十来个
  设置行全部铺在会话上方，像调试表单。重做为顶部状态卡（标题 + 彩色状态点 + 运行方式/
  权限）、默认收起的「设置」折叠区、标签页（会话 / Review / Activity / 上下文 / 日志，
  标签宽度自适应）、输入卡片（附件工具条 + 停止/重试/发送，无内容时发送禁用）、底部
  轻量操作区（历史会话 / 重新开始 / 复制命令 / 结束会话 / 关闭）。空会话显示引导页
  与三个起始建议（点击只填输入框）。增加局部 QSS（主色发送键、卡片、细滚动条）。
  会话视图新增空状态与 `suggestionActivated` 信号；`--smoke-agent` 可无交互打开面板
  并截图（跳过历史会话恢复）。现有 Agent 相关测试保持通过。
- 12-08 续五十二（模型选择 + token 控制）：模型下拉从「设置」移到输入卡片底部、
  紧邻发送按钮（主流 Agent 产品位置），CLI / 内置各一个按运行方式切换，选择与运行
  方式都写 QSettings 跨启动保留；内置预设标注费用档位，可手填代理模型 ID；运行中
  「停止」替换「发送」，失败后才出现「重试」；标题右侧显示「本轮 入 / 出 · $费用」
  徽标。降低 token：MCP structuredContent 40k 字符上限（超限给摘要、片段与
  分页提示），`get_hierarchy` 单次最多 300 节点并返回分页 warning，内置工具结果上限
  60k→40k，新增内置上下文预算下拉（64k/128k/200k，默认 128k）。
  `test_agent_bridge` 覆盖超限截断与正常返回。
- 12-08 续五十三（附件交互）：新增「截图」按钮截取当前视口；面板接受资源面板图片
  拖放与 Finder/浏览器文件拖放（自定义 resource MIME + text/uri-list），输入框上拖放
  也生效；附件在指令框上方显示 88×88 缩略图，每张带 × 单独移除，点击缩略图用应用
  内图片查看器打开原图（可缩放/平移）。`--smoke-agent-image`
  可在截图前向面板发送一次资源拖放事件，用于拖放与缩略图布局回归。
- 12-08 续五十四（会话 Markdown）：助手消息按 GitHub 风格 Markdown 渲染（标题 / 列表 /
  粗体 / 代码块 / 表格），单换行保留为换行；用户消息保持纯文本；气泡保留原始
  Markdown，右键「复制全文」。流式增量边到边渲染，最终文本到达后以聚合文本为准。
  `test_agent_conversation_view` 覆盖渲染、转义、换行与复制动作。
- 12-08 续五十五（工具截图内联）：`capture_viewport` / `read_asset_image` 返回的图片
  此前只有一行 `[image …]` 文本摘要。现在 `AgentStreamParser` 把 tool_result 里的
  image block 按 base64 解出（兼容扁平与 `source` 两种形状），经两种运行时的
  `toolCallFinished` 信号送到会话视图；工具卡片在头下方直接渲染 88×88 缩略图
  （不随详情折叠），点击用应用内图片查看器打开原图，与附件缩略图一致。图片字节
  只存在内存和模型请求中：transcript 仅记录 `hasImage` 标记，回放时显示「图片未随
  会话保存」（仅保留摘要），不会把 base64 写进 `transcript.jsonl`。
  `test_agent_stream_parser` 校验解码结果与摘要不泄漏 payload，
  `test_agent_conversation_view` 覆盖缩略图、transcript 无字节与回放占位。
- 12-09 续五十六（P3 历史会话继续）：历史会话列表与恢复扫描按工程 tag 前缀过滤，
  修复共用审计根目录时列出其他工程会话、并可能挤掉本工程最近记录的问题。选中
  可继续的 CLI 会话后可「继续此会话 / 仅回看 / 取消」；继续会恢复 transcript、
  用量与最近一轮 Review 快照，按 `canResumeSession` 校验工程、运行方式、会话 id
  与工具集指纹，下一轮经 `--resume` 接续。不可继续的会话在列表里标注原因并只读
  回看。用量随 `session-meta.json` 持久化（内置/CLI 都写），自动恢复与手动继续
  都显示累计 token/费用，下一轮继续累加。`test_agent_conversation_view` 覆盖
  前缀过滤、可继续判定分支与用量 meta 往返。
- 12-09 续五十七（P3 会话导出）：面板底部新增「导出会话」，把当前 / 回放 /
  恢复中的会话写成 Markdown：会话与用量元数据、对话与工具调用（OK/失败、耗时、
  参数/结果、未完成与截图占位）、Review 节点属性 before → after 与工具结果。
  导出为纯文本 `AgentSessionExport`（可单测），回放时读磁盘 transcript，避免
  把回放提示行写进导出；`AgentTranscriptStore::loadLatestReview` 统一读取最近
  一轮 Review 快照。`test_agent_session_export` 覆盖元数据、用量、工具状态、
  Review 差异与空会话。
- 12-09 续五十八（P3 图集自动建议）：新增只读工具 `suggest_atlas_groups`，扫描
  工程散图，跳过已登记在 `.csi` 的图片、`.csi` 导出的图集纹理，以及带 frames 的
  TexturePacker plist 图集纹理 / 帧，按目录 + 文件名前缀聚类，估算 2 的幂边长（70% 填充率、含 padding），超过 `maxSide` 时自动拆组，
  并返回 `packArguments`（`images` 复用同组字段，避免结果重复）；建议路径避开已有 `.csi`
  （加后缀），避免误改旧图集。超大/同类不足/无法读取的图片进入 `skipped`；
  `includePacked=true` 可重新分析已有图集。分组与边长估算为纯函数
  `AtlasSuggestion`，`test_atlas_suggestion` 覆盖前缀聚类、目录回退与重名、拆组、
  超大图跳过、组数上限与空输入；`csd-atlas-packing` Skill 同步补充建议步骤。
- 12-09 续五十九（P3 历史会话管理）：「历史会话」改为可搜索的管理窗口（时间 /
  标题 / 状态 / 条数，最多 100 条），搜索匹配标题、首条指令、时间、会话 id、目录名
  与不可继续原因；支持重命名（`session-meta.json` 的 `title`，留空恢复默认）与
  删除（二次确认，当前 / 恢复中 / 回放中的会话受保护）；当前会话的「继续」禁用。
  标题在新审计目录与「结束会话」后仍保留；对话框只返回选择，面板随后重新校验
  `canResumeSession`。
  `AgentTranscriptStore::sessionSummary` 提供条数、首条指令与 mtime，
  `test_agent_conversation_view` 覆盖摘要读取。
- 12-09 续六十（P3 会话费用预算）：「设置」新增费用预算（美元，0 = 不限制，跨启动
  保留），CLI 与内置 Agent 共用；实时显示已用 / 预算 / 百分比（顶部徽标也带
  「预算 N%」），80% 标黄并在轮次结束时提醒一次，100% 标红且下次发送前二次确认
  （默认取消），不硬性阻断。费用
  未上报时只提示、不误报超支；重新开始 / 结束会话或改预算会重置提醒。阈值逻辑抽成
  `AgentCostBudget`，`test_agent_cost_budget` 覆盖边界；新增
  `--smoke-agent-settings` 展开设置区截图。
- 12-09 续六十一（P3 资源引用反查）：新增只读工具 `find_resource_references`，
  按文件或目录反查 `.csd` / `.csi` 引用（`file` / `nodeName` / `referencePath`，
  目录匹配其下所有文件），支持 `limit` 与 `truncated`；工程资源根之外的路径
  （含 `..` 与目录符号链接）返回 `OUT_OF_SCOPE`。复用
  `ResourceAudit::findReferencesTo`，并用 `WorkspacePaths::toRelativeAssetPath`
  输出相对路径；引用来源按 canonical 路径过滤，符号链接到工程外的文档不计入。
  `csd-atlas-and-resources` Skill 升到 revision 3，`test_agent_bridge` 覆盖
  文件 / 目录查询、截断、越界拒绝、符号链接来源过滤与额外资源根。
- 12-09 续六十二（P3 微信式截图与标注）：新增 `AgentScreenshotAnnotator`（纯模型
  `AnnotationState` + 全屏叠加层 `ScreenCaptureOverlay` + 独立标注弹窗
  `ScreenshotAnnotatorDialog`）与 macOS 原生辅助 `AgentScreenshotMac`。macOS 启动截图前先
  校验「屏幕录制」权限（未授权时弹窗引导前往系统设置，避免系统静默仅返回桌面背景），
  静默 `screencapture -x -R` 冻结画面后通过 `NSScreenSaverWindowLevel` 与
  `CanJoinAllSpaces | FullScreenAuxiliary` 直接在当前空间进入微信式单步交互：4× 像素放大镜
  取色、拖拽框选、8 方向手柄缩放与整体移动、选区下方浮动矢量工具条与二级线宽/色板条
  （矩形 / 椭圆 / 箭头 / 画笔 / 马赛克 / 原位文字 / 序号气泡 / 撤销重做 / 复制 / 取消 /
  完成），双击或回车直接附到 Agent，右键逐级退回。面板保留单一「截图」按钮（无多余折叠
  项），附件缩略图新增「标」按钮支持二次标注。`test_agent_screenshot_annotator` 覆盖含
  马赛克在内的全部渲染与 overlay 交互流程，全量测试 33/33。
- 12-09 续六十三（P3 历史会话用量统计）：「历史会话」表格扩到 6 列，新增「用量
  （入/出）」与「费用」，读取 `session-meta.json` 的 `usage`（内置与 CLI 都会写），
  搜索与 tooltip 同步覆盖；底部汇总行显示会话数、输入 / 输出、缓存读写与已定价会话
  的估算合计，并跟随搜索结果（筛选时写「筛选 3 / 12 个会话」，只统计可见行；列表
  最多加载最近 100 个会话，触顶时改写「最近 100 个会话」，不把截断合计说成全部历史）。
  缺失用量写「—」、费用未上报写「未定价」、汇总只在有定价会话时给「估算 $X」并注明
  未定价数量；cache-only 显示「缓存 N」、cost-only 的 token 列留空。
  解析 / 聚合 / 格式化抽成 `AgentUsageStats`，面板原有 `formatTokenCount` /
  `formatCostUsd` 一并迁入共用；`test_agent_usage_stats` 覆盖缺失、部分、异常字段、
  各种定价组合与 100 条上限文案。
- 12-09 续六十四（P3 会话保留策略与清理入口）：修掉 `ensureAuditSession()` 的静默
  数据丢失——它原先只按数量裁剪每个项目的会话目录，不看目录里有没有对话，会连同
  `transcript.jsonl` / `review-*.json` / `session-meta.json` 一起删掉历史窗口与用量面板
  正在统计的内容。现在自动清理只删**没有对话记录的纯审计目录**（每项目保留最近 5 个），
  带对话记录的会话与面板正在写入的会话永不自动删除。新增 `AgentSessionRetention`
  纯函数（`staleAuditOnlySessions` / `clearableSessions` / `formatByteSize` /
  `cleanupConfirmText`）与 `AgentTranscriptStore::sessionRecords` /
  `removeSessionDirs`；历史窗口新增「清空本工程会话」，扫描本项目全部会话后报出可删
  数量与占用空间再二次确认，当前打开 / 恢复来源 / 回放中的会话保留，个别目录删除失败
  只提示失败数量。`test_agent_session_retention` 覆盖选择规则与格式化，全量测试 34/34。
- 12-09 续六十五（P3 档位与危险操作门禁）：面板档位下拉补上 `export` / `full`，
  `export_document`（`minProfile=Export`）与自定义 `outDir`（`Full`）终于可达；
  档位文案收敛到 `AgentTypes` 的 `profileLabel` / `profileDescription`，面板、导出
  记录与会话 meta 不再各写一份。`requiresConfirmation` 从「只写进 `_meta` 没人读」
  变成真门禁：`AgentBridge::dispatchTool` 在档位检查后调用
  `AgentHost::confirmToolCall`，`MainWindowAgentHost` 弹模态确认框（拒绝为默认按钮，
  120 秒倒计时后按超时处理），拒绝返回 `PERMISSION_DENIED`、超时返回
  `NEEDS_CONFIRMATION`、宿主无 UI 按拒绝处理；`delete_nodes` 补上
  `requiresConfirmation`，`undo_turn` 不再要求模型自报 `confirm`。等待确认期间
  `McpHttpServer` 暂停 30 秒请求超时（确认有自己的 120 秒预算），审计新增
  `tool.confirm`（`approved` / `denied` / `timed_out` / `unavailable`）并在 Activity
  显示「危险操作确认」。`test_agent_bridge` 覆盖批准 / 拒绝 / 超时 / 无 UI 四种决策、
  确认参数透传与 Export 档位的工具列表，全量测试 34/34。
- 12-09 续六十六（Skill 与上游同步）：app 的 Agent 只读 `packaging/agent/skills`，
  `~/.claude/skills/cocos-ui-rebuild` 里的斜体与像素测坐标规则从未同步过来，重建
  倾斜文字时只能输出直立文本、坐标靠肉眼摆。`csd-text-and-fonts` 补「斜体」一节
  （单边 `RotationSkewX`，经 `set_node_transform` 的 `rotationSkew`，7–10°、±45° 内），
  `csd-design-to-ui` 补「坐标与样式还原」（按像素量包围盒、显式 `AnchorPoint`、样式
  不切图），manifest 升到 revision 8。新增 `packaging/agent/skills/check_sync.py`：
  按规则表比对上游 Skill，并校验每个 Skill 的 sha256 与 frontmatter/manifest revision；
  注册为 CTest `agent_skill_sync`，没有 `~/.claude/skills` 时只跳过上游比对、仍校验 manifest。
- 12-09 续六十七（内置 Agent 跨重启继续对话）：此前只有 CLI 会话能 `--resume`，
  内置运行时的 Messages API 历史从未落盘，重启后从零开始。回合成功结束时把
  `BuiltinAgent` 的 `history_` 以 `conversation.json`（`QSaveFile` 原子写）存进会话
  目录；`BuiltinAgent::restoreConversation()` 校验角色与内容并把纯字符串 content
  归一成 block 数组，坏文件拒绝加载、原对话不受影响。`canResumeSession()` 增加
  `sessionDir` 参数并按 `runMode` 分别要求 CLI session id 或 `conversation.json`；
  `resumableCliConversation` 改名为 `resumableConversation`，本项目最新的会话决定
  能否续接，内置会话不再只是「阻断回落」的占位。面板的「继续」与启动自动恢复都会
  切回对应运行时；`seedSessionUsage()` 让内置会话的 token/费用从保存值继续累加，
  「结束会话」删除 `conversation.json` 但保留 transcript 供回看。
  `test_builtin_agent` 覆盖恢复后继续、坏条目拒绝与用量播种，
  `test_agent_conversation_view` 覆盖内置会话的可续判定与最新会话扫描。
- 12-09 续六十八（Skill 多来源与可视管理）：此前 app 只认 `packaging/agent/skills`
  与工程目录，上游 `~/.claude/skills/cocos-ui-rebuild` 的改动只能靠手抄，`check_sync.py`
  也只能窄口径比对。现在 Skill 库新增用户级来源：`~/.claude/skills`（Claude 规范目录，
  无 manifest、按 `SKILL.md` frontmatter 解析）与 `~/.csdstudio/skills`（管理器写入与
  复制落点），可用 `CSDSTUDIO_USER_SKILLS_DIR` 覆盖。合并优先级 工程 > 用户 > 内置，
  被覆盖的同名条目仍保留但标记 `shadowed`，不进模型索引、`list_skills`/`read_skill`
  也不返回。新增「技能」管理器对话框：按来源列出全部 Skill 与状态，支持打开/编辑
  （内置先复制到用户目录，绝不动安装包）、新建用户 Skill、刷新。`agent_bridge` 覆盖
  用户级覆盖内置、shadow 标记、索引 `[user]` 标注与内置复制到用户目录。
- 12-10 续六十九（历史会话全文搜索）：历史窗口此前只搜索表格里的摘要字段
  （标题 / 首条指令 / 时间 / 状态 / 用量 / id），对话里说过什么搜不到。
  `sessionSummary()` 本来就要流式读一遍 transcript，现在同时收集用户与助手正文
  （逐条 2000 字、整体 20000 字封顶，避免长会话撑大内存索引），存进
  `SessionSummary::searchText`；历史窗口把它挂在行数据上参与过滤，搜索框提示改为
  「标题、对话正文、时间…」。`test_agent_conversation_view` 断言摘要同时索引用户
  指令与助手回复。
- 12-10 续七十（整轮撤销支持重做）：`UndoStack` 新增 `redoRange` / `commitRedoRange`，
  `CsdEditorSession` 新增 `redoTurnStepCount` / `canRedoTurn` / `redoTurn`：只重做
  撤销游标之上连续属于该轮的步骤，一次 revision 递增；撤销后一旦有新编辑截断撤销栈，
  重做自然失效，不用另存重做计划。`AgentBridge::redoTurn` / `canRedoTurn` 逐文档
  校验后应用并写审计 `turn.redo`；新增 `redo_turn` 工具（Edit 档位、需确认、
  与 `undo_turn` 对称）与 Review 页「重做本轮」按钮（状态行区分「已撤销，可重做」）。
  `test_agent_bridge` 覆盖撤销→重做还原、二次重做拒绝与重做后再次撤销。
- 12-10 续七十一（确认前先校验）：`ToolRegistry` 新增只读的 `Validator` 钩子，
  `AgentBridge::dispatchTool` 在档位检查之后、确认弹窗之前执行它——注定失败的
  调用（参数缺失、轮次不存在或进行中、revision 过期、本轮已不可撤销/重做）直接
  返回错误，不再让用户去批准一个必然失败的操作。`delete_nodes`、`undo_turn`、
  `redo_turn` 各自挂上校验器；`test_agent_bridge` 断言这些错误路径不会触发
  `confirmToolCall`，而仍然可行的调用照旧弹窗。
- 12-10 续七十二（Skill 索引可按需关闭）：用户级目录会把 `~/.claude/skills` 里
  与工程无关的 Skill 一并注入模型索引，每轮都付描述 token。管理对话框新增「索引」
  勾选列（写入 `QSettings` 的 `agent/skills/indexDisabled`），`skillIndexText()`
  跳过被关掉的条目；Skill 仍可用 `read_skill` 读取，`list_skills` 照常返回。
  `test_agent_bridge` 断言关闭后索引里不再出现该条目、重新打开后恢复，并把
  QSettings 指向临时目录以免受开发者本机配置影响。
- 12-10 续七十三（Agent 面板按成熟产品重做布局）：去掉常驻的两行设置表单和五标签页，
  主页只留「单行头部（标题 / 状态 / 用量 / 设置）+ 对话 + 输入卡片 + 轻量底栏」。
  运行方式、MCP 端点、费用预算、API Key、上下文预算、环境自检与兜底命令收进设置
  对话框，「诊断信息…」再开只读窗口放上下文与日志；权限与模型下拉移到输入框底栏，
  附件按钮缩成 chip 行（粘贴、清除不再各占一个按钮），导出 / 重新开始 / 复制命令并入
  「更多」菜单。`--smoke-agent-settings` 改为点击设置并截取对话框。
- 12-10 续七十四（Skill 管理补全增删查改）：对话框按 Claude / Codex 的 Skill 列表形态
  重做——顶部搜索（名称 / 描述 / 来源 / 路径，仅隐藏行、保持行号与库索引一致）、
  选中行显示详情（描述 / 路径 / 可用工具 / 不可用或被覆盖原因）、新建 / 编辑 / 删除
  三个操作按钮（删除默认禁用，内置不可删，用户与工程 Skill 删除前二次确认）。
  新增 `AgentSkills::deleteSkill`：拒绝内置条目，且只允许删除位于用户目录或本工程
  Skill 根之下的目录（canonical 路径校验），删掉同名用户覆盖后内置版本自动恢复。
  `test_agent_bridge` 覆盖复制后删除恢复内置、内置删除被拒。新增
  `--smoke-agent-skills` 用于截图该对话框。
- 12-10 续七十五（附带的截图可以复制出来）：输入框只处理了粘贴，截图附件没有复制出口。
  现在指令框内未选中文本时 Cmd/Ctrl+C 复制待发送的截图；缩略图右键菜单提供
  复制图片 / 查看大图 / 标注 / 移除；图片查看器顶部新增「复制图片」按钮与同一快捷键，
  复制的是全分辨率原图。`test_resource_panel` 断言查看器复制后剪贴板里确有图片。
- 12-10 续七十六（修复 Skill 管理点击崩溃）：崩溃报告显示
  `createAgentSkillsDialog::$_9` 在选中行时触发（EXC_BAD_ACCESS）。原因是该函数里所有
  信号处理都用 `[&]` 捕获栈上局部变量；对话框一旦比函数活得久（`createAgentSkillsDialog`
  返回后由调用方 show，例如冒烟截图路径），选中行就会解引用悬空引用。改为按值捕获
  所需控件指针，行 → Skill 的查找抽成 `skillAtRow(QTableWidget*)` 自由函数；
  `--smoke-agent-skills` 增加选中第 2 行的动作作为该路径的回归验证。
- 12-10 续七十七（Skill 优先级可定、工程 Skill 可改可删）：默认 工程 > 用户 > 内置
  仍保留，但同名条目新增「优先使用」——按名字把胜出来源钉到任一来源
  （`QSettings` 的 `agent/skills/sourceOverride`，再点一次恢复默认），refresh 时
  以覆盖表决定 shadow，而不是只认加载顺序。工程 Skill 就地编辑后 manifest 哈希会
  失配，新增「更新哈希」把它重算并递增 revision；`deleteSkill` 删除工程 Skill 时
  同步从 manifest 移除条目，避免刷新后留下「无法读取 SKILL.md」的僵尸条目。
  `test_agent_bridge` 覆盖钉住内置覆盖工程版本、恢复默认、改后修复哈希、删除并移除
  manifest 条目。
- 12-10 续七十八（对话里的工程路径可点开）：回复正文里的 `*.csd` / `*.csi` / `*.csb` /
  `*.png` / `*.jpg` / `*.plist` 路径在渲染前被包成 Markdown 链接（代码围栏内跳过），
  气泡 QLabel 打开 `linkActivated` 并转发 `AgentConversationView::pathActivated` →
  `AgentSessionDialog::filePathActivated` → `MainWindow`：文档进画布标签页，图片进
  图片查看器，相对路径按 `csdRoot` / `csbRoot` 解析，找不到时写日志而不是静默失败。
  历史回放走同一视图，因此同样可点。顺带修正输入框 Cmd/Ctrl+C 的误触发：只有输入框
  完全没有文字时才复制待发送截图，有文字时保持正常文本复制。
  `test_agent_conversation_view` 断言路径变成链接、代码围栏内的路径不变。
- 12-10 续七十九（修对话链接点开报「找不到路径」）：模型写的
  `[DepartureSupport.csd](/Volumes/.../DepartureSupport.csd)` 被路径化处理又包了一层
  ——可见文件名变成相对链接 `[DepartureSupport.csd](DepartureSupport.csd)`，嵌在原来的
  绝对链接里，点击命中的是内层相对 href，按工程根解析自然找不到。现在跳过已经位于
  Markdown 链接文本或目标里的路径；同时允许正文里的绝对路径（`/Volumes/…`、`C:/…`）
  参与链接化。`test_agent_conversation_view` 断言绝对链接保留自己的 target、文件名
  不会被包成第二层链接。
- 12-10 续八十（历史对话可选中复制）：对话气泡、系统行、工具卡参数/结果统一走
  `enableTextCopy()` —— 可选文本、`ClickFocus` 后 Cmd/Ctrl+C 生效、右键菜单提供
  「复制选中 / 复制全文」（助手气泡复制原始 Markdown，其余复制显示文本）。原先
  只有助手气泡有一个不可选的 `复制全文` QAction，用户气泡与系统行完全没入口。
- 12-10 续八十一（预览直接显示）：对话气泡与工具卡里提到、且能解析到的图片文件
  （Markdown 图片或裸图片路径）在文字下方渲染缩略图，点击按原路径打开查看器；
  流式回复在 `finishAssistantText` 收尾后再补缩略图，避免最后一段增量里的路径被漏掉。
  解析器由 MainWindow 与点击打开共用同一份 `resolveConversationPath`，预览不会为
  打不开的路径生成。
- 12-10 续八十二（工具调用行紧凑化）：工具卡去掉边框与卡片内边距，改为 11px 单行
  常驻样式；连续同名工具调用折叠为一行并显示 ×N（被折叠的卡片保留状态用于展开/
  回放），12 次 set_node_resource 从 12 行收缩为 1 行。
- 12-10 续八十三（按 Codex 形态收敛工具行）：去掉自创的「×N 折叠」与分组状态，
  改为 Codex 式单行 `• tool(短参数)`，展开为 `▾ tool(参数)` + 缩进详情；行样式保持
  无边框、11px、状态右对齐。
- 12-10 续八十四（工具行按 Codex 分组）：按工具名前缀归入 Explored / Edited /
  Ran 三类，连续同类调用共用一个 `• Explored` 之类标题，明细行以 `└` 前缀缩进并
  默认展开；不同类别之间断开。移除上一版自创的中文分组标题。
- 12-10 续八十五（过程分组折叠修复）：分组折叠回调改为捕获本组自己的标题/容器，
  不再读成员变量（成员指向当前组，导致点了合不上、且可能解引用已销毁的组）；
  回合结束后把本轮分组统一折叠为 `▸ 标题`，再点可展开；`turnGroups_` 改用 QPointer，
  `clearConversation` 一并清空。
- 12-10 续八十六（气泡改为 Codex 桌面端形态）：用户消息右对齐、深灰低对比气泡
  （14px 圆角、无描边、最大宽度 520）；助手消息去掉底色与边框，作为纯文本回答；
  工具行保持 •/└ 折叠结构。
- 12-10 续八十七（分析过程按 Codex 分层）：一个回合的全部工具活动收进「用时 Ns」
  折叠区（运行中为 `▾ 分析过程`，回合结束折叠为 `▸ 用时 12s`，可再展开）；区内仍按
  Explored/Edited/Ran 分组、`└` 明细行。折叠回调捕获本节控件，避免回合结束后无法
  重新展开。
- 12-10 续八十八（去掉 Review / Activity 标签页）：对话与改动视图改为同一栈切换，
  底栏「本轮改动 / 返回对话」一个按钮进出；Activity 移入「设置 → 诊断信息」第三个
  标签，作为调试信息而非主界面。
- 12-10 续八十九（省 token 第一轮）：Skill 索引只保留可用条目、描述截到 120 字
  （本机 12 个 Skill 省约 250 字符）；内置 Agent 单条工具结果上限 40000→16000 字符，
  并对更早轮次的长工具结果做「已省略，原 N 字符」压缩（保留轮次、去掉载荷），
  写入日志。这样同样的预算能多留几轮对话。
- 12-10 续九十（上下文用量与压缩会话）：头部显示 `上下文 12.3k / 200k（6%）`——
  内置通道用 estimatedContextTokens/预算，CLI 通道用上一轮上报的输入 tokens 近似；
  更多菜单新增「压缩上下文」，把较早轮次合并成一条用户请求摘要（保留最近一轮），
  压缩后同步 history_ 供面板落盘，并在对话里留一行系统提示；新增
  testConversationCompaction 覆盖摘要内容、轮次计数与幂等行为。
- 12-10 续九十一（自动压缩 + 更大预算档）：内置通道在即将超出预算时先压缩较早
  轮次（与 Claude Code 自动 compaction 一致），仍超预算才丢弃整轮；上下文预算新增
  400k 与 1M 档，并在提示里说明这只是本地裁剪阈值。
