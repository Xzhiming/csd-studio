# CSD Studio

面向 Cocos Studio v3.10 工程的 macOS 原生编辑器（**C++17 + Qt 6**），可直接打开、编辑、保存 `.csd` / `.csi`，并在进程内导出 `.csb` / JSON。

当前版本：**1.6.14**

- **无损编辑**：只替换改动的字节，未改动的属性顺序、缩进、换行与 XML 实体逐字节保留，所有编辑可撤销。
- **原生性能**：画布基于 `QWidget` + `QPainter` 按需重绘，静止时不占 CPU/GPU。
- **与引擎一致的导出**：内置 `csd2csb`，输出与 Cocos 引擎一致的 FlatBuffers `.csb`。
- **内置 Agent**：会话面板通过编辑器自己的工具完成读取、批量修改、布局、图集、时间轴动画与导出检查，文档写入可撤销。

![工作台总览](docs/images/workbench.png)

## 功能

### 工作台与画布

- 可停靠面板（控件、资源、对象结构、属性、时间轴、输出、静态检查），可拖拽、分屏、合并或浮动；退出时记忆布局、窗口尺寸、挂载目录与打开的标签；`视图 → 窗口布局` 提供「推荐布局」与「经典 Cocos Studio 布局」两套预设。
- 多文档标签栏，可同时编辑多个 `.csd`；`文件 → 新建` 生成 3.10 兼容的场景 / 图层 / 节点 `.csd` 与图集 `.csi`。
- 标尺、网格、原点十字、设计分辨率参考框、参考线；8 控制点缩放、旋转手柄、锚点准星、智能吸附、框选与整组拖拽、六向对齐与等距分布。
- 渲染 PNG、`.plist` 图集子图（含旋转裁剪还原）、九宫格、TTF 描边阴影、`.fnt` 位图字、`TextAtlas`、嵌套 `ProjectNode`，粒子节点实时播放。
- **Spine 预览**：独立播放骨骼动画，支持 3.x JSON + `.atlas`、区域 / Mesh / 加权 Mesh、皮肤与插槽颜色。
- **适配预览**：按多种设备分辨率预览，按引擎固定高度策略与 LayoutComponent 规则重排节点。
- 从「控件」库拖控件到画布即新建节点，落点所在容器自动成为父节点。

**适配预览**：按目标设备重排布局，标尺与设计分辨率参考框随预览切换。

![适配预览](docs/images/preview.png)

### 节点与属性

- **对象结构**：节点树、类型徽标、显隐、锁定、过滤、⌘ / Shift 多选、拖拽重排与跨父移动；右键新建 / 重命名 / 复制 / 删除，⌘C / ⌘V 支持多节点及跨文档粘贴，自动处理重名与 `Tag` / `ActionTag`。
- **属性检查器**：按控件类型分组展示位置尺寸、旋转翻转倾斜、边距、颜色透明度、九宫格及专属属性，修改实时同步画布；取色器支持 RGB / 十六进制输入。
- 九宫格像素级编辑窗口：缩放、像素网格、拖动四边、实时拉伸预览。
- 图片 / 字体 / 子 CSD / 图集字段可从资源树或 Finder 拖入；「图集」按钮打开子图选择器。图片字段在输入、浏览或拖入源图时，会自动识别是否被 `.csi` 图集打包，已打包则写成 `MarkedSubImage`（子图名 + plist），不会被当成散图。
- **Spine 节点**：选择 3.x 骨架 `.json`（同目录需有同名 `.atlas` 与贴图），切换动画、皮肤、循环 / 单播并重播，只读列出插槽、骨骼、附件与事件；「事件写入时间轴」按 60 fps 写成 `FrameEvent` 轨道（导出为 CSB `EventFrame`）。以 `CustomClassName="Spine"` 与 `SpineAnimation` / `SpineSkin` / `SpineLoop` 写入 CSD。

**图集子图选择器**：从 `.plist` 图集里挑子图，带缩略图、原始尺寸与图集区域信息。

![图集子图选择器](docs/images/picker.png)

### 动画时间轴

交互参考 Spine，所有编辑按字节级补丁写回，每次操作是一个撤销步骤。

![时间轴](docs/images/timeline.png)

- **关键帧**：选中节点按 `K` 写入；双击轨道插入；拖动、删除、复制粘贴，多选拖动覆盖冲突帧。
- **运动曲线**：缓动预设与自定义贝塞尔，可批量应用；可直接编辑关键帧数值。
- **属性轨道**：为选中节点添加 / 删除位置、缩放、旋转、透明度、颜色、可见轨道。
- **动画片段**：新建、重命名、删除，修改时长与速度。
- **浏览**：⌘ + 滚轮缩放、Shift + 滚轮或中键平移；帧标尺固定顶部；轨道按节点分组折叠，选中节点自动高亮并滚动到其轨道。

| 快捷键 | 作用 | 快捷键 | 作用 |
| --- | --- | --- | --- |
| `K` | 写入关键帧 | `Space` | 播放 / 暂停 |
| `←` / `→` | 上一帧 / 下一帧 | `Shift + ←/→` | 上一个 / 下一个关键帧 |
| `Home` / `End` | 跳到片段开头 / 结尾 | `Delete` | 删除所选关键帧 |
| `⌘C` / `⌘V` | 复制 / 粘贴关键帧 | `Esc` | 取消选择 |

