# oaiof（Open AI Office）0.3.3

oaiof 在 Windows、Linux、Android 和 iOS 上提供文字编辑、工作表编辑、幻灯片文本编辑与 PDF 内容提取。四端共用 [WebView 界面](./ui_web/index.html) 和 C++20 文档核心。Windows 和 Linux 还提供命令行转换与独立的 [MCP 服务](./MCP_SPEC.md)。

## 能编辑什么

下表描述默认 WebView 编辑器的能力。**处理重要文档时，先另存副本，再用原应用核对结果。** 复杂版式、嵌入对象和跨格式转换尤其需要检查。

| 文件 | 打开与编辑 | 保存和限制 |
|---|---|---|
| DOCX | 正文、标题、列表、常用字体样式、表格、PNG 和 JPEG | 支持同格式回写。尽量保留未改动的包部件。源段落无法对应或遇到不支持的结构时可能拒绝保存 |
| XLSX | 切换或追加工作表，编辑单元格、基础样式和公式，末尾追加行列 | 支持同格式回写。公式栏可输入 `=SUM(A1:A3)`。显示缓存值或公式，需在表格软件中重算。图表、透视表和复杂格式不能直接编辑 |
| PPTX | 切换或追加幻灯片，修改及添加文本框，按原画布预览文字、图片和视频 | 支持同格式回写。复杂母版、旋转、渐变和动画可能无法完整显示。暂不支持新增图片和表格 |
| CSV、TSV | 单表文本，支持引号、分隔符与单元格内换行 | 仅保存文本值。多表在界面中导出当前表，保留全部工作表请选择 XLSX |
| RTF、HTML/HTM | 常用文字样式、列表、表格和内嵌图片 | 支持读写所实现的格式子集，复杂 RTF 控件、完整网页样式可能丢失 |
| MD、MARKDOWN、TXT | Markdown 标题、列表、基础行内样式和表格，或纯文本段落 | 支持读写。TXT 不保留排版 |
| PDF | PDFium 读取图文混排页的文字、位图和视频文件附件。没有文字层的页面转为图片，无 OCR | 可导出重排副本。原始坐标、分栏、矢量图形和交互对象可能变化，无法原位编辑 PDF 对象 |

### 查看文档中的图片和视频

打开 PPTX 或 XLSX 后，可直接在幻灯片或工作表内点视频播放。PPTX 的文字、图片和视频随画布一起缩放。XLSX 按行高、列宽及单元格锚点放置媒体，列宽按标准字体估算，特殊字体可能略有偏差。没有可用位置的附件仍在“嵌入媒体”面板显示。DOCX 正文图片和 PDF 页面位图显示在编辑区，视频附件在面板中播放。嵌入媒体目前仅供预览，不能直接替换或拖动。

- **DOCX、XLSX** 可预览以 OLE Package 嵌入的短片。**PPTX** 可预览原生视频与封面。修改文字后按原格式保存会复用原文件中的媒体和关系。跨格式导出和本机草稿不保证保留附件。
- **PDF** 支持 MP4、WebM 文件附件，使用内置 PDF 导出器可以带着这些视频另存副本。RichMedia、Movie、Screen 批注只提示其存在。iOS 的 PDFKit 导入和 Android 系统打印不具备相同的附件能力。
- 视频解码取决于系统 WebView。只读取文档内部的媒体，不启动 OLE 程序，不下载外部链接。媒体预览每份文档合计限 32 MiB，包含 Office 嵌入对象容器和封面，正文图片另计。超限或不支持的项目会显示提示。
- [测试样本和复测命令](./tests/media/README.md)覆盖中文标题、图片、H.264 视频、幻灯片缩放和图文位置、工作表锚点、编辑后重开及附件字节比对。

**编辑容量**按每张 XLSX 工作表的矩形范围计算，上限 30 万格，远处的稀疏单元格也会扩大范围。CSV 和 TSV 每个文件最多 30 万个字段。XLSX 和 PPTX 源包解压后的内容合计上限为 256 MiB。

**宏、模板和放映文件**可导入 `.docm .dotx .dotm`、`.xlsm .xltx .xltm`、`.pptm .potx .potm .ppsx .ppsm`。请另存为 DOCX、XLSX 或 PPTX 等普通文件。输出不保留宏及模板行为。

### 桌面可选的旧格式支持

保留视频请优先使用原始 DOCX、XLSX、PPTX。使用 LibreOffice 24.2.7 测试时，PPTX 转 PPT 丢失原生视频，XLS 转 XLSX 丢失嵌入视频。在转换结果没有视频时，oaiof 会尝试从不超过 32 MiB 的旧文件中读取首个 OLE Package 视频供预览，无法恢复转换前已丢失的内容。

