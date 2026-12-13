# oaiof 0.3.3 工程说明

面向用户的格式清单、四端构建命令和外部依赖见 [README](./README.md)。本文说明编辑内容如何回到文件，以及新增格式时应验证哪些行为。

## 数据流

```text
                    ui_web/index.html
                            ↕ JSON 消息与回调
Windows WebView2 / Linux WebKitGTK / Android WebView / iOS WKWebView
                            ↕ 宿主调用 C ABI
               include/oaiof_c_api.h
                            ↕
命令行、MCP、RichEdit → src/io/document_io.cpp
                         ├─ converter.cpp       文字文档和 HTML
                         ├─ media.cpp           媒体识别与 OLE Package 解包
                         ├─ office_formats.cpp  工作簿、分隔文本和演示
                         ├─ pdf.cpp             PDFium 读取与内置 PDF 输出
                         └─ LibreOffice         桌面可选的兼容格式转换
```

- [文档模型](./src/core/document_model.hpp)以 `DocumentModel` 表示段落和表格块。段落包含文字、图片、分页等内容，适合文字排版、统计、通用格式转换和 MCP 分块读取。
- [格式分派](./src/io/document_io.cpp)按路径扩展名选择读写器。工作簿与幻灯片的原生编辑路径使用带标记的 HTML，保留表名、公式和文本框定位信息。转成通用段落与表格后，部分原生结构会丢失。
- [ZIP 读写器](./src/io/zip_io.cpp)处理 OOXML 包。[文字转换器](./src/io/converter.cpp)负责 DOCX、RTF、HTML、Markdown、TXT。[表格与演示转换器](./src/io/office_formats.cpp)负责 XLSX、PPTX、CSV 和 TSV。

### 编辑接口

媒体通过 `EmbeddedMedia` 和 `figure[data-oaiof-media]` 传给编辑器。前端将能定位的图片、视频挂到对应分区，其他附件在面板中预览。编辑快照排除媒体节点，避免每次按键都把视频复制进撤销栈或草稿。同格式保存 Office 文件复用源包部件，跨格式导出时将每个媒体节点放回对应分区一次。实现见 [媒体读取器](./src/io/media.cpp) 和 [图文视频集成测试](./tests/media/README.md)。

版式由 [Office 读取器](./src/io/office_formats.cpp) 按 96 dpi 转成 CSS 像素。`data-oaiof-rect` 为分区左上角起算的 x、y、宽、高。PPTX 使用 `data-oaiof-slide-size` 指定画布尺寸，按组合形状的局部坐标换算位置，以 `data-oaiof-z` 保留源图层顺序。XLSX 使用 `data-oaiof-grid-size` 标记包含浮动媒体的范围，结合列宽、行高和隐藏状态换算 DrawingML 锚点，通过 shapeId 匹配 VML 封面与 OLE 对象。媒体超出数据范围时只扩大显示区域，保存时保留空白格位。

[C ABI](./include/oaiof_c_api.h) 以 UTF-8 传递路径和内容，返回 `0` 表示成功。调用方使用 `oaiof_free_string` 释放返回的 HTML、统计结果和错误字符串。实现见 [oaiof_c_api.cpp](./src/core/oaiof_c_api.cpp)。

| 使用场景 | 接口 | 要点 |
|---|---|---|
| 打开文档 | `oaiof_load_file_to_html(path, &html, &err)` | 返回可编辑 HTML 片段。iOS 的 PDF 由 Swift 单独导入 |
| 保存编辑 | `oaiof_save_edited_html(html, source_path, dst_path, &err)` | 同类型编辑传入原始工作文件，另存时仍传原路径。新文件可传空源路径 |
| 从 HTML 新建 | `oaiof_save_html_to_file(html, dst_path, &err)` | 兼容入口，等价于没有源文件的保存 |
| 磁盘文件转换 | `oaiof_convert_file(src, dst, &err)` | 输入、输出必须不同。不会读取界面中尚未保存的编辑 |

