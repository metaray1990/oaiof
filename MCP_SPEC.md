# oaiof-mcp 0.3.3 接口说明

`doc_inspect` 的 `video_count` 统计已提取的可预览视频，`media` 列出附件名称、MIME、预览字节数和不可预览的原因。`image_count` 统计读入文档模型的图片。`doc_read` 的 `editable_html` 带有内嵌数据的媒体预览节点，内容可能较大。保存 Office 原生格式请传入 `source_path` 以保留原始附件。

Windows 和 Linux 的独立可执行文件使用 MCP `2024-11-05`、JSON-RPC 2.0 和标准输入输出。每行一条 UTF-8 JSON 消息。可用 `oaiof-mcp --version` 核对版本。客户端配置见 [README](./README.md)。

先发 `initialize`，再发送不带 ID 的 `notifications/initialized`。`ping` 可检查连接，`tools/list` 返回 10 个工具及输入模式。使用 `tools/call` 调用工具，先检查响应中的 `error` 与 `result.isError`，成功后把 `result.content[0].text` 解析为 JSON。文件路径由服务器所在机器解释，建议使用绝对路径。

## 阅读和检查

| 工具 | 必填参数 | 可选参数和返回值 |
|---|---|---|
| `doc_inspect` | `path` | 文件扩展名、字节数、各类块与图片数量、`stats` 和标题大纲 `outline`。XLSX、PPTX、PDF 分别提供 `sheet_count`、`slide_count`、`page_count` |
| `doc_read` | `path` | `format` 默认为 `markdown`，另有 `text`、`html`、`blocks_json` 和 `editable_html`。普通视图支持 `offset` 和 `limit`，默认从第 0 块开始，最多 100 块 |
| `doc_extract_images` | `path`、`output_dir` | 提取 PNG 和 JPEG，返回 `extracted_count` 和 `images`。XLSX、PPTX 返回媒体部件名 `member`，文档内联图片返回 `block_index` 和尺寸 |

分页单位是模型中的段落或表格，一张大表可能只有一个块。普通读取返回 `total_blocks`、`offset`、`returned_blocks` 和 `content`，`blocks_json` 将内容放入 `blocks`。`editable_html` 始终返回完整的 `path`、`format` 与 `content`，忽略分页参数。

同一进程缓存最近一次符合条件的阅读快照。条件为源文件不超过 8 MiB、最多 5 万块、没有表格及内联图片。更新文件时间或大小会使缓存失效。外部程序以相同文件大小和时间戳替换文档时，请重新启动服务再读。

## 新建、编辑和转换

| 工具 | 必填参数 | 可选参数和行为 |
|---|---|---|
| `doc_create` | `path` | `content` 和 `content_format` 指定内容及其格式，可选 `markdown`（默认）、`html` 或 `text`。支持 `font_family`、`font_size_pt`。仅 HTML 接受 `source_path` 关联原文件 |
| `doc_append_paragraph` | `path`、`text` | `heading_level` 取 0 到 3，`list_type` 可选 `none`、`bullet` 或 `numbered`。可传文字样式 |
| `doc_append_table` | `path`、`headers`、`rows` | 表头为字符串数组，数据为二维字符串数组。可选 `header_bg` 和 `align`，列数按表头确定 |
| `doc_replace_text` | `path`、`find`、`replace` | `case_sensitive` 和 `replace_all` 默认均为 `true`。返回 `replacements`。可跨段落内的不同样式片段匹配，原生工作表和幻灯片仅替换普通文字，跳过公式 |
| `doc_set_style` | `path` | `block_index` 默认 −1，表示全文。可传文字样式 |
| `doc_delete_block` | `path`、`block_index` | 按从 0 开始的模型块序号删除段落或表格 |
| `doc_convert` | `src_path`、`dst_path` | 按目标扩展名另存副本，返回 `output_bytes`，源文件和目标文件必须不同 |

文字样式可使用 `font_family`、`font_size_pt`、`bold`、`italic`、`underline`、`color`（如 `#17365D`）与 `align`（`left`、`center`、`right`、`justify`）。追加、样式和删除工具适用于文字文档。对已有工作簿或演示文稿做结构化修改时，请使用下方的编辑视图。

## 保留原包的编辑示例

下列请求依次创建、读取一个两列表格。示例使用服务当前目录。

```json
{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"doc_create","arguments":{"path":"report.xlsx","content_format":"html","content":"<section data-oaiof-sheet=\"清单\"><table><tr><td>纸张</td><td>12</td></tr></table></section>"}}}
{"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"doc_read","arguments":{"path":"report.xlsx","format":"editable_html"}}}
```

取第二次响应的完整内容，局部修改后发送给 `doc_create`。以下 JavaScript 假设 `response` 是该 JSON-RPC 响应对象。

```js
const { content } = JSON.parse(response.result.content[0].text)
const request = {
  jsonrpc: '2.0', id: 3, method: 'tools/call',
  params: {
    name: 'doc_create',
    arguments: {
      path: 'report-edited.xlsx',
      source_path: 'report.xlsx',
      content_format: 'html',
      content: content.replace('纸张', '再生纸')
    }
  }
}
```

保留 `data-oaiof-*` 属性和原有分区顺序。工作表使用 `data-oaiof-sheet`，公式属性 `data-oaiof-formula` 不含前导 `=`。幻灯片使用 `data-oaiof-slide`，现有文本框用 `data-oaiof-shape` 定位。DOCX 的 `data-oaiof-block` 从 1 开始，与工具中的零基索引不同。详细规则见 [工程说明](./ARCHITECTURE.md)。

PPTX 和 XLSX 的预览可带 `data-oaiof-slide-size` 或 `data-oaiof-grid-size`（宽、高），以及 `data-oaiof-rect`（左、上、宽、高），均为空格分隔的 CSS 像素值。PPTX 的 `data-oaiof-z` 越大，图层越靠前。修改这些预览属性不会移动原文件中的对象。

## 文件保护和格式限制

- `doc_create` 可覆盖指定目标。编辑已有文件时应传入完整编辑内容和原始 `source_path`。省略源文件会按新文档生成。建议先保存到新路径，并用目标办公软件重新打开核对。覆盖普通本地文件时，核心保留上一版 `.oaiof.bak`。
- DOCX、XLSX、PPTX 同格式保存尽量保留原文件中未编辑的部件。不支持的修改可能被拒绝。工作簿需要在表格软件中重新计算公式。命令行及 MCP 从多表工作簿导出 CSV、TSV 时取第一张表。
- PDF 按页提取文字或扫描页图片，导出重新排版。宏和模板请另存为普通文件。旧版二进制格式与 OpenDocument 需要桌面端安装 LibreOffice。完整范围见 [格式清单](./README.md#能编辑什么)。
