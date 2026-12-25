---
name: csd-atlas-packing
description: Pack loose project images into a Cocos Studio .csi SpriteSheet atlas, generate the res PNG/JPG + plist, then verify frames and bind them to nodes.
revision: 3
---

# 适用场景

把工程里的散图合图（打成一张图集）：新建或重建 `.csi` 图集工程，调整图集尺寸、纹理格式、
子图间隔、旋转与透明边裁剪，并生成 res 下的 PNG/JPG + plist。只是绑定已有图集帧时用
`csd-atlas-and-resources`，不要重复打包。

# 前置检查

- `get_resources(kind="image")` 确认每张源图存在；`path` 是相对资源根的路径，例如
  `ui/icons/btn.png`。不要使用绝对路径、`..` 或目录。
- 确认工具列表里有 `pack_atlas`（可编辑档位）；只读档位先请用户切换，不要声称已完成合图。
- `.csi` 放在 cocosstudio 根下（例如 `ui/common.csi`），输出路径与它对应：
  `cocosstudio/<rel>.csi` → `res/<rel>.png|jpg` + `res/<rel>.plist`。
- 图集宽高各自为 2 的幂次（128..4096），可以不相等（例如 512 × 256）；先用子图总面积估算尺寸，默认 1024 × 1024。

# 标准流程

1. 先分析散图：`suggest_atlas_groups(dir?, query?, maxImages?, maxGroups?, padding?, maxSide?)`
   返回按目录 + 文件名前缀分好的图集建议，每组带 `csiPath`、`images`、`suggestedSide`、
   `estimatedFill` 与 `packArguments`（其中的 `images` 用本组同名字段补上）。默认跳过
   已登记在 `.csi` 的图片、`.csi` 导出的图集纹理，以及带 frames 的 TexturePacker
   plist 图集纹理与帧。建议只是起点：结合设计稿与用户意图调整分组，不要
   机械照搬；单图或尺寸过大的图片会出现在 `skipped` 里。已有 `.csi` 路径会自动
   加 `-2` 等后缀避让；确实要重建旧图集时，把 `csiPath` 改回原路径并向用户说明。
2. 收集子图：确认建议中的 `images`，优先使用设计稿切好的散图；同一路径只出现一次。
3. 合图：`pack_atlas(csiPath, images, width, height, side, exportType, padding, allowRotation, allowTrim)`
   - 新建 `.csi` 必须给 `images`；已有 `.csi` 省略 `images` 表示保留原图列表、只重新打包。
   - `width` / `height` 各自取 128..4096，可给长方形图集；`side` 是同时设置宽高的简写，`width`/`height` 会按轴覆盖它。接近上限仍放不下时拆成多个图集，不要盲目加大。
   - 透明小图可用 `allowTrim=true`；`padding` 缺省沿用工程设置（通常 2）。
   - 默认覆盖同名 png/plist；要保留旧输出时先与用户确认，或换 `csiPath`。
4. 读回验证：`get_atlas_frames(plistPath)` 确认帧数量、尺寸与命名。帧名就是 `.csi` 里登记的
   图片相对路径（例如 `ui/icons/btn.png`），不是文件名。
5. 绑定节点：`set_node_resource(nodeId, slot, plist="ui/common.plist", frame="ui/icons/btn.png")`，
   不要同时传 `path`；九宫格按钮随后用 `set_scale9`。
6. 收尾：`run_lint` + `get_lint_issues` 确认没有缺失资源；汇报 plist/纹理路径、子图数量与边长。

# 迭代与失败预算

- `NOT_FOUND`：源图路径错误或不在资源根内；回到 `get_resources` 修正后重试一次。
- `OUT_OF_SCOPE`：`csiPath` / `images` 用了绝对路径或 `..`；改成工程内相对路径。
- `suggest_atlas_groups` 没有结果：先用 `get_resources(kind="image")` 确认散图路径；已登记在
  `.csi` 的图片默认跳过，需要重建旧图集时传 `includePacked=true`。
- `CONFLICT`：输出已存在且 `overwrite=false`，或图集编辑器有未保存修改；处理后再试。
- 打包溢出（有子图放不进）：增大 `side` 或拆图集；同一图集最多调整两次。

# 工具白名单

`get_resources` `suggest_atlas_groups` `pack_atlas` `get_atlas_frames` `get_node` `set_node_resource` `set_scale9` `run_lint` `get_lint_issues`

# 完成证据

- `pack_atlas` 返回的 `plistPath`、`texturePath`、`spriteCount`、`width`、`height`（`side` 为兼容字段，取较长边）。
- `get_atlas_frames` 的 `frameCount` 与预期一致。
- `run_lint` 通过，或剩余问题已解释。

# 禁止事项

- 不引用工程外或绝对路径图片；不把目录当作 `images` 项。
- 不在用户未同意时覆盖已有同名图集输出。
- 不手工编写 plist/png，也不在没有调用 `pack_atlas` 时声称已经合图。