[桌面 MCP](./src/mcp/mcp_server.cpp) 与这些接口共用 C++ 读写逻辑。`doc_read(format="editable_html")` 返回完整编辑视图，不按块分页。修改后以 `doc_create(content_format="html", source_path=..., path=..., content=...)` 保存。普通 `html`、`text` 或 `blocks_json` 视图用于阅读。表格、幻灯片和 PDF 的原位更新受格式限制，10 个工具的参数见 [MCP_SPEC.md](./MCP_SPEC.md)。

## HTML 中的文档结构

编辑器设置 `contenteditable`、图文位置和当前分区的显示状态。缩放比例只在视图中生效。保存时接收完整结构，导出当前表为 CSV、TSV 时只发送选定工作表。

| 内容 | 定位标记 | 回写规则 |
|---|---|---|
| DOCX | 顶层段落、列表项、表格的 `data-oaiof-block` 从 1 开始 | 按原块顺序对应正文。新插入块没有原 ID。表格还使用 `data-oaiof-grid`、`data-oaiof-cell` 等保留布局 |
| XLSX | `section[data-oaiof-sheet]` 包含表名与表格，单元格可带 `data-oaiof-formula`、`data-oaiof-type` | 公式属性不带前导 `=`，正文为缓存值或公式。改写单元格会清除旧公式和类型，输入 `=...` 可写入新公式 |
| PPTX | `section[data-oaiof-slide]` 按幻灯片顺序排列，`data-oaiof-shape` 是从 0 开始的文本框序号 | 按原文本框更新。追加的文本框可省略原序号，追加幻灯片放在末尾 |
| PDF | 每页对应 `section[data-oaiof-page]` | 文字重排或整页图像。重新输出时按目标格式生成新文档 |

**原包保留有条件。** DOCX 同格式保存会重新读取来源包，定位正文修改并复制其余部件。结构不明确、存在签名或无法处理的修改可能导致保存失败。XLSX、PPTX 同格式编辑尽量沿用原包的关系与媒体。丢失原表、改变表名或顺序、删除已有幻灯片或文本框可能触发拒绝保存。保留未编辑部件和在编辑区还原所有视觉效果是两项不同的能力。

[office_formats.cpp](./src/io/office_formats.cpp) 限制单张工作表的已用矩形不超过 300,000 格。CSV、TSV 的输入上限为 128 MiB 和 300,000 个字段。XLSX、PPTX 读取的包部件解压后合计上限为 256 MiB。空白格、HTML、图片和撤销快照还会占用额外内存。

## 标签、撤销和保存

[共享编辑器](./ui_web/index.html)为每个标签维护 HTML、源路径、当前分区、修改版本、保存基线与撤销历史。连续输入在短时间内合并。历史按条数与 HTML 长度裁剪，至少保留最近两条可用快照。大文档仍需完整序列化。

1. 保存时记录 `reqId`、标签 ID、编辑版本和已提交的 HTML。宿主收到 `saveFile`，用 `path` 作为编辑来源。`isSaveAs` 表示另选目标，`exportCopy` 表示仅导出副本。
2. 宿主用 `onFileSaved`、`onSaveCancelled` 或 `onExportDone` 回复。成功回执更新发起标签，保存过程中发生的新修改保留星号。导出副本不会改写原标签的路径和保存基线。
3. 关闭已修改标签时可保存、放弃或取消。桌面关闭窗口及 Android 返回键触发 `requestClose()`，逐个处理修改后才发送 `closeWindow`。系统强制结束进程时无法依靠该流程恢复内容。
4. 核心写入普通本地文件时，在目标目录下生成临时输出。覆盖前将旧内容保留到 `.oaiof.bak`，再替换目标。备份只保留上一版。系统打印、移动端外部存储和第三方文件提供方有各自的提交方式。
5. 宿主允许使用 localStorage 时，可自行启用本机草稿。只存未提交的文件名和编辑 HTML，未加密，不记录源文件路径。恢复为副本后请另存。Windows 通过 WebView2 的资源请求回调从内存返回嵌入页面，为本地存储提供稳定的来源。草稿只在当前 WebView 配置中可用。

### 宿主差异

