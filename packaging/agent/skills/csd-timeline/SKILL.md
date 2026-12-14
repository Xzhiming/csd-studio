---
name: csd-timeline
description: Author Cocos Studio animations safely: ActionTag binding, property tracks, key frames, tween/easing, track overview, retiming and removal, FrameEvent markers and clip ranges.
revision: 2
---

# 适用场景

新增或修改节点动画：位移/缩放/旋转/锚点/透明度/ZOrder/可见性/颜色关键帧，事件帧，动画片段与时长/速度，以及关键帧的平移/删除。

# 前置检查

- `get_timeline(docId, nodeId)` 读取该节点的 ActionTag、轨道、关键帧与 clips。
- 不确定哪些节点有动画时，省略 `nodeId`：返回全文档概览 `nodes[{nodeId,nodeName,actionTag,trackCount,tracks[{property,keyCount,firstFrame,lastFrame}]}]`，再按 nodeId 读取完整关键帧。
- 节点没有 ActionTag 时可以写入关键帧，工具会分配唯一值并返回 `assignedActionTag=true`；之后复用该值。
- 关键帧 frameIndex 必须是非负整数；时间轴以 ActionTag 关联，不按节点名。

# 标准流程

1. 读时间轴，确认目标属性与已有帧；大文档先用概览模式定位带动画的节点。
2. 写关键帧：`set_timeline_keyframes(nodeId, property, keys[])`
   - 值类型：Position/Scale/RotationSkew/AnchorPoint 用 `{x,y}`；Alpha/ZOrder 用数字；VisibleForFrame 用布尔；CColor 用 `{r,g,b,a}`。
   - 可选 `tween`（默认 true）与 `easing{type, points}`；不传 easing 时保留原曲线。
   - `keys: []` 表示删除该属性整条轨道。
3. 调整已有帧：`move_timeline_keyframes(nodeId, property, delta, frames?)` 平移整条或指定帧，`overwrite` 控制目标帧覆盖；`remove_timeline_keyframes(nodeId, property, frames[])` 删除指定帧，删到空时整条轨道移除。
4. 事件：`set_animation_events(nodeId, events[{frame,value}])`，空数组删除 FrameEvent 轨道。
5. 片段：`set_animation_clip(operation=create|rename|remove, name, ...)`；`duration` / `speed` 可同次设置。
6. 读回 `get_timeline` 校验关键帧与片段。

# 工具白名单

`get_timeline` `set_timeline_keyframes` `move_timeline_keyframes` `remove_timeline_keyframes` `set_animation_events` `set_animation_clip` `get_node`

# 完成证据

- 读回目标属性轨道包含预期 frameIndex/value。
- 片段名称与起止帧、Duration/Speed 与请求一致。
- 需要视觉确认时结合截图/预览验证。

# 常见错误与重试上限

- `INVALID_ARGS`：值类型与 property 不匹配，frameIndex 重复/越界，或目标帧已有关键帧且 `overwrite=false`；修正后重试一次。
- `CONFLICT`：写入失败已回退，不要原样重复调用。

# 禁止事项

- 不写不存在的属性轨道（FileData/BlendFunc 的动画值不在白名单内）。
- 不在同一批 keys 中重复 frameIndex。
- 不绕过工具直接改 `<Timeline>` 文本。
