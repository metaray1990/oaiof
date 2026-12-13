# 图文与视频集成测试

四份样本使用同一个原创场景“湖畔日出”。`cover.png` 是短片最后一帧，`poster.png` 是另一时刻的预览图。`clip.mp4` 是 3 秒的无声 H.264 短片，640 × 360，24 fps。场景由 `scene.cjs` 逐帧绘制，无需下载素材。

| 样本 | 正文图片 | 视频的存放和关联方式 |
| --- | --- | --- |
| `media.docx` | DrawingML 内嵌图片 | `w:object` 通过 `oleObject` 关系引用 OLE Package 附件，VML 显示预览图 |
| `media.xlsx` | 工作表的 DrawingML 图片 | `oleObject` 引用 OLE Package 附件，通过形状编号关联 VML 预览图 |
| `media.pptx` | 左侧独立图片 | 右侧原生视频对象，`a:videoFile` 和 `p14:media` 指向同一 MP4，`a:blip` 指向封面 |
| `media.pdf` | 页内图像和可提取的中文文本 | PDF 文件附件，可在支持附件面板的阅读器里找到 `clip.mp4` |

Word 和 Excel 的附件位于 `embeddings/oleObject1.bin`，复合文件中的 `\x01Ole10Native` 流保存文件名和视频字节。只有 PPTX 使用原生视频对象。应用能否在文档内直接播放取决于阅读器、格式和解码支持。

## 生成与独立检查

需要 Node.js 22.13 或更高版本、带 `libx264` 的 FFmpeg 和 ffprobe。工具可放在 `PATH` 中，也可将 `FFMPEG`、`FFPROBE` 环境变量分别设为可执行文件的绝对路径。以下命令均在仓库根目录执行。

```sh
npm ci --prefix tests/media
npm test --prefix tests/media
```

生成器会写入并覆盖 `dist/media-examples/` 中的四个样本和三个源媒体文件。只生成可用 `npm run generate --prefix tests/media`。保留现场、仅检查现有样本可用 `npm run verify --prefix tests/media`。

`verify.cjs` 用 FFmpeg 解码两张 PNG 和 72 个不同的视频帧，再沿 Office 文档关系解析图片、封面和视频，逐字节比较源文件。PDF 由 PDF.js 检查标题、绘制的图片像素和视频附件内容。验证针对本组样本，未覆盖完整的 Office 规范或各阅读器的兼容性。

## 编辑、保存与播放

另在仓库根目录执行 `npm ci` 安装 jsdom，构建启用 PDF 导入的 `oaiof-mcp`。将下面的路径替换为本机程序路径。

```sh
node tests/media/roundtrip.cjs "<oaiof-mcp.exe路径>"
node tests/media/playback.cjs "<oaiof-mcp.exe路径>" "<msedge.exe路径>"
```

第一条命令用 MCP 读取样本，通过共享编辑器将标题改为“清晨湖畔”，保存到临时目录并重新打开，检查标题、媒体和 Office 包内的关联文件。第二条命令还会在支持 H.264 的无头浏览器中打开四份原件及相应副本，解码图片、播放视频并比较不同帧。

浏览器测试直接从原始 Office 包读取布局基准，检查图片和视频只在当前工作表或幻灯片内显示一次。

- PPTX 在 1360 和 720 像素宽的视口下检查幻灯片比例、六个文本框、字号、图片和视频的实际位置与大小，也检查缩放控件从 100% 到 80% 再回到 100% 的效果。
- XLSX 检查前五行单元格的内容、行高和列宽，确认图片从 A6 开始，视频从 D6 开始，两个媒体框在 100% 下均为 352 × 198 像素。缩至 80% 或横向滚动后再次核对位置。保存后还检查样式文件和原有单元格地址，避免新增空单元格。

命令会打印临时目录和两张截图的完整路径。查看 `pptx.png` 和 `xlsx.png` 即可核对原件的图文布局与视频封面。

可对第一条命令打印的临时目录中的一个或多个文件独立复核。复核前请保留本次生成的三个源媒体文件。

```sh
node tests/media/verify.cjs --contains 清晨湖畔 "<临时目录>/edited.docx" "<临时目录>/edited.pdf"
```