| 平台 | 编辑与保存 | PDF 输出 |
|---|---|---|
| [Windows](./platforms/windows/) | WebView2 使用本地路径。`--classic` 或回退模式使用 [RichEdit](./src/ui/)，以文字编辑为主 | WebView2 优先 `PrintToPdf`。经典界面和主程序转换可调用系统 PDF 打印钩子，失败时可回退内置输出 |
| [Linux](./platforms/linux/) | GTK3 文件对话框与 WebKit2GTK。`--mcp` 可从已构建的桌面程序启动服务 | 内置输出 |
| [Android](./platforms/android/) | 文档 URI 与独立缓存文件配对。先生成新文件，再写入系统文件提供方 | 系统打印适配器，用户选择保存为 PDF |
| [iOS](./platforms/ios/) | [DocumentWorkspace](./platforms/ios/Oaiof/DocumentWorkspace.swift) 为各文件分配独立临时目录。每次保存都通过 Files 选择位置，成功后保留新的私有工作副本 | 用编辑 HTML 生成 PDF 后交给 Files 导出 |

Windows、Linux 和 Android 将网页嵌入生成头文件，iOS 将网页加入应用资源。打印样式隐藏工具栏、标签、状态栏和弹窗，解除编辑区滚动裁剪并显示各分区。直接在浏览器打开网页只适合预览，无法调用原生文档转换器。

## PDF 和兼容格式

- Windows、Linux 和 Android 通过 [CMake 依赖配置](./cmake/pdfium.cmake) 引入 PDFium。[pdf.cpp](./src/io/pdf.cpp) 按页提取文字和图像对象，缺少文字时渲染整页 PNG，图片累计超过 128 MiB 会中止导入。文件附件的预览另限 32 MiB。内置 PDF 输出将识别出的 MP4 和 WebM 作为文件附件写入，无法提取的附件会阻止此类导出。iOS 使用 PDFKit，空文字页转为 JPEG。两条路径都没有 OCR。
- 内置输出按 A4 排版，支持中文文本、简单表格、常见 8 位 PNG 和 JPEG。宽表格按每组最多 10 列分段。[字体子集生成器](./src/io/pdf_font.cpp)从随应用提供的 [Oaiof Sans](./assets/fonts/README.md) 提取所需的 TrueType 字形及字宽。PDF 使用 Identity-H 和 CIDToGIDMap 绘制字形，使用 ToUnicode 保留原文字。排版按子集字宽折行。无法加载字体时会中止导出。它不会恢复 PDF 交互表单、原版页面坐标或完整的 Office 绘图对象。
- 旧格式通过本机 `soffice --headless --convert-to` 调用 [LibreOffice 过滤器](https://help.libreoffice.org/latest/en-US/text/shared/guide/convertfilters.html)。每次转换使用临时输入和独立配置目录。桌面可通过 `OAIOF_SOFFICE` 指定程序路径。宏与模板包按同类普通 OOXML 读取，输出为新的非宏文档。

## 回归验证

- [核心测试](./tests/test_oaiof.cpp)检查统计、ZIP、格式转换、PDF、C ABI 和 MCP。Windows 另有隐藏 RichEdit 窗口测试。可选的 `OAIOF_SPEC_DOCX` 需要符合断言的专用样本，未配置时标记跳过。
- [文字往返测试](./tests/test_word_roundtrip.cpp)检查 DOCX 原包、页眉页脚、链接、编号、表格、图片和 RTF。[工作簿与演示测试](./tests/test_office_formats.cpp)检查工作表关系、共享字符串、公式、幻灯片和分隔文本。
- [跨格式集成测试](./tests/test_formats.cpp)检查 MCP 结构化编辑、分页缓存更新、跨样式文字替换、备份与失败保护、中文 PDF 分页。启用 PDFium 后另测 PDF 文本与图像页导入。设置 `OAIOF_TEST_LIBREOFFICE=1` 可验证九种旧格式和 OpenDocument 文件的转换、重读与原件保护。
- [编辑器测试](./tests/test_ui.cjs)使用 Node.js 与 jsdom 模拟宿主，覆盖延迟回执、关闭与取消、独立撤销、分区编辑和导出。真机仍需检查输入法、文件选择器、同名文件、取消写入、打印分页以及使用目标办公软件重开结果。
- [工作流](./.github/workflows/release.yml)在 PR、版本标签和手动触发时构建。发布任务要求版本标签以及界面测试、四端构建均成功。构建产物不能替代设备上的功能验收。
