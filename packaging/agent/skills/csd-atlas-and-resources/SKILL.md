---
name: csd-atlas-and-resources
description: Bind images, .csi atlases and sub-frames to Cocos Studio nodes without breaking resource references, using read-before-write checks.
revision: 3
---

# 适用场景

给 Sprite/Button/ImageView 绑定散图、图集子图或子 CSD；排查缺失资源；选择 `.plist` 帧。
需要新建或重建图集（合图）时读 `csd-atlas-packing` 并用 `pack_atlas`；本 Skill 负责绑定已有资源。

# 前置检查

- `get_resources(kind="image"|"atlas"|"csd")` 确认项目内相对路径存在。
- 图集帧用 `get_atlas_frames(plistPath)` 读取帧名与尺寸，不要猜 `frame`。
- 读取节点当前资源槽：`get_node` 的 resources 字段。
- 重命名、删除或重新合图前，用 `find_resource_references(path=...)` 反查引用；
  传目录会匹配该目录下所有文件，结果里的 `file` 是 csdRoot 相对路径。

# 标准流程

1. 确定 slot：普通图片 `ImageFileData`/`NormalFileData`；按钮状态图用对应 Pressed/Disabled 槽；子 CSD 仅 ProjectNode 的 `FileData`。
2. 散图：`set_node_resource(nodeId, slot, path="images/foo.png")`。
3. 图集：`set_node_resource(nodeId, slot, plist="atlases/ui.plist", frame="btn.png")`；不要同时传 `path`。
4. `.csi` 打包的图片由工具自动识别为 `MarkedSubImage`；已有 `PlistSubImage` 节点保留旧类型。
5. 清除槽位：`path=""`。
6. 读回 `get_node` 验证资源与槽位。

# 工具白名单

`get_resources` `find_resource_references` `get_atlas_frames` `get_node` `set_node_resource` `get_lint_issues` `run_lint`

# 完成证据

- 资源绑定的 type/path/plist/frame 与预期一致。
- `run_lint` 不再报告该节点的缺失资源。

# 常见错误与重试上限

- `NOT_FOUND`：帧名或路径错误；回到 `get_resources` / `get_atlas_frames`，修正后重试一次。
- `UNSUPPORTED`：slot 不属于该 ctype，换正确槽位。

# 禁止事项

- 不使用绝对路径或项目外路径。
- 不在缺少帧的情况下猜测图集帧名。
- 不把子 CSD 绑定到非 ProjectNode 节点。
