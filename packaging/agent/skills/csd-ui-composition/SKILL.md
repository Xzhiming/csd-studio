---
name: csd-ui-composition
description: Build and adjust Cocos Studio UI hierarchy, coordinates, anchors, percent layout, margins and alignment without breaking runtime layout.
revision: 2
---

# 适用场景

新建或调整界面结构（Panel/Button/Text/Sprite 等）、父子层级、位置尺寸、锚点、边距、百分比、贴边与拉伸、同级对齐/分布。

# 前置检查

- 先 `get_documents` + `get_editor_state` 找到目标文档与当前 revision；不要猜 `docId`。
- 用 `get_hierarchy` / `get_node` 读取真实路径与属性；节点 ID 优先 `tag:`，没有 Tag 时用 `path:`。
- 每次写入都带 `expectedRevision`；收到 `STALE_REVISION` 后重新读取，不盲目重试。

# 标准流程（读 → 改 → 读回 → 验证）

1. 读父节点尺寸与当前子节点，确认坐标是父空间、Y 向上。
2. 新建：`create_node(parentNodeId, ctype, name?, position?, size?)`，ctype 用完整值（如 `ButtonObjectData`）。初始属性（`resource` / `alpha` / `visible` / `color` / `text` / `props` 等）直接在同一次 `create_node` 里传，不要建完再逐个 `set_node_*`。
3. 批量修改：多个节点或多类属性的改动用 `patch_nodes(patches=[{nodeId, ...}])` 一次完成——整批只占一个撤销步骤，任一项失败会全部回滚；只有改单个独立属性时才用 `set_node_transform` / `set_layout` 等单项工具。
4. 位置/尺寸/锚点/缩放/旋转/透明度：`patch_nodes` 的 `position` / `size` / `anchor` / `scale` / `rotationSkew` / `flip` / `alpha`（或单项 `set_node_transform`）。
5. 布局约束：`patch_nodes` 的 `layout`（`margins` / `percent` / `edge` / `stretch`）或 `set_layout`；百分比按父节点设计尺寸 0-100。
6. 同级排版：`align_nodes` / `distribute_nodes`，`relativeTo` 取 `selection` / `parent` / `canvas`（`parent` 要求同父）。
7. 读回：`get_node` 校验属性；需要最终世界坐标时用 `get_layout_bounds(deviceId)`。

# 工具白名单

`get_hierarchy` `get_node` `get_nodes` `find_nodes` `create_node` `patch_nodes` `set_node_transform` `set_layout` `align_nodes` `distribute_nodes` `rename_node` `select_nodes` `get_layout_bounds`

# 完成证据

- 读回目标节点的 Position/Size/AnchorPoint 与布局标志。
- 布局类改动至少读一次 `get_layout_bounds`（设计尺寸或目标设备），确认没有越界或重叠。

# 常见错误与重试上限

- `INVALID_ARGS`：检查数值范围与 ctype 全名；修正后最多重试一次。
- `STALE_NODE` / `STALE_REVISION`：重新读取层级与 revision，再执行一次。
- 同一错误不要连续重试超过一次。

# 禁止事项

- 不按名称猜测节点；不删除重建来完成属性修改。
- 用户只说“查看/评估”时不得写入。
- 不通过直接改 XML 属性绕开 `set_layout` 的联动规则。
