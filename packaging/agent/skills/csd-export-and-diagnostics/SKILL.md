---
name: csd-export-and-diagnostics
description: Save, lint and export Cocos Studio documents to CSB or JSON with correct preconditions and actionable diagnostics.
revision: 2
---

# 适用场景

保存改动、运行静态检查、导出原生 CSB / JSON、排查导出失败或资源缺失。

# 前置检查

- `get_editor_state` / `get_documents` 确认文档 revision 与 dirty 状态。
- 需要写入前的最后一次 revision：所有写工具带 `expectedRevision`。
- 导出前先 `run_lint(docId)`，确认没有缺失资源或非法引用。
- 需要新建/重建 `.csi` 图集或生成 png/plist 时，读 `csd-atlas-packing` 并用 `pack_atlas`；
  本 Skill 只负责文档导出，不直接合图。

# 标准流程

1. 保存：`save_document(docId, expectedRevision)`；结果 `changed=false` 表示本来就干净。
2. 检查：`run_lint(docId)` → `get_lint_issues(docId)` 读取 issue 列表（path / message）。
3. 导出：`export_document(docId, format="csb"|"json", saveFirst=true, outDir?)`
   - 默认输出到工程配置的导出目录；`outDir` 相对路径以工程根为基准，且不允许 `..` 越出工程。
   - `saveFirst=false` 时文档必须已保存，否则返回 `DOCUMENT_DIRTY`。
4. 读回导出结果 `outputPath` 并复核 `run_lint`。

# 工具白名单

`get_editor_state` `get_documents` `save_document` `run_lint` `get_lint_issues` `export_document`

# 完成证据

- `save_document` 返回的 revision 与后续读一致，`dirty=false`。
- `run_lint` 的 issue 数量在修复后下降或为 0。
- `export_document` 返回绝对 `outputPath`，文件存在且非空。

# 常见错误与重试上限

- `DOCUMENT_DIRTY`：调用方要求跳过保存但文档有未保存改动；改为 `saveFirst=true` 或先保存。
- `UNSUPPORTED`：当前档位不允许写导出目录或格式不支持；不要重复重试，改参数或请用户提权。
- `INVALID_ARGS`：outDir 越出工程或 format 非法；修正后重试一次。

# 禁止事项

- 不导出到工程外路径（绝对路径也需用户指定并在允许目录内）。
- 不忽略 lint 的缺失资源就导出发布版本。
- 不在导出失败后反复重试同一参数。
