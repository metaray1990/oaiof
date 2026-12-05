# oaiof (Open AI Office) 架构与界面布局设计

`oaiof` 是一款基于 **C++20** 从零实现的轻量级、跨平台办公文字软件与原生 MCP 服务端，面向 Windows 11、Linux (Ubuntu 22.04+)、Android 与 iOS 四个平台，旨在满足老旧设备与轻量办公场景下“极速冷启动、零重型运行时依赖、高保真文档兼容”的需求。

---

## 1. 通用办公界面布局设计

`oaiof` 的桌面与移动端统一交互壳（[ui_web/index.html](./ui_web/index.html)）及 Win32 原生经典回退窗口（[src/ui/main_window.cpp](./src/ui/main_window.cpp)）参考了现代主流办公套件通用的工作区布局规范：

- **顶部双行功能工具栏（Toolbar）**：
  - 第一行：品牌标识与常用文件/文档动作（新建、打开、保存、另存为、撤销/重做、查找替换、插入表格、插入图片、导出 PDF、格式转换）。
  - 第二行：排版与字体控制（段落样式 `正文 / 标题1-3`、字体族、字号、加粗/斜体/下划线/删除线、文字颜色、背景高亮、清除格式、四向对齐、项目符号/编号列表）。
- **多标签文档管理栏（Tab Bar）**：
  - 支持同时打开多个文档标签页、独立撤销栈、未保存状态 `*` 标记及快捷新建/关闭按钮。
- **居中白纸页面画布（Centered Page Canvas）**：
  - 浅灰蓝画布背景衬托居中白纸编辑区，桌面端模拟标准纸张边距与阴影，移动端通过响应式 CSS 自动适配窄屏与安全区（Safe Area）。
- **底部状态栏（Status Bar）**：
  - 实时显示当前运行平台后端、光标准入行/列、中英文混排字数/词数统计以及视图缩放滑块。

---

## 2. 跨平台分层软件架构

`oaiof` 采用“**100% 跨平台标准 C++20 核心引擎 + 原生系统 WebView 薄壳 + 独立原生 MCP 服务**”的分层设计：

| 层级 | 模块路径 | 职责说明 |
|---|---|---|
| **核心文档模型层** | `src/core/document_model.*` | 定义统一的 `DocumentModel`、`DocBlock` (`Paragraph` / `Table`)、`TextRun`、`EmbeddedImage` 数据模型；负责 UTF-8/UTF-16 转换、系统字体回退解析及中英文混排字数/段落统计。 |
| **开放格式 I/O 层** | `src/io/zip_io.*`<br>`src/io/converter.*` | 零第三方库内置 ZIP 读写器（含 RFC 1951 Deflate 解压器），实现 `.docx` (OOXML)、`.rtf`、`.html`、`.md`、`.txt` 双向编解码及 `.pdf` 矢量导出。 |
| **跨平台 C ABI 桥接层** | `include/oaiof_c_api.h`<br>`src/core/oaiof_c_api.cpp` | 为各平台宿主语言（Swift / Kotlin JNI / C++）提供简洁稳定的文档读写与格式转换接口。 |
| **原生 MCP 协议层** | `src/mcp/json_lite.*`<br>`src/mcp/mcp_server.*`<br>`src/mcp/main_mcp.cpp` | 原生 C++20 实现 RFC 8259 JSON 与 MCP `2024-11-05` (`JSON-RPC 2.0 over stdio`) 服务端（`oaiof-mcp`），向 AI Agent 暴露 10 个标准化文档操作工具。 |
| **四端原生界面薄壳** | `platforms/windows/`<br>`platforms/linux/`<br>`platforms/android/`<br>`platforms/ios/` | 分别通过 Windows WebView2（含 Win32 `RICHEDIT50W` 回退）、Linux GTK 3 + WebKit2GTK、Android WebView + JNI、iOS SwiftUI + WKWebView 托管同一套 `ui_web/index.html` 界面。 |

---

## 3. 开放文档格式解析与排版规格

为确保常见办公文档在不同系统上保持一致的排版、表格和图片呈现，`oaiof` 严格依据公开文档标准实现以下解析与渲染规则：

| 文档格式 | 公开标准与结构解析策略 | `oaiof` C++20 核心实现 |
|---|---|---|
| **DOCX (ECMA-376 / OOXML)** | 1. 解析 `word/theme/theme1.xml` 获取默认中西文字体方案。<br>2. 解析 `word/styles.xml` 的 `docDefaults` 与 `basedOn` 样式继承链，将标题与正文样式的字号、颜色、段前后距及缩进合并至段落。<br>3. 解析 `word/document.xml` 的块级节点 `<w:p>` 与表格 `<w:tbl>`（`tblGrid`、`tcW`、`tcBorders`、`shd`、`tcMar`、`vAlign`）。<br>4. 通过 `word/_rels/document.xml.rels` 读取 `word/media/*` 嵌入图片并按 `wp:extent` 计算显示尺寸。<br>5. 当指定字体在目标终端未安装时，按字体别名映射回退至系统可用字体。 | 在 `converter.cpp` 实现完整的 `theme1.xml`、`styles.xml` 样式继承、关系媒体提取、表格边框/底纹/列宽解析与图片读取；在 `document_model.cpp` 实现智能字体回退 (`resolve_display_font`) 并输出高保真 HTML / RTF。 |
| **RTF (Rich Text Format)** | 解析与生成 `\fonttbl`、`\colortbl`、`\pard` 间距/缩进、`\trowd ... \cellx ... \row` 表格与 `\pict\pngblip` / `\jpegblip` 内嵌图片。 | 核心转换器与 Windows `RICHEDIT50W` (`Msftedit.dll`) 双向支持完整 RTF 流式读写及 OLE 图片回调显示。 |
| **HTML** | 解析常见块级元素（`<h1>..<h3>`、`<p>`、`<table>/<tr>/<td>`、`<img>`）及内联样式，支持自包含单文件输出。 | 双向支持表格边框/底纹/列宽解析、段落间距还原以及 Base64 `<img src="data:image/...;base64,...">` 图片读写。 |
| **Markdown** | 支持标准标题 (`#`/`##`/`###`)、无序/有序列表、行内粗斜体/删除线及 GFM 表格语法。 | 纯 C++ 双向解析与序列化，适合作为 AI Agent / LLM 的结构化读写载体。 |
| **TXT** | 支持 UTF-8（含 BOM）及常见本地 ANSI 编码识别、按行划分段落。 | `utf8_to_wide` 自动处理 UTF-8 BOM 并兼容本地 ANSI 代码页，避免中文乱码。 |
| **PDF** | 按标准 A4 页面尺寸与页边距对排版内容进行分页与矢量/文本流输出。 | Windows 桌面端支持通过系统打印管线（`Microsoft Print to PDF` + `EM_FORMATRANGE`）高精度分页渲染；同时在全平台内置纯 C++ PDF 1.4 生成器。 |