### 资源与图集

- **资源树**：挂载工作区 `cocosstudio` 目录；搜索可命中任意子目录的 `.csd` / 图片。图片显示缩略图与悬停预览，`.csd` 标注类型，被图集引用的源图带「A」角标。
- `.plist` 图集可展开显示散图，双击预览，拖入画布或对象结构创建 Sprite。
- 工程内的图片（PNG / JPG）可直接从资源树或 Finder 拖到画布或对象结构，自动创建对应贴图的 Sprite 并按原图尺寸铺满；被 `.csi` 打包的写成 `MarkedSubImage`，散图写成 `Normal`。
- 右键新建、导入、重命名、删除、打开所在文件夹；重命名 / 删除前扫描全工程引用，仍被引用则阻止；手动刷新会重载未修改的文档、图集编辑器与纹理缓存。
- **图集编辑器（`.csi`）**：子图列表、实时打包预览、批量拖入、点选子图；可设置导出格式、MaxRects 排序、间隔、尺寸、旋转与裁剪透明边，一键生成 `.plist` + PNG / JPG。

### 导出与检查

- `⌘E` 导出当前 CSB；可自定义导出根目录（保持相对路径结构）。导出时同步输出引用的图集 `.plist` 与纹理，散图不重复导出。
- 工程设置可选导出 CSB / JSON；JSON 的 `ctype`、属性顺序与换行与 Cocos Studio 一致，未修改的 CSD 重新导出不产生 git 差异。
- `文件 → 导出全部 CSB…` 批量编译并汇总失败与告警；`文件 → 发布工程…`（⌘⇧P）保存全部、重建图集、导出 CSB、复制资源。
- **静态检查**（`CsdLinter`）：点击告警定位节点，`工具 → 全工程静态检查` 只读扫描全部 CSD。
- **资源引用检查**（⌘⇧R）：报告缺失的文件、子 CSD、图集 plist、子图与纹理。
- **批量生成全部图集**：按各 `.csi` 设置重新打包。

### Agent 助手

`工具 → Agent 会话面板` 打开，首次使用会请求确认。Agent 通过编辑器自己的工具读写工程，而不是直接改 XML；适合批量改属性、对齐布局、生成图集、制作时间轴动画和导出前检查。

- **两种运行方式**
  - **Claude Code CLI（默认）**：复用本机已安装并登录的 Claude Code。编辑器在回环地址启动 MCP Server（随机端口 + Bearer Token），CLI 通过它调用编辑器工具。
  - **内置 Agent**：直接调用 Anthropic Messages API，可选 Claude Opus 5.5 / Sonnet 5.5 / Haiku 5.5 / Fable 5.2 等模型；API Key 只放内存，或按需存入 macOS Keychain / Windows Credential Manager / Linux libsecret（「记住密钥」），不写明文。
- **编辑器工具**：读取文档、层级、节点与资源；修改节点属性、布局与对齐；图集打包与子图建议；时间轴关键帧、片段与事件；适配预览、截图与图片对比；静态检查与 CSB / JSON 导出。
- **权限档位**：只读 / 可编辑 / 可导出 / 完全。文档写入均进入撤销栈，删除、撤销、覆盖导出等危险操作需要确认。内置 Agent 只暴露编辑器工具；CLI 模式下可编辑 / 可导出档位允许 Claude Code 自带工具，命令类操作走确认面板，完全档位跳过 CLI 自身的权限确认，只读档位禁用自带工具。
- **Review 与撤销**：每轮记录节点和文件变化，可整轮、按文档或按节点撤销。节点撤销只允许该节点是本轮最后的改动；批量工具共享步骤、之后又有修改、文档已关闭或 revision 不匹配时会拒绝，不会覆盖用户的后续编辑。
- **Skill**：随包 9 个内置 Skill（界面搭建、文本字体、图集、时间轴、动画生成、预览验证、导出诊断等），也支持用户级与工程级 Skill；工程 Skill 默认关闭，可在工程设置中启用。
- **会话**：本地保存对话与 Review，支持历史回看、Markdown 导出、上下文压缩、token / 费用统计与预算、按工程清理。
- **安全边界**：文件访问限制在工程根内并解析符号链接；工具调用带 revision 校验；CLI 子进程不继承 `ANTHROPIC_API_KEY` 等敏感环境变量；只有实际发起 Agent 请求时，必要的工程内容和截图才会发送给模型服务。

## 构建与运行

支持 macOS（arm64 / x86_64）与 Windows（x64，MSVC 2022）。依赖：CMake、Ninja、Qt 6；cocos2d-x 头文件与 tinyxml2 / flatbuffers 已内置在 `third_party/cocos2d-x/`。

### macOS

```bash
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
./build/CSDStudio            # 可选传入 .csd / .csi

./scripts/package_macos.sh   # 输出 dist/CSDStudio-<version>-macOS-<arch>.dmg
```

