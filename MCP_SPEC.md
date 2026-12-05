# oaiof Native C++20 MCP (Model Context Protocol) 接口规范

**oaiof-mcp** 是内置于 `oaiof` C++ 核心层（[src/mcp/mcp_server.hpp](file:///d:/source/private/PersonAssist/oaiof/src/mcp/mcp_server.hpp) / [src/mcp/mcp_server.cpp](file:///d:/source/private/PersonAssist/oaiof/src/mcp/mcp_server.cpp)）的原生 **MCP (Model Context Protocol)** 服务端。它通过 **JSON-RPC 2.0 over stdio** 与任意 AI Agent 客户端（Antigravity、Claude Desktop、Cursor、VS Code Copilot 等）直连，不依赖 Python 或 Node.js，实现毫秒级冷启动与跨平台办公文档操作。

---

## 1. 传输层与协议规范

- **协议版本**：MCP `2024-11-05`
- **传输通道**：`stdio`（换行分隔的单行 JSON-RPC 2.0 消息，UTF-8 编码，Windows 下自动以 `_O_BINARY` 模式防止 `\r\n` 破坏）
- **独立二进制**：
  - Windows 11：`oaiof-mcp.exe`
  - Linux Ubuntu 22.04+：`oaiof-mcp`（或 `oaiof --mcp`）
- **标准生命周期方法**：
  - `initialize` → 返回 `protocolVersion`, `capabilities.tools`, `serverInfo ("oaiof-mcp" / "0.2.0")`, `instructions`
  - `notifications/initialized` → 通知消息，不返回响应
  - `ping` → 返回 `{}`
  - `tools/list` → 返回所有 10 个工具及其 `inputSchema`
  - `tools/call` → 执行工具并返回 `{"content":[{"type":"text","text":"..."}],"isError":false|true}`

---

## 2. 工具列表（10 个 Office 原生能力工具）

参考主流办公套件 AI / MCP 文档操作抽象：

| 工具名称 | 核心用途 |
|---|---|
| `doc_inspect` | 检查文档格式、文件大小、块数/表格数/图片数、中英文字数统计及标题大纲 |
| `doc_read` | 按块分页读取文档内容，支持 `markdown` / `text` / `html` / `blocks_json` 四种视图 |
| `doc_create` | 新建文档（`.docx`/`.rtf`/`.html`/`.md`/`.txt`/`.pdf`），支持直接以 Markdown/HTML/Text 初始化 |
| `doc_append_paragraph` | 向文档末尾追加带字体、字号、颜色、标题等级、对齐方式与列表样式的段落 |
| `doc_append_table` | 向文档末尾追加带表头底纹和边框的结构化表格 |
| `doc_replace_text` | 在正文与表格单元格中精准查找替换文本，完整保留既有样式、表格和内嵌图片 |
| `doc_set_style` | 批量设置全文（`block_index = -1`）或指定块的字体、字号、粗斜体、下划线、颜色与对齐 |
| `doc_delete_block` | 按 `block_index` 删除指定段落或表格块 |
| `doc_convert` | 无损或高保真格式互转（支持 `.docx` / `.rtf` / `.html` / `.md` / `.txt` / `.pdf`） |
| `doc_extract_images` | 提取文档内嵌 PNG / JPEG 图片到指定目录并返回元信息 |

---

## 3. 各工具接口详细定义

### 3.1 `doc_inspect`
检查文档结构概览与大纲（建议 AI Agent 在读取大文档前优先调用）。
- **参数 (`inputSchema`)**：
  - `path` (`string`, **必填**)：文档路径（`.docx`, `.rtf`, `.html`, `.md`, `.txt`）
- **返回文本 JSON 字段**：
  - `path`, `extension`, `file_bytes`, `total_blocks`, `paragraph_count`, `table_count`, `image_count`
  - `stats`: `{ words, total_chars, non_space_chars, paragraphs, lines }`
  - `outline`: `[{ block_index, level, text }, ...]`

### 3.2 `doc_read`
读取文档内容，支持按 `block_index` 分页和结构化读取。
- **参数**：
  - `path` (`string`, **必填**)
  - `format` (`string`, 可选, 默认 `"markdown"`)：`"markdown"` | `"text"` | `"html"` | `"blocks_json"`
  - `offset` (`integer`, 可选, 默认 `0`)：起始块索引
  - `limit` (`integer`, 可选, 默认 `100`)：最多返回的块数量
- **返回**：
  - 当 `format != "blocks_json"` 时返回 `{ path, format, total_blocks, offset, returned_blocks, content }`
  - 当 `format == "blocks_json"` 时返回 `blocks` 数组，每项含 `block_index`, `type ("paragraph"|"table")`, 样式属性和文本 runs。

### 3.3 `doc_create`
创建并保存新文档。
- **参数**：
  - `path` (`string`, **必填**)：输出路径（`.docx`/`.rtf`/`.html`/`.md`/`.txt`/`.pdf`）
  - `content` (`string`, 可选, 默认 `""`)：初始内容
  - `content_format` (`string`, 可选, 默认 `"markdown"`)：`"markdown"` | `"html"` | `"text"`
  - `font_family` (`string`, 可选, 默认 `"Microsoft YaHei"`)
  - `font_size_pt` (`number`, 可选, 默认 `12`)

### 3.4 `doc_append_paragraph`
向文档末尾追加段落（若文件不存在会自动创建）。
- **参数**：
  - `path` (`string`, **必填**)
  - `text` (`string`, **必填**)
  - `heading_level` (`integer`, 可选, 默认 `0`)：`0`=正文，`1..3`=标题1–3
  - `align` (`string`, 可选, 默认 `"left"`)：`"left"` | `"center"` | `"right"` | `"justify"`
  - `font_family` (`string`, 可选)
  - `font_size_pt` (`number`, 可选)
  - `bold` / `italic` / `underline` (`boolean`, 可选)
  - `color` (`string`, 可选)：十六进制颜色，如 `"#17365D"`
  - `list_type` (`string`, 可选, 默认 `"none"`)：`"none"` | `"bullet"` | `"numbered"`

### 3.5 `doc_append_table`
向文档末尾追加表格。
- **参数**：
  - `path` (`string`, **必填**)
  - `headers` (`array<string>`, **必填**)：表头列名
  - `rows` (`array<array<string>>`, **必填**)：二维行数据
  - `header_bg` (`string`, 可选, 默认 `"#EEF4F8"`)
  - `align` (`string`, 可选, 默认 `"center"`)

### 3.6 `doc_replace_text`
在全文档段落与表格单元格中查找替换文本（保留原有字体、样式、表格与图片）。
- **参数**：
  - `path` (`string`, **必填**)
  - `find` (`string`, **必填**)
  - `replace` (`string`, **必填**)
  - `case_sensitive` (`boolean`, 可选, 默认 `true`)
  - `replace_all` (`boolean`, 可选, 默认 `true`)
- **返回**：`{ path, replacements }`

### 3.7 `doc_set_style`
修改指定块或全文的排版样式。
- **参数**：
  - `path` (`string`, **必填**)
  - `block_index` (`integer`, 可选, 默认 `-1` 表示全文所有段落)
  - `font_family` (`string`, 可选)
  - `font_size_pt` (`number`, 可选)
  - `bold` / `italic` / `underline` (`boolean`, 可选)
  - `color` (`string`, 可选)
  - `align` (`string`, 可选)

### 3.8 `doc_delete_block`
按索引删除段落或表格块。
- **参数**：
  - `path` (`string`, **必填**)
  - `block_index` (`integer`, **必填**, `0-based`)

### 3.9 `doc_convert`
文档格式互转。
- **参数**：
  - `src_path` (`string`, **必填**)
  - `dst_path` (`string`, **必填**)

### 3.10 `doc_extract_images`
导出文档内嵌 PNG/JPEG 图片到指定目录。
- **参数**：
  - `path` (`string`, **必填**)
  - `output_dir` (`string`, **必填**)
- **返回**：`{ source_path, output_dir, extracted_count, images: [{ index, block_index, file_name, path, format, bytes, width_twips, height_twips }] }`

---

## 4. AI Agent 客户端接入配置示例

### Antigravity / Claude Desktop / Cursor (`mcp_config.json`)

**Windows 11：**
```json
{
  "mcpServers": {
    "oaiof": {
      "command": "D:\\source\\private\\PersonAssist\\oaiof\\build\\Release\\oaiof-mcp.exe",
      "args": []
    }
  }
}
```

**Linux Ubuntu 22.04+：**
```json
{
  "mcpServers": {
    "oaiof": {
      "command": "/path/to/oaiof/build_linux/oaiof-mcp",
      "args": []
    }
  }
}
```
