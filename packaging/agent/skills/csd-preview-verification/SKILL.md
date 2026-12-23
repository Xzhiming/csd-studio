---
name: csd-preview-verification
description: Verify layout changes against preview devices and viewport captures before claiming a UI task is done.
revision: 2
---

# 适用场景

调整位置/尺寸/锚点/百分比/贴边后需要确认实际效果；交付前做视觉自检。

# 前置检查

- `get_preview_state` 读取当前预览设备与 viewport 状态。
- 用 `get_documents` + `get_editor_state` 确认目标文档就是正在预览的文档。
- 布局类改动的期望值先由 `get_layout_bounds(deviceId)` 给出，不要凭截图猜数值。

# 标准流程

1. 读取设计尺寸与目标设备：`get_preview_state`。
2. 数值验证：`get_layout_bounds(docId, deviceId[, nodeIds])`，检查世界坐标 box 是否在画布内、同排元素是否重叠。
3. 视觉验证：`capture_viewport(includeOverlay=false)` 获取干净截图，与期望布局对照。
   跨设备关键断点用 `capture_viewport(devices=[...])` 一次拼合对比；只看某个节点或子树时用
   `capture_viewport(nodeId=...)`（可加 `transparent=true`），不要用 shell 裁剪截图。
4. 若不一致：回到 `get_node` / `get_hierarchy` 定位属性，修正后重新验证（最多一轮）。
5. 交付时说明验证用的 deviceId 与关键 bounds。

# 工具白名单

`get_preview_state` `get_layout_bounds` `capture_viewport` `get_node` `get_hierarchy` `get_editor_state`

# 完成证据

- 截图中目标元素可见且未被裁切/遮挡。
- `get_layout_bounds` 的坐标与尺寸符合设计尺寸比例。
- 记录所用 deviceId；跨设备关键断点（如 iPhone 与 iPad）至少各验证一次。

# 常见错误与重试上限

- `UNSUPPORTED`：当前环境无预览设备或无法截取；报告限制，不要声称已视觉验证。
- `NOT_FOUND`：deviceId 错误；从 `get_preview_state` 取有效值后重试一次。

# 禁止事项

- 不在没有截图或 bounds 证据时声称“已验证布局”。
- 不把 overlay 截图当作干净成品的验收依据。
- 不通过反复重试掩盖真实的布局缺陷。
