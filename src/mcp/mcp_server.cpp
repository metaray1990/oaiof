#include "mcp/mcp_server.hpp"

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <vector>

#include "core/document_model.hpp"
#include "io/converter.hpp"

namespace oaiof {

namespace fs = std::filesystem;

namespace {

fs::path u8_path(const std::string& s) {
    return fs::path(std::u8string(s.begin(), s.end()));
}

std::string to_u8_str(const fs::path& p) {
    auto u8 = p.u8string();
    return std::string(u8.begin(), u8.end());
}

std::string to_lower_ascii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool parse_hex_color_str(const std::string& raw, Color& out) {
    std::string s = raw;
    if (!s.empty() && s[0] == '#') s = s.substr(1);
    if (s.size() != 6) return false;
    try {
        unsigned r = std::stoul(s.substr(0, 2), nullptr, 16);
        unsigned g = std::stoul(s.substr(2, 2), nullptr, 16);
        unsigned b = std::stoul(s.substr(4, 2), nullptr, 16);
        out = make_color(static_cast<uint8_t>(r), static_cast<uint8_t>(g), static_cast<uint8_t>(b));
        return true;
    } catch (...) {
        return false;
    }
}

std::string color_hex_hash(Color c) {
    char buf[10]{};
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X", c.r, c.g, c.b);
    return std::string(buf);
}

int parse_align_str(const std::string& s) {
    std::string low = to_lower_ascii(s);
    if (low == "center") return 1;
    if (low == "right") return 2;
    if (low == "justify") return 3;
    return 0;
}

std::string align_to_str(int a) {
    switch (a) {
    case 1: return "center";
    case 2: return "right";
    case 3: return "justify";
    default: return "left";
    }
}

int parse_list_str(const std::string& s) {
    std::string low = to_lower_ascii(s);
    if (low == "bullet") return 1;
    if (low == "numbered" || low == "number") return 2;
    return 0;
}

std::string para_plain_utf8(const Paragraph& p) {
    std::wstring w;
    for (const auto& r : p.runs) {
        if (!r.is_image && !r.is_page_break) w += r.text;
    }
    return wide_to_utf8(w);
}

std::string model_to_markdown_str(const DocumentModel& model) {
    std::ostringstream oss;
    int num_idx = 0;
    for (size_t bi = 0; bi < model.blocks.size(); ++bi) {
        const auto& blk = model.blocks[bi];
        if (blk.kind == DocBlock::Kind::Paragraph) {
            const auto& p = blk.paragraph;
            if (p.heading_level == 1) { oss << "# "; num_idx = 0; }
            else if (p.heading_level == 2) { oss << "## "; num_idx = 0; }
            else if (p.heading_level == 3) { oss << "### "; num_idx = 0; }
            else if (p.list_type == 1) { oss << "- "; num_idx = 0; }
            else if (p.list_type == 2) { oss << (++num_idx) << ". "; }
            else { num_idx = 0; }

            for (const auto& r : p.runs) {
                if (r.is_page_break) { oss << "\n---\n"; continue; }
                if (r.is_image) { oss << "[image:" << r.image.format << "]"; continue; }
                std::string txt = wide_to_utf8(r.text);
                if (txt.empty()) continue;
                bool is_h = (p.heading_level > 0);
                if (!is_h && r.bold) oss << "**";
                if (r.italic) oss << "*";
                if (r.strike) oss << "~~";
                oss << txt;
                if (r.strike) oss << "~~";
                if (r.italic) oss << "*";
                if (!is_h && r.bold) oss << "**";
            }
        } else {
            num_idx = 0;
            const auto& tbl = blk.table;
            for (size_t ri = 0; ri < tbl.rows.size(); ++ri) {
                oss << "|";
                for (const auto& cell : tbl.rows[ri].cells) {
                    std::string cell_txt;
                    for (size_t pi = 0; pi < cell.paragraphs.size(); ++pi) {
                        if (pi > 0) cell_txt += " ";
                        cell_txt += para_plain_utf8(cell.paragraphs[pi]);
                    }
                    oss << " " << cell_txt << " |";
                }
                oss << "\n";
                if (ri == 0) {
                    oss << "|";
                    for (size_t ci = 0; ci < tbl.rows[ri].cells.size(); ++ci) oss << " --- |";
                    oss << "\n";
                }
            }
        }
        if (bi + 1 < model.blocks.size()) oss << "\n";
    }
    return oss.str();
}

Json para_to_json(const Paragraph& p, size_t idx) {
    Json obj = Json::object();
    obj["block_index"] = idx;
    obj["type"] = "paragraph";
    obj["heading_level"] = p.heading_level;
    obj["align"] = align_to_str(p.align);
    obj["list_type"] = (p.list_type == 1 ? "bullet" : (p.list_type == 2 ? "numbered" : "none"));
    obj["text"] = para_plain_utf8(p);

    Json runs = Json::array();
    for (const auto& r : p.runs) {
        Json rj = Json::object();
        if (r.is_image) {
            rj["kind"] = "image";
            rj["format"] = r.image.format;
            rj["bytes"] = r.image.data.size();
            rj["width_twips"] = r.image.width_twips;
            rj["height_twips"] = r.image.height_twips;
        } else if (r.is_page_break) {
            rj["kind"] = "page_break";
        } else {
            rj["kind"] = "text";
            rj["text"] = wide_to_utf8(r.text);
            rj["font_family"] = wide_to_utf8(r.font_family);
            rj["font_size_pt"] = r.font_size_pt;
            rj["bold"] = r.bold;
            rj["italic"] = r.italic;
            rj["underline"] = r.underline;
            if (r.has_color) rj["color"] = color_hex_hash(r.color);
        }
        runs.push_back(std::move(rj));
    }
    obj["runs"] = std::move(runs);
    return obj;
}

Json table_to_json(const Table& tbl, size_t idx) {
    Json obj = Json::object();
    obj["block_index"] = idx;
    obj["type"] = "table";
    obj["align"] = align_to_str(tbl.align);
    obj["row_count"] = tbl.rows.size();

    Json rows = Json::array();
    for (const auto& row : tbl.rows) {
        Json r_arr = Json::array();
        for (const auto& cell : row.cells) {
            std::string cell_txt;
            for (size_t pi = 0; pi < cell.paragraphs.size(); ++pi) {
                if (pi > 0) cell_txt += "\n";
                cell_txt += para_plain_utf8(cell.paragraphs[pi]);
            }
            r_arr.push_back(std::move(cell_txt));
        }
        rows.push_back(std::move(r_arr));
    }
    obj["rows"] = std::move(rows);
    return obj;
}

size_t replace_in_wstring(std::wstring& text, const std::wstring& needle, const std::wstring& repl, bool case_sensitive, bool replace_all) {
    if (needle.empty()) return 0;
    auto eq_char = [case_sensitive](wchar_t a, wchar_t b) {
        return case_sensitive ? (a == b) : (std::towlower(a) == std::towlower(b));
    };

    size_t count = 0;
    size_t pos = 0;
    while (pos + needle.size() <= text.size()) {
        bool match = true;
        for (size_t k = 0; k < needle.size(); ++k) {
            if (!eq_char(text[pos + k], needle[k])) {
                match = false;
                break;
            }
        }
        if (match) {
            text.replace(pos, needle.size(), repl);
            pos += repl.size();
            ++count;
            if (!replace_all) break;
        } else {
            ++pos;
        }
    }
    return count;
}

Json make_prop(const std::string& type, const std::string& desc) {
    Json p = Json::object();
    p["type"] = type;
    p["description"] = desc;
    return p;
}

Json make_tool_schema(
    const std::string& name,
    const std::string& desc,
    Json props,
    std::vector<std::string> required) {
    Json tool = Json::object();
    tool["name"] = name;
    tool["description"] = desc;
    Json schema = Json::object();
    schema["type"] = "object";
    schema["properties"] = std::move(props);
    Json req = Json::array();
    for (auto& r : required) req.push_back(std::move(r));
    schema["required"] = std::move(req);
    tool["inputSchema"] = std::move(schema);
    return tool;
}

Json make_tool_result(const Json& payload, bool is_error) {
    Json res = Json::object();
    Json content = Json::array();
    Json item = Json::object();
    item["type"] = "text";
    item["text"] = payload.is_string() ? payload.as_string() : payload.dump();
    content.push_back(std::move(item));
    res["content"] = std::move(content);
    res["isError"] = is_error;
    return res;
}

Json make_error_result(const std::string& msg) {
    Json obj = Json::object();
    obj["error"] = msg;
    return make_tool_result(obj, true);
}

void parse_markdown_lines_into_model(const std::string& content_u8, const std::wstring& font_family, float font_size_pt, DocumentModel& out) {
    std::wstring w = utf8_to_wide(content_u8);
    out.blocks.clear();
    size_t start = 0;
    while (start <= w.size()) {
        size_t end = w.find(L'\n', start);
        std::wstring line = (end == std::wstring::npos) ? w.substr(start) : w.substr(start, end - start);
        if (!line.empty() && line.back() == L'\r') line.pop_back();

        Paragraph p;
        TextRun r;
        r.font_family = font_family;
        r.font_size_pt = font_size_pt;

        if (line.rfind(L"### ", 0) == 0) {
            p.heading_level = 3; r.bold = true; r.font_size_pt = 13.5f; r.text = line.substr(4);
        } else if (line.rfind(L"## ", 0) == 0) {
            p.heading_level = 2; r.bold = true; r.font_size_pt = 16.0f; r.text = line.substr(3);
        } else if (line.rfind(L"# ", 0) == 0) {
            p.heading_level = 1; r.bold = true; r.font_size_pt = 22.0f; r.text = line.substr(2);
        } else if (line.rfind(L"- ", 0) == 0 || line.rfind(L"* ", 0) == 0) {
            p.list_type = 1; r.text = line.substr(2);
        } else {
            r.text = line;
        }
        if (!r.text.empty()) p.runs.push_back(std::move(r));
        out.blocks.push_back(DocBlock::make_paragraph(std::move(p)));
        if (end == std::wstring::npos) break;
        start = end + 1;
    }
    if (out.blocks.empty()) out.blocks.push_back(DocBlock::make_paragraph());
}

} // namespace

Json McpServer::list_tools_payload() const {
    Json tools = Json::array();

    {
        Json props = Json::object();
        props["path"] = make_prop("string", "文档文件路径 (.docx, .rtf, .html, .md, .txt)");
        tools.push_back(make_tool_schema(
            "doc_inspect",
            "检查文档元数据、块数/表格数/图片数、中英文字数统计以及标题大纲。",
            std::move(props), {"path"}));
    }
    {
        Json props = Json::object();
        props["path"] = make_prop("string", "文档文件路径");
        props["format"] = make_prop("string", "返回格式: markdown (默认) | text | html | blocks_json");
        props["offset"] = make_prop("integer", "起始 block 索引 (默认 0)");
        props["limit"] = make_prop("integer", "最多返回的 block 数量 (默认 100)");
        tools.push_back(make_tool_schema(
            "doc_read",
            "读取文档内容，支持按 block 分页及 Markdown/纯文本/HTML/结构化 JSON 输出。",
            std::move(props), {"path"}));
    }
    {
        Json props = Json::object();
        props["path"] = make_prop("string", "要创建的目标文件路径 (.docx/.rtf/.html/.md/.txt/.pdf)");
        props["content"] = make_prop("string", "初始文档内容（可选）");
        props["content_format"] = make_prop("string", "初始内容格式: markdown (默认) | html | text");
        props["font_family"] = make_prop("string", "默认字体，如 Microsoft YaHei / SimSun");
        props["font_size_pt"] = make_prop("number", "默认字号 (pt)，默认 12");
        tools.push_back(make_tool_schema(
            "doc_create",
            "创建并保存新文档，可选直接写入 Markdown/HTML/纯文本初始内容。",
            std::move(props), {"path"}));
    }
    {
        Json props = Json::object();
        props["path"] = make_prop("string", "目标文档路径（若不存在将自动创建）");
        props["text"] = make_prop("string", "要追加的段落文本");
        props["heading_level"] = make_prop("integer", "标题等级: 0=正文, 1=一级标题, 2=二级标题, 3=三级标题");
        props["align"] = make_prop("string", "对齐方式: left | center | right | justify");
        props["font_family"] = make_prop("string", "字体名");
        props["font_size_pt"] = make_prop("number", "字号 (pt)");
        props["bold"] = make_prop("boolean", "是否加粗");
        props["italic"] = make_prop("boolean", "是否斜体");
        props["underline"] = make_prop("boolean", "是否下划线");
        props["color"] = make_prop("string", "字体颜色十六进制，如 #17365D");
        props["list_type"] = make_prop("string", "列表类型: none | bullet | numbered");
        tools.push_back(make_tool_schema(
            "doc_append_paragraph",
            "向文档末尾追加一个带完整字体、颜色、标题层级和对齐格式的段落。",
            std::move(props), {"path", "text"}));
    }
    {
        Json props = Json::object();
        props["path"] = make_prop("string", "目标文档路径");
        Json hdrs = make_prop("array", "表头列名字符串数组");
        hdrs["items"] = make_prop("string", "列名");
        props["headers"] = std::move(hdrs);
        Json rows_p = make_prop("array", "数据行二维字符串数组");
        Json row_item = make_prop("array", "单行单元格数组");
        row_item["items"] = make_prop("string", "单元格文本");
        rows_p["items"] = std::move(row_item);
        props["rows"] = std::move(rows_p);
        props["header_bg"] = make_prop("string", "表头底纹色，默认 #EEF4F8");
        props["align"] = make_prop("string", "表格对齐: left | center | right");
        tools.push_back(make_tool_schema(
            "doc_append_table",
            "向文档末尾追加带表头底纹和边框的结构化表格。",
            std::move(props), {"path", "headers", "rows"}));
    }
    {
        Json props = Json::object();
        props["path"] = make_prop("string", "文档路径");
        props["find"] = make_prop("string", "要查找的文本");
        props["replace"] = make_prop("string", "替换文本");
        props["case_sensitive"] = make_prop("boolean", "是否区分大小写，默认 true");
        props["replace_all"] = make_prop("boolean", "是否全部替换，默认 true");
        tools.push_back(make_tool_schema(
            "doc_replace_text",
            "在文档正文和表格单元格中查找替换文本，完整保留既有格式、表格与图片。",
            std::move(props), {"path", "find", "replace"}));
    }
    {
        Json props = Json::object();
        props["path"] = make_prop("string", "文档路径");
        props["block_index"] = make_prop("integer", "目标块索引 (-1 表示应用到全文所有段落)");
        props["font_family"] = make_prop("string", "字体名");
        props["font_size_pt"] = make_prop("number", "字号 (pt)");
        props["bold"] = make_prop("boolean", "加粗");
        props["italic"] = make_prop("boolean", "斜体");
        props["underline"] = make_prop("boolean", "下划线");
        props["color"] = make_prop("string", "文字颜色 (#RRGGBB)");
        props["align"] = make_prop("string", "段落对齐: left | center | right | justify");
        tools.push_back(make_tool_schema(
            "doc_set_style",
            "修改指定块或全文的字体、字号、粗斜体、下划线、颜色和段落对齐。",
            std::move(props), {"path"}));
    }
    {
        Json props = Json::object();
        props["path"] = make_prop("string", "文档路径");
        props["block_index"] = make_prop("integer", "要删除的块索引 (0-based)");
        tools.push_back(make_tool_schema(
            "doc_delete_block",
            "按索引删除文档中的指定段落或表格块。",
            std::move(props), {"path", "block_index"}));
    }
    {
        Json props = Json::object();
        props["src_path"] = make_prop("string", "源文档路径 (.docx/.rtf/.html/.md/.txt)");
        props["dst_path"] = make_prop("string", "目标输出路径 (.docx/.rtf/.html/.md/.txt/.pdf)");
        tools.push_back(make_tool_schema(
            "doc_convert",
            "将文档无损或高保真转换为目标格式（含 PDF 导出）。",
            std::move(props), {"src_path", "dst_path"}));
    }
    {
        Json props = Json::object();
        props["path"] = make_prop("string", "源文档路径 (.docx/.html)");
        props["output_dir"] = make_prop("string", "导出图片的目标目录");
        tools.push_back(make_tool_schema(
            "doc_extract_images",
            "提取文档中的所有内嵌 PNG/JPEG 图片到指定目录并返回元信息。",
            std::move(props), {"path", "output_dir"}));
    }

    Json res = Json::object();
    res["tools"] = std::move(tools);
    return res;
}

Json McpServer::call_tool(const std::string& name, const Json& args, bool& is_error) {
    is_error = false;
    std::string err;

    if (name == "doc_inspect") {
        std::string path = args.get_string("path");
        DocumentModel model;
        if (!load_file_to_model_utf8(path, model, &err)) {
            is_error = true;
            return make_error_result(err);
        }
        auto stats = model.compute_stats();
        std::error_code ec;
        uintmax_t bytes = fs::file_size(u8_path(path), ec);

        Json outline = Json::array();
        for (size_t i = 0; i < model.blocks.size(); ++i) {
            const auto& b = model.blocks[i];
            if (b.kind == DocBlock::Kind::Paragraph && b.paragraph.heading_level > 0) {
                Json h = Json::object();
                h["block_index"] = i;
                h["level"] = b.paragraph.heading_level;
                h["text"] = para_plain_utf8(b.paragraph);
                outline.push_back(std::move(h));
            }
        }

        Json st = Json::object();
        st["words"] = stats.words;
        st["total_chars"] = stats.total_chars;
        st["non_space_chars"] = stats.non_space_chars;
        st["paragraphs"] = stats.paragraphs;
        st["lines"] = stats.lines;

        Json out = Json::object();
        out["path"] = path;
        out["extension"] = lowercase_ext_utf8(path);
        out["file_bytes"] = static_cast<int64_t>(ec ? 0 : bytes);
        out["total_blocks"] = model.blocks.size();
        out["paragraph_count"] = model.paragraph_count();
        out["table_count"] = model.table_count();
        out["image_count"] = model.image_count();
        out["stats"] = std::move(st);
        out["outline"] = std::move(outline);
        return make_tool_result(out, false);
    }

    if (name == "doc_read") {
        std::string path = args.get_string("path");
        std::string fmt = to_lower_ascii(args.get_string("format", "markdown"));
        int64_t offset = std::max<int64_t>(0, args.get_int("offset", 0));
        int64_t limit = std::max<int64_t>(1, args.get_int("limit", 100));

        DocumentModel model;
        if (!load_file_to_model_utf8(path, model, &err)) {
            is_error = true;
            return make_error_result(err);
        }

        size_t total = model.blocks.size();
        size_t start = std::min(static_cast<size_t>(offset), total);
        size_t end = std::min(start + static_cast<size_t>(limit), total);

        DocumentModel sliced;
        for (size_t i = start; i < end; ++i) {
            sliced.blocks.push_back(model.blocks[i]);
        }

        Json out = Json::object();
        out["path"] = path;
        out["format"] = fmt;
        out["total_blocks"] = total;
        out["offset"] = start;
        out["returned_blocks"] = end - start;

        if (fmt == "blocks_json") {
            Json arr = Json::array();
            for (size_t i = start; i < end; ++i) {
                const auto& b = model.blocks[i];
                if (b.kind == DocBlock::Kind::Paragraph) {
                    arr.push_back(para_to_json(b.paragraph, i));
                } else {
                    arr.push_back(table_to_json(b.table, i));
                }
            }
            out["blocks"] = std::move(arr);
        } else if (fmt == "html") {
            out["content"] = model_to_html_body(sliced);
        } else if (fmt == "text") {
            out["content"] = wide_to_utf8(sliced.plain_text());
        } else {
            out["content"] = model_to_markdown_str(sliced);
        }
        return make_tool_result(out, false);
    }

    if (name == "doc_create") {
        std::string path = args.get_string("path");
        std::string content = args.get_string("content");
        std::string cfmt = to_lower_ascii(args.get_string("content_format", "markdown"));
        std::wstring font_w = utf8_to_wide(args.get_string("font_family", "Microsoft YaHei"));
        float font_pt = static_cast<float>(args.get_double("font_size_pt", 12.0));
        if (font_pt <= 0.0f) font_pt = 12.0f;

        DocumentModel model;
        if (content.empty()) {
            model.blocks.push_back(DocBlock::make_paragraph());
        } else if (cfmt == "html") {
            parse_html_string_to_model(content, model);
        } else if (cfmt == "text") {
            std::wstring w = utf8_to_wide(content);
            size_t s = 0;
            while (s <= w.size()) {
                size_t e = w.find(L'\n', s);
                std::wstring ln = (e == std::wstring::npos) ? w.substr(s) : w.substr(s, e - s);
                if (!ln.empty() && ln.back() == L'\r') ln.pop_back();
                Paragraph p;
                if (!ln.empty()) {
                    TextRun r;
                    r.text = ln;
                    r.font_family = font_w;
                    r.font_size_pt = font_pt;
                    p.runs.push_back(std::move(r));
                }
                model.blocks.push_back(DocBlock::make_paragraph(std::move(p)));
                if (e == std::wstring::npos) break;
                s = e + 1;
            }
        } else {
            parse_markdown_lines_into_model(content, font_w, font_pt, model);
        }

        if (!save_model_to_file_utf8(model, path, nullptr, &err)) {
            is_error = true;
            return make_error_result(err);
        }
        Json out = Json::object();
        out["created"] = true;
        out["path"] = path;
        out["total_blocks"] = model.blocks.size();
        return make_tool_result(out, false);
    }

    if (name == "doc_append_paragraph") {
        std::string path = args.get_string("path");
        std::string text = args.get_string("text");
        DocumentModel model;
        if (fs::exists(u8_path(path))) {
            if (!load_file_to_model_utf8(path, model, &err)) {
                is_error = true;
                return make_error_result(err);
            }
        }

        Paragraph p;
        p.heading_level = std::clamp<int>(static_cast<int>(args.get_int("heading_level", 0)), 0, 3);
        p.align = parse_align_str(args.get_string("align", "left"));
        p.list_type = parse_list_str(args.get_string("list_type", "none"));

        TextRun r;
        r.text = utf8_to_wide(text);
        std::string ff = args.get_string("font_family");
        if (!ff.empty()) r.font_family = utf8_to_wide(ff);
        double fs = args.get_double("font_size_pt", 0.0);
        if (fs > 0.0) {
            r.font_size_pt = static_cast<float>(fs);
        } else if (p.heading_level == 1) {
            r.font_size_pt = 17.0f; r.bold = true;
        } else if (p.heading_level == 2) {
            r.font_size_pt = 13.0f; r.bold = true;
        } else if (p.heading_level == 3) {
            r.font_size_pt = 12.0f; r.bold = true;
        }
        if (args.contains("bold")) r.bold = args.get_bool("bold", r.bold);
        r.italic = args.get_bool("italic", false);
        r.underline = args.get_bool("underline", false);

        std::string col = args.get_string("color");
        Color c{};
        if (!col.empty() && parse_hex_color_str(col, c)) {
            r.has_color = true;
            r.color = c;
        }
        if (!r.text.empty()) p.runs.push_back(std::move(r));

        size_t new_idx = model.blocks.size();
        model.blocks.push_back(DocBlock::make_paragraph(std::move(p)));
        if (!save_model_to_file_utf8(model, path, nullptr, &err)) {
            is_error = true;
            return make_error_result(err);
        }
        Json out = Json::object();
        out["path"] = path;
        out["appended_block_index"] = new_idx;
        out["total_blocks"] = model.blocks.size();
        return make_tool_result(out, false);
    }

    if (name == "doc_append_table") {
        std::string path = args.get_string("path");
        DocumentModel model;
        if (fs::exists(u8_path(path))) {
            if (!load_file_to_model_utf8(path, model, &err)) {
                is_error = true;
                return make_error_result(err);
            }
        }

        const Json* hdrs_j = args.find("headers");
        const Json* rows_j = args.find("rows");
        if (!hdrs_j || !hdrs_j->is_array() || !rows_j || !rows_j->is_array()) {
            is_error = true;
            return make_error_result("headers and rows must be arrays");
        }

        Table tbl;
        tbl.align = parse_align_str(args.get_string("align", "center"));
        Color hdr_bg = make_color(0xEE, 0xF4, 0xF8);
        std::string bg_s = args.get_string("header_bg");
        if (!bg_s.empty()) parse_hex_color_str(bg_s, hdr_bg);

        size_t cols = std::max<size_t>(1, hdrs_j->as_array().size());
        int col_w = std::max(1200, 9000 / static_cast<int>(cols));
        tbl.col_widths_twips.assign(cols, col_w);

        auto build_cell = [&](const std::string& txt, bool is_hdr) {
            TableCell cell;
            cell.width_twips = col_w;
            cell.v_align = 1;
            cell.top.present = cell.bottom.present = cell.left.present = cell.right.present = true;
            cell.top.color = cell.bottom.color = cell.left.color = cell.right.color = make_color(0xD9, 0xE1, 0xF2);
            if (is_hdr) {
                cell.has_bg = true;
                cell.bg_color = hdr_bg;
            }
            Paragraph cp;
            if (!txt.empty()) {
                TextRun cr;
                cr.text = utf8_to_wide(txt);
                cr.font_size_pt = 10.5f;
                cr.bold = is_hdr;
                cp.runs.push_back(std::move(cr));
            }
            cell.paragraphs.push_back(std::move(cp));
            return cell;
        };

        if (!hdrs_j->as_array().empty()) {
            TableRow hrow;
            hrow.is_header = true;
            for (const auto& cell_v : hdrs_j->as_array()) {
                hrow.cells.push_back(build_cell(cell_v.as_string_or(""), true));
            }
            tbl.rows.push_back(std::move(hrow));
        }

        for (const auto& r_v : rows_j->as_array()) {
            if (!r_v.is_array()) continue;
            TableRow row;
            for (size_t ci = 0; ci < cols; ++ci) {
                std::string txt = ci < r_v.as_array().size() ? r_v.as_array()[ci].as_string_or("") : "";
                row.cells.push_back(build_cell(txt, false));
            }
            tbl.rows.push_back(std::move(row));
        }

        size_t new_idx = model.blocks.size();
        model.blocks.push_back(DocBlock::make_table(std::move(tbl)));
        if (!save_model_to_file_utf8(model, path, nullptr, &err)) {
            is_error = true;
            return make_error_result(err);
        }
        Json out = Json::object();
        out["path"] = path;
        out["appended_block_index"] = new_idx;
        out["total_blocks"] = model.blocks.size();
        return make_tool_result(out, false);
    }

    if (name == "doc_replace_text") {
        std::string path = args.get_string("path");
        std::wstring needle = utf8_to_wide(args.get_string("find"));
        std::wstring repl = utf8_to_wide(args.get_string("replace"));
        bool case_sens = args.get_bool("case_sensitive", true);
        bool rep_all = args.get_bool("replace_all", true);

        if (needle.empty()) {
            is_error = true;
            return make_error_result("find parameter cannot be empty");
        }
        DocumentModel model;
        if (!load_file_to_model_utf8(path, model, &err)) {
            is_error = true;
            return make_error_result(err);
        }

        size_t total_repl = 0;
        auto process_para = [&](Paragraph& p) {
            for (auto& r : p.runs) {
                if (r.is_image || r.is_page_break) continue;
                size_t n = replace_in_wstring(r.text, needle, repl, case_sens, rep_all);
                total_repl += n;
                if (!rep_all && total_repl > 0) return;
            }
        };

        for (auto& blk : model.blocks) {
            if (blk.kind == DocBlock::Kind::Paragraph) {
                process_para(blk.paragraph);
            } else {
                for (auto& row : blk.table.rows) {
                    for (auto& cell : row.cells) {
                        for (auto& cp : cell.paragraphs) {
                            process_para(cp);
                            if (!rep_all && total_repl > 0) break;
                        }
                        if (!rep_all && total_repl > 0) break;
                    }
                    if (!rep_all && total_repl > 0) break;
                }
            }
            if (!rep_all && total_repl > 0) break;
        }

        if (total_repl > 0 && !save_model_to_file_utf8(model, path, nullptr, &err)) {
            is_error = true;
            return make_error_result(err);
        }
        Json out = Json::object();
        out["path"] = path;
        out["replacements"] = total_repl;
        return make_tool_result(out, false);
    }

    if (name == "doc_set_style") {
        std::string path = args.get_string("path");
        int64_t block_index = args.get_int("block_index", -1);
        DocumentModel model;
        if (!load_file_to_model_utf8(path, model, &err)) {
            is_error = true;
            return make_error_result(err);
        }
        if (block_index >= 0 && static_cast<size_t>(block_index) >= model.blocks.size()) {
            is_error = true;
            return make_error_result("block_index out of range");
        }

        std::string ff = args.get_string("font_family");
        double fs = args.get_double("font_size_pt", 0.0);
        std::string col = args.get_string("color");
        Color parsed_col{};
        bool has_col = (!col.empty() && parse_hex_color_str(col, parsed_col));
        std::string al = args.get_string("align");

        auto apply_para = [&](Paragraph& p) {
            if (!al.empty()) p.align = parse_align_str(al);
            for (auto& r : p.runs) {
                if (r.is_image || r.is_page_break) continue;
                if (!ff.empty()) r.font_family = utf8_to_wide(ff);
                if (fs > 0.0) r.font_size_pt = static_cast<float>(fs);
                if (const Json* b = args.find("bold"); b && b->is_bool()) r.bold = b->as_bool();
                if (const Json* it = args.find("italic"); it && it->is_bool()) r.italic = it->as_bool();
                if (const Json* ul = args.find("underline"); ul && ul->is_bool()) r.underline = ul->as_bool();
                if (has_col) { r.has_color = true; r.color = parsed_col; }
            }
        };

        auto apply_block = [&](DocBlock& blk) {
            if (blk.kind == DocBlock::Kind::Paragraph) {
                apply_para(blk.paragraph);
            } else {
                for (auto& row : blk.table.rows) {
                    for (auto& cell : row.cells) {
                        for (auto& cp : cell.paragraphs) apply_para(cp);
                    }
                }
            }
        };

        if (block_index < 0) {
            for (auto& blk : model.blocks) apply_block(blk);
        } else {
            apply_block(model.blocks[static_cast<size_t>(block_index)]);
        }

        if (!save_model_to_file_utf8(model, path, nullptr, &err)) {
            is_error = true;
            return make_error_result(err);
        }
        Json out = Json::object();
        out["path"] = path;
        out["updated_block_index"] = block_index;
        return make_tool_result(out, false);
    }

    if (name == "doc_delete_block") {
        std::string path = args.get_string("path");
        int64_t idx = args.get_int("block_index", -1);
        DocumentModel model;
        if (!load_file_to_model_utf8(path, model, &err)) {
            is_error = true;
            return make_error_result(err);
        }
        if (idx < 0 || static_cast<size_t>(idx) >= model.blocks.size()) {
            is_error = true;
            return make_error_result("block_index out of range");
        }
        model.blocks.erase(model.blocks.begin() + idx);
        if (model.blocks.empty()) model.blocks.push_back(DocBlock::make_paragraph());
        if (!save_model_to_file_utf8(model, path, nullptr, &err)) {
            is_error = true;
            return make_error_result(err);
        }
        Json out = Json::object();
        out["path"] = path;
        out["deleted_block_index"] = idx;
        out["total_blocks"] = model.blocks.size();
        return make_tool_result(out, false);
    }

    if (name == "doc_convert") {
        std::string src = args.get_string("src_path");
        std::string dst = args.get_string("dst_path");
        if (!convert_file_utf8(src, dst, &err)) {
            is_error = true;
            return make_error_result(err);
        }
        std::error_code ec;
        uintmax_t sz = fs::file_size(u8_path(dst), ec);
        Json out = Json::object();
        out["src_path"] = src;
        out["dst_path"] = dst;
        out["output_bytes"] = static_cast<int64_t>(ec ? 0 : sz);
        return make_tool_result(out, false);
    }

    if (name == "doc_extract_images") {
        std::string path = args.get_string("path");
        std::string out_dir = args.get_string("output_dir");
        DocumentModel model;
        if (!load_file_to_model_utf8(path, model, &err)) {
            is_error = true;
            return make_error_result(err);
        }
        fs::path dir_p = u8_path(out_dir);
        std::error_code ec;
        fs::create_directories(dir_p, ec);

        Json images = Json::array();
        size_t img_seq = 0;
        auto scan_para = [&](const Paragraph& p, size_t b_idx) {
            for (const auto& r : p.runs) {
                if (!r.is_image || r.image.data.empty()) continue;
                ++img_seq;
                std::string ext = (r.image.format == "jpeg" || r.image.format == "jpg") ? "jpg" : "png";
                std::string fname = "image_" + std::to_string(img_seq) + "." + ext;
                fs::path dst_p = dir_p / fname;
                std::ofstream ofs(dst_p, std::ios::binary | std::ios::trunc);
                if (ofs) {
                    ofs.write(reinterpret_cast<const char*>(r.image.data.data()),
                              static_cast<std::streamsize>(r.image.data.size()));
                    Json ij = Json::object();
                    ij["index"] = img_seq;
                    ij["block_index"] = b_idx;
                    ij["file_name"] = fname;
                    ij["path"] = to_u8_str(dst_p);
                    ij["format"] = r.image.format;
                    ij["bytes"] = r.image.data.size();
                    ij["width_twips"] = r.image.width_twips;
                    ij["height_twips"] = r.image.height_twips;
                    images.push_back(std::move(ij));
                }
            }
        };

        for (size_t i = 0; i < model.blocks.size(); ++i) {
            const auto& blk = model.blocks[i];
            if (blk.kind == DocBlock::Kind::Paragraph) {
                scan_para(blk.paragraph, i);
            } else {
                for (const auto& row : blk.table.rows) {
                    for (const auto& cell : row.cells) {
                        for (const auto& cp : cell.paragraphs) scan_para(cp, i);
                    }
                }
            }
        }

        Json out = Json::object();
        out["source_path"] = path;
        out["output_dir"] = out_dir;
        out["extracted_count"] = images.as_array().size();
        out["images"] = std::move(images);
        return make_tool_result(out, false);
    }

    is_error = true;
    return make_error_result("Unknown tool: " + name);
}

std::optional<Json> McpServer::handle_request(const Json& req) {
    if (!req.is_object()) {
        Json err_resp = Json::object();
        err_resp["jsonrpc"] = "2.0";
        err_resp["id"] = nullptr;
        Json err = Json::object();
        err["code"] = -32600;
        err["message"] = "Invalid Request";
        err_resp["error"] = std::move(err);
        return err_resp;
    }

    const Json* id_ptr = req.find("id");
    std::string method = req.get_string("method");

    // Notifications (no id or notifications/*) do not expect a response
    if (!id_ptr || method.rfind("notifications/", 0) == 0) {
        return std::nullopt;
    }

    Json resp = Json::object();
    resp["jsonrpc"] = "2.0";
    resp["id"] = *id_ptr;

    if (method == "initialize") {
        Json result = Json::object();
        result["protocolVersion"] = "2024-11-05";
        Json caps = Json::object();
        Json tools_cap = Json::object();
        tools_cap["listChanged"] = false;
        caps["tools"] = std::move(tools_cap);
        result["capabilities"] = std::move(caps);

        Json info = Json::object();
        info["name"] = "oaiof-mcp";
        info["version"] = "0.2.0";
        result["serverInfo"] = std::move(info);
        result["instructions"] =
            "oaiof native C++20 Office MCP server. Use doc_inspect and doc_read to inspect documents, "
            "and doc_create / doc_append_paragraph / doc_append_table / doc_replace_text / doc_set_style / "
            "doc_delete_block / doc_convert / doc_extract_images to create, edit, convert, and export documents.";
        resp["result"] = std::move(result);
        return resp;
    }

    if (method == "ping") {
        resp["result"] = Json::object();
        return resp;
    }

    if (method == "tools/list") {
        resp["result"] = list_tools_payload();
        return resp;
    }

    if (method == "tools/call") {
        const Json* params = req.find("params");
        if (!params || !params->is_object()) {
            Json err = Json::object();
            err["code"] = -32602;
            err["message"] = "Invalid params";
            resp["error"] = std::move(err);
            return resp;
        }
        std::string tool_name = params->get_string("name");
        const Json* args_ptr = params->find("arguments");
        Json args = (args_ptr && args_ptr->is_object()) ? *args_ptr : Json::object();
        bool is_err = false;
        resp["result"] = call_tool(tool_name, args, is_err);
        return resp;
    }

    Json err = Json::object();
    err["code"] = -32601;
    err["message"] = "Method not found: " + method;
    resp["error"] = std::move(err);
    return resp;
}

std::optional<std::string> McpServer::handle_request_json(const std::string& raw_json) {
    std::string parse_err;
    auto req = Json::parse(raw_json, &parse_err);
    if (!req) {
        Json resp = Json::object();
        resp["jsonrpc"] = "2.0";
        resp["id"] = nullptr;
        Json err = Json::object();
        err["code"] = -32700;
        err["message"] = "Parse error: " + parse_err;
        resp["error"] = std::move(err);
        return resp.dump();
    }
    auto out = handle_request(*req);
    if (!out) return std::nullopt;
    return out->dump();
}

int run_mcp_stdio_server() {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    McpServer server;
    std::string line;
    while (std::getline(std::cin, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) {
            line.pop_back();
        }
        if (line.empty()) continue;
        auto reply = server.handle_request_json(line);
        if (reply) {
            std::cout << *reply << '\n';
            std::cout.flush();
        }
    }
    return 0;
}

} // namespace oaiof
