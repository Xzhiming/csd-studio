---
name: csd-animation
description: Build or revise a Cocos Studio timeline animation from a text brief, storyboard/sequence frames, or reference-video frames: plan a frame table, write property keyframes and clip ranges, then verify sampled frames visually.
revision: 2
---

# 适用场景

用户要求「做一个动画 / 让这个节点动起来 / 按这些帧还原动作 / 调整动画节奏」。
输入可以是文字描述、分镜图或序列帧、参考视频截帧。只负责时间轴动画；
静态界面搭建读 `csd-design-to-ui`，只查时间轴细节读 `csd-timeline`。

# 输入形态与缺省规则

1. **文字描述**：确认目标节点、动作、时长/节奏、是否循环、关键姿态（起点/中间/终点）。
   缺少时长或节奏时先问一次；不要自行假设一个很长的动画。
2. **分镜图 / 序列帧**：让用户给出图片路径与顺序（文件名排序或逐张列出）。先用
   `get_resources` 定位、`read_asset_image` 逐张查看，描述每帧的姿态差异，再定帧表。
   没有顺序信息时按文件名自然排序并说明。
3. **参考视频**：当前没有视频解码能力，也没有 Shell/ffmpeg 工具。只接受用户已经导出的
   截帧或带时间戳的截图；只给视频文件时，请用户先导出帧，不要尝试解码或执行命令。
4. 输入缺失或看不清时按「无法确认」处理；先问，不凭空生成动作。

# 前置检查

- 工具列表里必须有 `set_timeline_keyframes` / `set_animation_clip`；没有则说明是只读档位，
  请用户切到「可编辑（edit）」，不要声称已完成。
- `get_documents` + `get_editor_state` 确认目标文档与 revision；`get_hierarchy` /
  `find_nodes` 定位目标节点，不按名称猜节点。
- `get_timeline`（省略 `nodeId`）看全文档已有动画与 clips，避免覆盖无关轨道；
  再对目标节点读完整关键帧。
- `get_preview_state` 记录预览设备与分辨率；截图验证会用到。

# 帧表规划

1. 先确定 clip：没有就 `operation=create`，同次可设置整段动画的 `duration` / `speed`；
   已有 clip 时 **不要重复 create**（会返回 `INVALID_ARGS`），直接传 `duration` /
   `speed` 更新，改名用 `rename`，删除用 `remove`。片段起止帧创建后不能原地修改，
   需要调整范围时先 `remove` 再 `create`。
2. 帧率未知时按 **30 fps** 换算秒→帧，并在汇报里写明这个假设；用户给了帧号则直接用帧号。
3. 先写一张内部帧表：`frame | node | property | value | easing`。属性只允许
   Position / Scale / RotationSkew / AnchorPoint / Alpha / ZOrder / VisibleForFrame / CColor。
4. 起点与终点必须明确；循环动画首尾值一致或在汇报里说明刻意的差异。
5. 同一属性至少两个关键帧；不要用大量几乎相同的帧堆出「平滑」，优先用 `tween`/`easing`。

# 写入顺序

1. `set_animation_clip`：先定片段名称、起止帧、Duration、Speed。
2. 按节点、按属性写入 `set_timeline_keyframes`，每次调用带当前 `expectedRevision`。
   一次只处理一个节点的一个属性，便于定位失败与逐节点撤销。
3. 已有帧需要整体提前/延后时用 `move_timeline_keyframes`；删错帧用
   `remove_timeline_keyframes`；清空整条轨道用 `keys: []`。
4. `STALE_REVISION` / `STALE_NODE`：重新读 revision 与节点后再写一次，不原样重试。
5. 事件帧需要与动作对齐时用 `set_animation_events`；空数组删除整个事件轨道。

# 验证

1. 抽 3～5 个关键帧（起点、终点、至少一个中间帧）验证：优先用
   `capture_viewport(frames=[...])` 一次把多帧拼成一张图对比，免去逐帧
   `set_timeline_frame` + 截图；有参考图时优先 `compare_viewport_to_image` 看差异区域。
2. 再 `get_timeline` 读回：轨道、frameIndex、值、clip 起止与 Duration/Speed 必须与帧表一致。
3. 文字输入验收动作与节奏；图片/截帧输入验收姿态与时间点，允许风格差异但不能差在
   关键姿态或明显错帧。
4. `run_lint` 并修掉与本次动画相关的问题。

# 修正与预算

- 同一节点同一属性最多修正两次；整体最多两轮抽帧对比。
- 差异集中在关键帧姿态时改关键帧值；集中在中间过程时改 easing/tween，不要盲目加帧。
- 修不动就停止，汇报剩余差异与原因，不无限循环。

# 完成证据

- 帧表（可简述）与 `get_timeline` 读回结果一致。
- 至少 3 张抽帧截图；有参考图时给出差异比例或差异区域。
- 汇报包含目标节点 ID、clip 名称、时长/帧率假设、未完成项。

# 禁止事项

- 不修改与本次动画无关的节点、轨道或 clip；不删除用户已有动画。
- 不写不存在的属性轨道；不在同一批 keys 中重复 frameIndex。
- 不绕过工具直接改 `<Timeline>` 文本；不执行 Shell/ffmpeg 解码视频。
- 用户只要求「评估/看看」时不得写入。
