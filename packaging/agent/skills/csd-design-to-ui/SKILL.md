---
name: csd-design-to-ui
description: Build a Cocos Studio UI document from a design mock-up image: analyse the picture, map it to nodes, compose hierarchy/properties, then verify with a viewport capture.
revision: 8
---

# 适用场景

用户附了设计图 / 效果图，或给出工程内设计图文件名，要求「照着做 / 还原 / 搭建」界面时。
只适用于本轮实际提供的图片；既没有图片也没有文字规格时不要凭空发挥，先请用户提供。

# 前置检查

- 先看图：内置 Agent 的附图可以直接看；CLI 模式下用户给出文件名时，先用
  `get_resources`（`kind=image`）定位，再用 `read_asset_image` 打开查看。用一两句话
  描述你看到的结构（容器 / 文本 / 按钮 / 图标、层级与相对位置），再动手。看不清的
  元素按「无法确认」处理，不猜；没有读图工具或读图失败时，明确告诉用户本轮看不到图。
- 确认写权限：工具列表里没有 `create_node` / `set_node_transform` 等写工具时，说明
  当前是只读档位；请用户把面板「权限档位」切到「可编辑（edit）」后再继续。只读档位
  下不要声称已完成修改。
- `get_documents` + `get_editor_state`：确认目标文档与 revision；用户指定了其他文档时用
  `open_document` 切换；没有任何合适文档时用 `create_document` 新建 scene 文档（不要占用
  无关文档，也不要手工写 .csd），再开始搭建。
- `get_preview_state`：记录当前预览设备与设计分辨率。附图比例与设备差异较大时按附图比例
  换算尺寸，不强行套用现有设备。
- `get_resources` / `get_atlas_frames`：确认可用图片资源。没有对应素材时用纯色占位，
  并在汇报里列出缺少的素材，绝不引用不存在的路径。只有散图、需要合图时读
  `csd-atlas-packing`，用 `pack_atlas` 生成 `.csi` + plist 后再绑定。

# 坐标与样式还原

- 按设计图的**像素**量取每个元素的包围盒四边，先确定父容器的 `Size` 与 `Position`，再
  换算子节点；不要先摆个大概、再靠截图肉眼微调。
- 显式写 `AnchorPoint`：默认 (0.5, 0.5)；文本按实际对齐方式取，左对齐用 x=0、右对齐用
  x=1，按视觉中心居中时才用 0.5。同一个父容器里不要用一个锚点套所有元素。
- 有标注以标注为准；标注缺失时按像素测量，并在汇报里列出推定项。
- 斜体、阴影、描边是样式而不是切图：斜体写 `rotationSkew.x`，阴影/描边写文本属性，
  不要为了「看起来像」把整段文字切成图片。

# 标准流程（看 → 搭 → 拍 → 修）

1. 规划层级：把附图拆成 Panel（容器）→ 子控件；三层以内优先，每个节点起可读名字。
2. 自上而下搭建：先背景与容器，再内容，最后交互控件。每个容器先定 size 与 position，
   再放子节点（子坐标是父空间，Y 向上）。新建时把初始属性（`resource` / `text` /
   `color` / `alpha` / `visible` / `anchor` 等）直接放进同一次 `create_node`，
   不要建完再逐个补。
3. 文本与颜色：改单个节点的文本属性用 `set_node_text`，颜色用 `set_node_color`；
   字号按设计稿与屏幕高度的比例换算。标注里的斜体倾角、阴影、描边、颜色、对齐都要
   还原：斜体写成单边 `RotationSkewX`（经 `set_node_transform` 的 `rotationSkew`，
   项目惯例 7–10°，±45° 内，正值顶部右倾），不要只填文字、字号和颜色，也不要写
   `FontStyle` / `Italic` 这类不存在的属性。
4. 图片资源：单个绑定用 `set_node_resource`（九宫格按钮用 `set_scale9`）；多个节点或
   多类属性一起改时，用 `patch_nodes(patches=[{nodeId, ...}])` 一次完成——整批一个
   撤销步骤，任一项失败全部回滚。
5. 排版：同级用 `align_nodes` / `distribute_nodes`；需要贴边或百分比时用
   `patch_nodes` 的 `layout` 或 `set_layout`。
6. 截图对比：优先调用 `compare_viewport_to_image`（`path` 填附图路径，默认
   `mode=diff`）。工具会把附图缩放到画布像素网格，返回差异比例、差异像素数与主要
   差异区域（`regions`：x/y/width/height/ratio）。先按区域核对包围盒四边，再比字号、
   颜色、斜体/阴影/描边。区域框重叠难以判断时，用 `mode=overlay` 或 `sideBySide`
   再看一次。局部细节（文字、图标、边缘）用 `capture_viewport(nodeId=...)` 单独截取，不要用
   shell 裁剪截图。附图不在工程内或工具不可用时，退回 `capture_viewport` 肉眼对照，并说明。
7. 修正一轮：只修差异最大的 3～5 个区域，再调用一次 `compare_viewport_to_image`；
   差异比例不再明显下降时停止，最多两轮，之后停止并汇报剩余差异。
8. 收尾：`run_lint` 并修掉能修的问题；向用户汇报新增节点清单、使用的资源、无法还原的部分。

# 迭代与失败预算

- 同一节点同一属性连续修正不超过两次。
- `STALE_NODE` / `STALE_REVISION`：重新读取层级与 revision 后再改一次。
- 素材缺失不要卡住：用占位色块继续，最后统一列出。

# 完成证据

- 至少一次 `compare_viewport_to_image` 的差异比例与区域记录；工具不可用时改为至少一张
  搭建后的 `capture_viewport` 截图。
- `run_lint` 通过，或剩余问题已解释。
- 汇报里包含新增节点的 ID 与命名。

# 禁止事项

- 不引用不存在的资源路径；不修改目标文档之外的节点。
- 用户只要求「看 / 评估」时不得写入。
- 不删除重建已有节点来完成样式修改；不按名称猜测节点。