Windows 和 Linux 可调用本机 LibreOffice。请安装 Writer、Calc、Impress，确保系统可以找到 `soffice`，或将 `OAIOF_SOFFICE` 设为可执行文件的绝对路径。移动端请先将这些文件转换为现代格式。

| 类别 | 可尝试导入 | 可另存或导出 |
|---|---|---|
| 文字 | `.doc .dot .odt .ott .fodt .wps .wpd .sxw .abw` | `.doc .odt .fodt` |
| 表格 | `.xls .xlsb .xlt .ods .ots .fods .et .dbf .dif .slk .sxc` | `.xls .ods .fods` |
| 演示 | `.ppt .pot .pps .odp .otp .fodp .dps .sxi` | `.ppt .odp .fodp` |

在 WSL 的 LibreOffice 24.2.7 环境中，DOC、XLS、PPT、ODT、ODS、ODP、FODT、FODS、FODP 已通过简单样本的写出、重新读取和原件保护测试。其余格式需根据样本确认。这些文件通过临时 DOCX、XLSX 或 PPTX 进入编辑器，需另存。可识别的扩展名见 [格式分派](./src/io/document_io.cpp)，实际效果取决于文件内容和本机 [LibreOffice 转换过滤器](https://help.libreoffice.org/latest/en-US/text/shared/guide/convertfilters.html)。

## 保存与导出

- **保存**更新可回写的当前文档。每个标签独立撤销和重做，`*` 表示仍有未保存的修改。经 C++ 核心覆盖本地普通文件时，上一个版本保留为 `原文件名.oaiof.bak`。系统打印和移动端文件提供方不保证产生该备份。
- **本机草稿**默认关闭，只有 WebView 允许本地存储时才显示。启用后会在本机未加密保存未提交的文件名和编辑内容。重新启动后可恢复为独立副本，需另存。草稿不包含原始 Office 包，受设备存储配额限制。
- **另存为**成功后切换到新文件。跨文种转换、多工作表导出分隔文本和 PDF 输出会改为导出副本。**格式转换**始终保留当前标签和修改状态。桌面端还可以直接转换磁盘文件。
- **导出 PDF** 在 Windows 通常使用 WebView2 打印。含媒体预览节点时改用内置导出器，尽量保留图片与视频附件，图文会按 A4 页面重排。Android 通过系统打印界面选择保存为 PDF。Linux、iOS 和独立 MCP 可用内置 A4 分页输出。自 0.3.1 起，内置导出器嵌入文档使用的中文字体子集，并写入用于搜索与复制的 Unicode 映射。旧版导出的 PDF 请从原文档重新导出。部分罕见字和表情符号可能显示为方框。
- Android 使用系统文件选择器和文档 URI。iOS 在独立工作副本上编辑，每次保存均通过“文件”选择目标。关闭应用前请确认写入成功。

## 从源码构建

从仓库根目录执行。桌面构建需要 CMake 3.20+ 和 C++20 编译器。

项目包含导出所用的 [Oaiof Sans 字体](./assets/fonts/README.md)。常规编译和运行无需另装字体。分发程序时请保留随附的 [OFL.txt](./assets/fonts/OFL.txt)。

**PDF 导入依赖**由 [cmake/pdfium.cmake](./cmake/pdfium.cmake) 管理。Windows、Linux、Android 默认尝试下载匹配架构的 [PDFium 8206 二进制包](https://github.com/bblanchon/pdfium-binaries/releases/tag/chromium%2F8206) 并校验 SHA-256。配置日志出现 `PDFium import enabled` 即为已启用。下载失败或架构无预设包时，常规构建仍可导出 PDF，校验失败会停止配置。iOS 使用系统 PDFKit。

离线配置可向 CMake 传入 `-DOAIOF_PDFIUM_DIR=/path/to/extracted-bundle`，指向包含 `include`、`lib`、许可证及对应运行库的已解压目录。传入 `-DOAIOF_PDFIUM=OFF` 可关闭导入。Android 需按 ABI 向原生 CMake 传参。分发启用 PDFium 的程序时请带上对应运行库和 `pdfium-notices`。

### Windows 11

使用 MSI 安装后，在「设置 → 应用 → 默认应用」中搜索并打开 `oaiof`。依次点击 `.docx`、`.xlsx`、`.pptx` 和 `.pdf` 下的当前应用，选择 **oaiof**，点击 **设置默认值**。安装包会注册这四种格式并保留原来的默认应用。PDF 打开后会提取文字，原版面可能发生变化。

安装 Visual Studio 2022 的 C++ 桌面开发组件和 WebView2 Runtime。CMake 会尝试下载 WebView2 SDK。若 SDK 或 Runtime 不可用，或传入 `--classic`，程序使用 Win32 RichEdit 文字编辑器。编辑原生工作表及幻灯片请使用 WebView2 界面。

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
.\build\Release\oaiof.exe
.\build\Release\oaiof-mcp.exe --version
```

在 ARM64 主机上可将 `-A x64` 改为 `-A ARM64`，并使用对应的编译工具和依赖包。

### Linux

以 Ubuntu 24.04 为例。CMake 也会检测 `webkit2gtk-4.0`。若缺少 GTK3 或 WebKit2GTK 开发包，仍可构建核心、测试与 `oaiof-mcp`，不会生成含 `--convert` 的桌面程序。

```bash
sudo apt-get update
sudo apt-get install -y build-essential cmake pkg-config libgtk-3-dev libwebkit2gtk-4.1-dev
cmake -S . -B build_linux -DCMAKE_BUILD_TYPE=Release
cmake --build build_linux -j
ctest --test-dir build_linux --output-on-failure
./build_linux/oaiof-mcp --version
./build_linux/oaiof
```

### Android 7.0+（API 24）

用 Android Studio 打开 `platforms/android`，或配置 JDK 17 与 Android SDK 后执行以下命令。Gradle Wrapper 构建 `arm64-v8a`、`armeabi-v7a` 和 `x86_64`，Windows 下使用 `gradlew.bat`。

```bash
sdkmanager --install "platforms;android-34" "build-tools;35.0.0" "ndk;28.2.13676358" "cmake;3.22.1"
cd platforms/android
chmod +x gradlew
./gradlew assembleDebug
```

调试包位于 `app/build/outputs/apk/debug/`。可在连接的测试设备上执行 `./gradlew installDebug` 后启动应用。

### iOS 15+

在安装 Xcode 和 XcodeGen 的 macOS 上生成项目并编译模拟器版本。也可用 Xcode 打开生成的 `Oaiof.xcodeproj`，选择模拟器运行。

```bash
cd platforms/ios
xcodegen generate
xcodebuild -project Oaiof.xcodeproj -scheme Oaiof -configuration Debug \
  -destination 'generic/platform=iOS Simulator' CODE_SIGNING_ALLOWED=NO build
```

## 转换和 MCP

桌面程序按目标扩展名转换文件，源与目标必须不同。以下示例使用已存在的输入文件。

```powershell
.\build\Release\oaiof.exe --convert input.docx output.pdf
```

```bash
./build_linux/oaiof --convert report.xlsx first-sheet.csv
./build_linux/oaiof --convert slides.pptx slides.html
```

`oaiof-mcp` 通过标准输入输出提供 10 个工具，协议版本为 MCP `2024-11-05`。将下方 `command` 换成机器上的可执行文件绝对路径。Windows 使用 `oaiof-mcp.exe`。

```json
{
  "mcpServers": {
    "oaiof": {
      "command": "/absolute/path/to/oaiof-mcp",
      "args": []
    }
  }
}
```

需要保留工作表、公式或文本框的对应关系时，用 `doc_read` 的 `format="editable_html"` 读取完整编辑视图。保留 `data-oaiof-*` 属性，修改内容后通过 `doc_create` 传入 `content_format="html"`、`source_path` 和目标 `path`。详细参数见 [MCP_SPEC.md](./MCP_SPEC.md)。

## 验证与发布

在仓库根目录使用 Node.js 22 与 npm 运行编辑器测试。桌面原生测试使用前面的 CTest 命令。

```bash
npm ci
npm test
```

已安装 LibreOffice 的桌面环境可在运行 CTest 前设置环境变量 `OAIOF_TEST_LIBREOFFICE=1`，以执行额外的九种格式往返测试。Linux 工作流默认运行这组测试。

jsdom 测试模拟宿主回调。真机验收还应覆盖系统文件选择、取消保存、同名文件、多页 PDF 和跨应用重开。更多检查项见 [工程说明](./ARCHITECTURE.md)。

[构建工作流](./.github/workflows/release.yml) 包含 Windows MSI、Linux DEB、Android APK 和未签名 iOS IPA。带 `unsigned` 的安装包需要签名后才能用于真机安装。
