# Oaiof Sans Regular

`OaiofSans.ttf` 供 oaiof 导出 PDF 时嵌入。它是 [Google Fonts 的 Noto Sans SC](https://github.com/google/fonts/tree/a85815a42757630ce188fdad368c2dfc444d4773/ofl/notosanssc) 的修改版。[上游元数据](https://github.com/google/fonts/blob/a85815a42757630ce188fdad368c2dfc444d4773/ofl/notosanssc/METADATA.pb) 指向 [Noto CJK](https://github.com/notofonts/noto-cjk/tree/523d033d6cb47f4a80c58a35753646f5c3608a78)。

原字体版权归 Adobe 所有。此修改版保留 [SIL Open Font License 1.1](https://openfontlicense.org/open-font-license-official-text/) 许可，随字体分发时请附上 [OFL.txt](./OFL.txt)。字体的 `name` 表也包含原作者信息和许可全文。项目根目录的软件许可不适用于此字体。

## 导出参数

| 项目 | 值 |
|---|---|
| 家族名、PostScript 名 | Oaiof Sans、OaiofSans |
| 轮廓、字重 | 静态 TrueType `glyf`，400 |
| 每 em 单位数 | 1000 |
| `head` 字形边界 | −1002、−549、2413、1323 |
| `hhea` 上升、下降、行间距 | 1160、−288、0 |
| `OS/2` 排版上升、下降、大写高度 | 880、−120、733 |
| 字形数量、水平度量数量 | 均为 30,402 |
| Unicode 映射 | 30,890 个码位及 25 个变体序列 |

保留源字体全部 Unicode 映射，覆盖常用简繁汉字、拉丁文字及标点。中文采用简体中文地区字形，部分罕用汉字和表情符号没有收录。直接读取 `cmap` 格式 12 支持基本多文种平面以外的字符。从 `hmtx` 获取字宽，常用汉字宽 1000，空格宽 224。此版本只用于水平排版。

## 重建

在项目根目录下使用 Python 3.12 和 [fontTools](https://fonttools.readthedocs.io/en/latest/varLib/instancer.html) 执行以下命令。日常编译和运行直接使用已生成的 TTF。

```sh
python -m pip install fonttools==4.60.1
python assets/fonts/rebuild.py
```

脚本从固定版本下载 [NotoSansSC\[wght\].ttf](https://raw.githubusercontent.com/google/fonts/a85815a42757630ce188fdad368c2dfc444d4773/ofl/notosanssc/NotoSansSC%5Bwght%5D.ttf)，也可在命令末尾追加原始 TTF 的本地路径。脚本校验源文件和许可的 SHA-256，将字重轴固定为 400，去除字形提示指令、竖排度量、GSUB、GPOS 和无引用的内部字形，更新字体名称并核对码位与变体序列。

| 文件 | 字节数 | SHA-256 |
|---|---:|---|
| 原始可变字体 | 17,772,300 | `a3041811a78c361b1de50f953c805e0244951c21c5bd412f7232ef0d899af0da` |
| OaiofSans.ttf | 10,282,956 | `d3f4a6ea06a16051e15fbf5ef2f739412a0316913caad2c0517801fdb71c0507` |
