# oaiof (Open AI Office) — Cross-Platform C++20 Edition

一款参考主流办公软件通用界面布局与开放文档标准的跨平台轻量级桌面/移动办公文字软件：
- **100% 跨平台标准 C++20 核心引擎**（[src/core/](./src/core/)、[src/io/](./src/io/)、[include/oaiof_c_api.h](./include/oaiof_c_api.h)）：内置纯 C++ ZIP/Inflate、OOXML (`.docx`) 样式继承/表格/图片编解码、RTF/HTML/Markdown/TXT 互转与 PDF 导出。
- **四端系统原生 WebView 统一 UI 薄壳**（[ui_web/index.html](./ui_web/index.html)）：桌面端与移动端自适应响应式排版，四端保持一致的表格、内嵌图片、字体颜色与文档布局渲染，同时支持中/英文系统输入法。

架构与界面布局设计见 [ARCHITECTURE.md](./ARCHITECTURE.md)，原生 MCP 协议规范见 [MCP_SPEC.md](./MCP_SPEC.md)。

---

## 原生 MCP 服务（支持 AI Agent 调用）

`oaiof` 在 C++ 核心层原生实现了 **Model Context Protocol (MCP `2024-11-05`, JSON-RPC 2.0 over stdio)** 服务端，编出独立轻量二进制 **`oaiof-mcp.exe`**（Windows）/ **`oaiof-mcp`**（Linux），提供 `doc_inspect`、`doc_read`、`doc_create`、`doc_append_paragraph`、`doc_append_table`、`doc_replace_text`、`doc_set_style`、`doc_delete_block`、`doc_convert`、`doc_extract_images` 共 10 个 Office 工具：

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

---

## 支持平台与架构

| 平台 | 原生薄壳路径 | UI 渲染后端 |
|---|---|---|
| **Windows 11** | `platforms/windows/` | Edge **WebView2** 静态加载器（缺失 Runtime 或传 `--classic` 时自动回退原生 Win32 `RICHEDIT50W`） |
| **Linux Ubuntu 22.04+** | `platforms/linux/` | **GTK 3 + WebKit2GTK** (`webkit2gtk-4.1` / `4.0`) |
| **Android (7.0+ / API 24+)** | `platforms/android/` | **Android WebView + NDK CMake + JNI** |
| **iOS (15.0+)** | `platforms/ios/` | **SwiftUI + WKWebView + C ABI**（XcodeGen `project.yml`） |

---

## 各平台编译与运行

### 1. Windows 11 (MSVC + CMake)
```powershell
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release

# 运行原生自动化测试
.\build\Release\oaiof_tests.exe

# 启动 Windows 11 WebView2 界面（支持直接传文件路径）
.\build\Release\oaiof.exe sample.docx

# 强制启动经典 Win32 RichEdit 界面
.\build\Release\oaiof.exe --classic sample.docx

# 无头命令行格式转换
.\build\Release\oaiof.exe --convert input.docx output.pdf
```

### 2. Linux Ubuntu 22.04 / 24.04+
```bash
sudo apt update
sudo apt install -y build-essential cmake pkg-config libgtk-3-dev libwebkit2gtk-4.1-dev

cmake -B build_linux -DCMAKE_BUILD_TYPE=Release
cmake --build build_linux -j

# 运行核心引擎测试
./build_linux/oaiof_tests

# 启动 Ubuntu 桌面端（若已安装 libwebkit2gtk-4.1-dev）
./build_linux/oaiof sample.docx
```

### 3. Android (Android Studio / Gradle + NDK)
使用 Android Studio 打开 `platforms/android` 目录直接构建，或在命令行运行：
```bash
cd platforms/android
./gradlew assembleDebug
```

### 4. iOS (macOS + XcodeGen + Xcode)
```bash
cd platforms/ios
xcodegen generate
open Oaiof.xcodeproj
```