### Windows

zlib 建议用 vcpkg 安装为静态库（`static-md`，匹配 Qt 动态运行时），打包无需额外 DLL：

```powershell
vcpkg install zlib:x64-windows-static-md
```

在已执行 `vcvars64.bat` 的终端中：

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DCMAKE_TOOLCHAIN_FILE="$env:VCPKG_INSTALLATION_ROOT\scripts\buildsystems\vcpkg.cmake" `
  -DVCPKG_TARGET_TRIPLET=x64-windows-static-md
cmake --build build --parallel
ctest --test-dir build --output-on-failure

.\scripts\package_windows.ps1 -QtBin "C:\Qt\6.8.3\msvc2022_64\bin"
```

找不到 Qt 时追加 `-DCMAKE_PREFIX_PATH="C:\Qt\6.8.3\msvc2022_64"`。测试目标显式关闭了 `NDEBUG`，Release 构建下断言同样生效。

启动后可在设置中选择工程目录，或用环境变量 `COCOS_STUDIO_ROOT` / `COCOS_RES_ROOT` 指定。

### 命令行

```bash
# 资源引用检查：有缺失退出码 1，未挂载工程退出码 2
COCOS_STUDIO_ROOT=<cocosstudio> COCOS_RES_ROOT=<res> ./build/CSDStudio --audit-resources
# stdout 只有一行汇总；缺失明细与分段耗时（enumerate/parse/plist/resolve）在 stderr

# 编译单个文件 / 静态检查（不产生产物）
./build/csd2csb/csd2csb input.csd out.csb
./build/csd2csb/csd2csb --check input.csd

# 全工程批量编译（退出码：0 成功；1 有文件失败；3 有告警）
./build/csd2csb/csd2csb --batch <cocosstudio目录> <res目录> --check

# 全量回归：编译全部 csd 并与参考 csb 深层 diff
COCOS_ENGINE_ROOT=<engine> COCOS_STUDIO_ROOT=<cocosstudio> COCOS_RES_ROOT=<res> \
    node csd2csb/tests/batch_verify.cjs [refRoot]
```

`csd2csb` 也供 AI Skill（`cocos-ui-rebuild`）与脚本调用。

## 开发

### VS Code

- **IntelliSense**：clangd（`llvm-vs-code-extensions.vscode-clangd`），`.clangd` 已指向 `build/compile_commands.json`；改 CMake 后先 `cmake -S . -B build -G Ninja`，仍有误报时重启语言服务器。
- **调试**：CodeLLDB（`vadimcn.vscode-lldb`），`F5` 前自动构建到 `build-debug/`；`.vscode/launch.json` 提供编辑器、单文件、csd2csb 与单元测试配置。

### 持续集成与发布

- `ci.yml`：推送 `main` 与 PR 时构建 macOS（arm64 / x86_64）与 Windows x64、跑 `ctest` 并打包，产物保留 7 天。
- `release.yml`：推送 `v*` 标签时构建 DMG 与 Windows zip、生成 `SHA256SUMS.txt` 并发布 GitHub Release。

## 目录结构

| 路径 | 内容 |
| --- | --- |
| `CMakeLists.txt` | 根工程，构建 `csd2csb_lib`、`csd2csb`、`csdstudio_core`、`CSDStudio` 与全部测试 |
| `csd2csb/` | `CSD → CSB` 序列化库与 CLI |
| `src/core/` | 字节级 XML 引擎、`SceneNode` 模型、动画数据、`UndoStack`、工作区路径解析 |
| `src/renderer/` | `.plist` 图集解析与散图 / 字体 / BMFont / 子 CSD / 粒子 / Spine 缓存与绘制 |
| `src/app/` | 主窗口、多标签文档、画布、图集编辑器、停靠面板与对话框 |
| `src/app/agent/` | Agent 会话面板、工具注册与执行、MCP Server、CLI 启动器、内置运行时、Skill 与会话存储 |
| `packaging/agent/skills/` | 随包 Agent Skill、manifest 与同步校验脚本 |
| `tests/` | 核心层、图集、资源、时间轴、Agent 桥接与各面板的单元测试 |
| `third_party/cocos2d-x/` | cocos2d-x 头文件子集与 tinyxml2 / flatbuffers（含许可证） |
| `docs/` | [调研与架构方案](docs/research-and-plan.md)、[Agent 设计](docs/agent-design.md)、[Agent TODO](docs/agent-todo.md)、[csd2csb 验证报告](docs/csd2csb-verification.md)、[界面截图](docs/images/) |

核心库已在真实工程全量 `.csd` 语料上做过解析与无损往返回归验证，设置 `COCOS_STUDIO_ROOT` 即可对任意工作区复跑。

## 许可证

本项目以 [MIT License](LICENSE) 开源。

- 运行时动态链接 Qt 6（LGPLv3）；分发二进制时请随附 Qt 的 LGPLv3 许可证与版权声明。
- `third_party/cocos2d-x/` 中的组件分别遵循 MIT（cocos2d-x 头文件）、Apache-2.0（FlatBuffers）、zlib（tinyxml2），详见各目录内的许可证文件。
