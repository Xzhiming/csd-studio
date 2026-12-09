---
name: csd-text-and-fonts
description: Choose and configure Cocos Studio text widgets, fonts, alignment, outline and shadow correctly across Text, TextField, BMFont and TextAtlas.
revision: 2
---

# 适用场景

新增或修改文本控件：内容、字号、对齐、颜色、描边、阴影，以及字体/TTF/BMFont/TextAtlas 的资源绑定。

# 前置检查

- 用 `get_node` 确认 ctype：`TextObjectData` 是静态文本；`TextFieldObjectData` 是输入框；BMFont/TextAtlas 依赖图集资源。
- 用 `get_resources(kind="font")` 或资源树确认字体文件存在；不要猜路径。
- TextField 的占位符、输入模式与静态文本不是同一套属性。

# 标准流程

1. `get_node` 读取当前文本属性与已有资源槽。
2. 文本内容/字号/对齐/描边/阴影：`set_node_text`（仅文本控件；未提供的通道保持原值）。
3. 字体：
   - TTF：`set_node_resource(nodeId, slot="FontResource", path="fonts/x.ttf")`。
   - BMFont：slot `LabelBMFontFile_CNB`，通过 `.fnt` 资源绑定。
   - TextAtlas：slot `LabelAtlasFileImage_CNB`，需要图片资源。
4. 读回 `get_node` 校验文本与资源槽。

# 斜体

Cocos Studio 没有独立的斜体开关，斜体 = **单边斜切**，只写 `RotationSkewX`：

- `set_node_transform` 的 `rotationSkew` 传 `{"x": 8, "y": 0}`，`y` 保持 0；
- 项目惯例倾角 7–10°，必须在 ±45° 内；正值顶部右倾；
- 写完用 `get_node` 读回 `rotationSkew.x` 校验，不要写 `FontStyle` / `Italic` 这类不存在的属性；
- 复制或重建模板文本（列表行、滚动内容）时，一并复制 `RotationSkewX/Y`、描边与阴影，否则运行时样式会丢。

# 工具白名单

`get_node` `get_resources` `set_node_text` `set_node_resource` `set_node_color` `set_node_alpha` `set_node_transform`

# 完成证据

- 读回 `LabelText`、字号、对齐、字体资源字段；斜体文本还要读回 `rotationSkew.x`。
- 绑定图集字体时确认 `plist` 与帧存在，避免运行时缺字。

# 常见错误与重试上限

- `NOT_FOUND`：资源路径或图集帧不存在，先 `get_resources` / `get_atlas_frames`。
- `UNSUPPORTED`：属性不属于该 ctype，改用正确控件或拆成多个属性调用。

# 禁止事项

- 不给非文本控件写文本属性。
- 不把 TTF 路径写进 BMFont/TextAtlas 槽位。
- 不根据节点名推断文本用途。
