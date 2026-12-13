#include <cassert>
#include <cstdlib>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "core/document_model.hpp"
#include "io/converter.hpp"
#include "io/zip_io.hpp"
#include "mcp/json_lite.hpp"
#include "mcp/mcp_server.hpp"
#include "oaiof_c_api.h"

#ifdef _WIN32
#include <windows.h>
#include <ole2.h>
#include "ui/main_window.hpp"
#include "ui/richedit_bridge.hpp"
#endif

namespace fs = std::filesystem;

namespace {

#define CHECK(cond)                                                                           \
    do {                                                                                      \
        if (!(cond)) {                                                                        \
            std::cerr << "CHECK FAILED at " << __FILE__ << ":" << __LINE__ << ": " #cond "\n"; \
            return false;                                                                     \
        }                                                                                     \
    } while (0)

std::vector<uint8_t> read_raw(const fs::path& p) {
    std::ifstream ifs(p, std::ios::binary | std::ios::ate);
    if (!ifs) return {};
    auto sz = ifs.tellg();
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    if (sz > 0) {
        ifs.seekg(0, std::ios::beg);
        ifs.read(reinterpret_cast<char*>(buf.data()), sz);
    }
    return buf;
}

std::string path_to_utf8(const fs::path& p) {
    auto u8 = p.u8string();
    return std::string(u8.begin(), u8.end());
}

const std::vector<uint8_t> kTinyPng = {
    0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4,
    0x89, 0x00, 0x00, 0x00, 0x0A, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0x00, 0x01, 0x00, 0x00,
    0x05, 0x00, 0x01, 0x0D, 0x0A, 0x2D, 0xB4, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE,
    0x42, 0x60, 0x82
};

bool test_stats() {
    auto s = oaiof::compute_stats_from_text(L"Hello world!\n你好，世界。");
    CHECK(s.words == 6);
    CHECK(s.paragraphs == 2);
    CHECK(s.lines == 2);
    CHECK(s.non_space_chars == 17);
    return true;
}

bool test_zip_store_and_inflate(const fs::path& dir) {
    fs::path zip_path = dir / "store.zip";
    oaiof::ZipWriter zw;
    zw.add_entry("hello.txt", "Open AI Office C++20");
    zw.add_entry("nested/cn.txt", oaiof::wide_to_utf8(L"中文路径与内容测试"));
    std::string err;
    CHECK(zw.write_file_utf8(path_to_utf8(zip_path), &err));

    oaiof::ZipReader zr;
    CHECK(zr.open_file_utf8(path_to_utf8(zip_path), &err));
    std::string out1, out2;
    CHECK(zr.read_entry("hello.txt", out1, &err));
    CHECK(out1 == "Open AI Office C++20");
    CHECK(zr.read_entry("nested/cn.txt", out2, &err));
    CHECK(oaiof::utf8_to_wide(out2) == L"中文路径与内容测试");

    std::vector<uint8_t> raw_stored = {0x01, 0x05, 0x00, 0xFA, 0xFF, 'A', 'B', 'C', 'D', 'E'};
    std::vector<uint8_t> inf1;
    CHECK(oaiof::inflate_raw(raw_stored.data(), raw_stored.size(), inf1, &err));
    CHECK(std::string(inf1.begin(), inf1.end()) == "ABCDE");

    std::vector<uint8_t> fixed_hello = {0xF3, 0x48, 0xCD, 0xC9, 0xC9, 0x07, 0x00};
    std::vector<uint8_t> inf2;
    CHECK(oaiof::inflate_raw(fixed_hello.data(), fixed_hello.size(), inf2, &err));
    CHECK(std::string(inf2.begin(), inf2.end()) == "Hello");

    std::vector<uint8_t> dyn_payload = {
        0xDD, 0xD1, 0x8B, 0x11, 0x84, 0x20, 0x0C, 0x45, 0xD1, 0xDA, 0x00, 0x05, 0x14, 0x50, 0x40, 0x3E,
        0x4A, 0xFF, 0x85, 0x6C, 0xF2, 0x26, 0x55, 0xEC, 0x2D, 0xE0, 0x4C, 0xDE, 0x44, 0x69, 0x6D, 0x8C,
        0xD9, 0xA8, 0x9D, 0xB3, 0xCE, 0x79, 0xEF, 0x0F, 0xEA, 0xE4, 0x42, 0x8C, 0x29, 0xA5, 0x8B, 0xBA,
        0xB9, 0x5C, 0x4A, 0xAD, 0xF5, 0xA1, 0x1A, 0xD7, 0xC7, 0x98, 0x73, 0xBE, 0xD4, 0xC7, 0x2D, 0xA5,
        0x34, 0x34, 0x70, 0xDB, 0x6E, 0x09, 0x63, 0x0D, 0xDC, 0x71, 0x06, 0xC2, 0x58, 0x03, 0x77, 0xDD,
        0x99, 0x30, 0xD6, 0xC0, 0x3D, 0xAD, 0x13, 0xC6, 0x1A, 0xB8, 0xF7, 0x5B, 0x84, 0xB1, 0x06, 0xCE,
        0xD0, 0x6D, 0x16, 0x1A, 0x38, 0x4F, 0xB7, 0x05, 0x68, 0xE0, 0x12, 0xDD, 0x96, 0xA1, 0x81, 0xAB,
        0x74, 0x5B, 0x87, 0x06, 0x6E, 0xD2, 0x6D, 0x0B, 0x1A, 0x38, 0x6D, 0x30, 0xD4, 0x0A, 0xE7, 0x3C,
        0x86, 0x06, 0xE1, 0x62, 0xC2, 0xD0, 0x2C, 0x5C, 0xA9, 0x18, 0xDA, 0x85, 0x1B, 0x13, 0x43, 0x97,
        0x70, 0x4A, 0x63, 0xE8, 0x2E, 0x9C, 0x75, 0x18, 0x7A, 0x0A, 0x17, 0x22, 0x86, 0xDE, 0xC2, 0xE5,
        0x82, 0xA1, 0x4D, 0xB8, 0x3E, 0x30, 0xF4, 0x13, 0x6E, 0xA9, 0xBF, 0xFB, 0xC2, 0x0F
    };
    std::vector<uint8_t> inf3;
    CHECK(oaiof::inflate_raw(dyn_payload.data(), dyn_payload.size(), inf3, &err));
    std::string expected;
    for (int i = 0; i < 200; ++i) expected.append(static_cast<size_t>((i % 5) + 1), static_cast<char>((i % 26) + 'A'));
    CHECK(std::string(inf3.begin(), inf3.end()) == expected);

    return true;
}

bool test_docx_style_roundtrip(const fs::path& dir) {
    oaiof::DocumentModel model;
    oaiof::Paragraph p;
    p.heading_level = 2;
    p.align = 1;

    oaiof::TextRun r;
    r.text = L"测试样式标题";
    r.font_family = L"SimSun";
    r.font_size_pt = 16.0f;
    r.bold = true;
    r.italic = true;
    r.underline = true;
    r.strike = true;
    r.has_color = true;
    r.color = oaiof::make_color(0xCC, 0x33, 0x00);
    p.runs.push_back(r);
    model.blocks.push_back(oaiof::DocBlock::make_paragraph(p));

    fs::path docx_path = dir / "styled.docx";
    std::string err;
    CHECK(oaiof::save_model_to_file_utf8(model, path_to_utf8(docx_path), nullptr, &err));
    CHECK(fs::exists(docx_path));

    oaiof::DocumentModel loaded;
    CHECK(oaiof::load_file_to_model_utf8(path_to_utf8(docx_path), loaded, &err));
    CHECK(loaded.blocks.size() == 1);
    CHECK(loaded.blocks[0].kind == oaiof::DocBlock::Kind::Paragraph);
    const auto& lp = loaded.blocks[0].paragraph;
    CHECK(lp.align == 1);
    CHECK(lp.heading_level == 2);
    CHECK(lp.runs.size() == 1);

    const auto& rr = lp.runs[0];
    CHECK(rr.text == L"测试样式标题");
    CHECK(rr.font_family == L"SimSun");
    CHECK(std::abs(rr.font_size_pt - 16.0f) < 0.1f);
    CHECK(rr.bold == true);
    CHECK(rr.italic == true);
    CHECK(rr.underline == true);
    CHECK(rr.strike == true);
    CHECK(rr.has_color == true);
    CHECK(rr.color == oaiof::make_color(0xCC, 0x33, 0x00));
    return true;
}

bool test_c_api_and_html_image_table_roundtrip(const fs::path& dir) {
    oaiof::DocumentModel model;

    oaiof::Paragraph img_p;
    img_p.align = 1;
    oaiof::TextRun img_run;
    img_run.is_image = true;
    img_run.image.data = kTinyPng;
    img_run.image.format = "png";
    img_run.image.width_twips = 1440;
    img_run.image.height_twips = 1440;
    img_p.runs.push_back(img_run);
    model.blocks.push_back(oaiof::DocBlock::make_paragraph(img_p));

    oaiof::Table tbl;
    tbl.align = 1;
    tbl.col_widths_twips = {2400, 5600};
    oaiof::TableRow row;
    oaiof::TableCell c1;
    c1.width_twips = 2400;
    c1.has_bg = true;
    c1.bg_color = oaiof::make_color(0xEE, 0xF4, 0xF8);
    c1.bottom.present = true;
    c1.bottom.color = oaiof::make_color(0xD9, 0xE1, 0xF2);
    oaiof::Paragraph c1p;
    oaiof::TextRun c1r;
    c1r.text = L"文档版本";
    c1r.bold = true;
    c1p.runs.push_back(c1r);
    c1.paragraphs.push_back(c1p);

    oaiof::TableCell c2;
    c2.width_twips = 5600;
    c2.bottom.present = true;
    c2.bottom.color = oaiof::make_color(0xD9, 0xE1, 0xF2);
    oaiof::Paragraph c2p;
    oaiof::TextRun c2r;
    c2r.text = L"V1.1";
    c2p.runs.push_back(c2r);
    c2.paragraphs.push_back(c2p);

    row.cells.push_back(c1);
    row.cells.push_back(c2);
    tbl.rows.push_back(row);
    model.blocks.push_back(oaiof::DocBlock::make_table(tbl));

    fs::path p1 = dir / "capi_in.docx";
    std::string err;
    CHECK(oaiof::save_model_to_file_utf8(model, path_to_utf8(p1), nullptr, &err));

    // Load via C ABI to HTML (as WebView hosts do)
    char* html = nullptr;
    char* cerr = nullptr;
    CHECK(oaiof_load_file_to_html(path_to_utf8(p1).c_str(), &html, &cerr) == 0);
    CHECK(html != nullptr);
    std::string html_str(html);
    CHECK(html_str.find("<table") != std::string::npos);
    CHECK(html_str.find("data:image/png;base64,") != std::string::npos);

    // Save HTML back to another DOCX via C ABI
    fs::path p2 = dir / "capi_out.docx";
    CHECK(oaiof_save_html_to_file(html, path_to_utf8(p2).c_str(), &cerr) == 0);
    oaiof_free_string(html);
    oaiof_free_string(cerr);

    oaiof::DocumentModel reloaded;
    CHECK(oaiof::load_file_to_model_utf8(path_to_utf8(p2), reloaded, &err));
    CHECK(reloaded.table_count() == 1);
    CHECK(reloaded.image_count() == 1);
    CHECK(reloaded.blocks[0].paragraph.runs[0].image.data == kTinyPng);
    CHECK(reloaded.blocks[1].table.rows[0].cells[0].paragraphs[0].runs[0].text == L"文档版本");
    CHECK(reloaded.blocks[1].table.rows[0].cells[1].paragraphs[0].runs[0].text == L"V1.1");

    char* stats_json = oaiof_compute_stats_json("Hello 世界");
    CHECK(stats_json != nullptr);
    CHECK(std::string(stats_json).find("\"words\":3") != std::string::npos);
    oaiof_free_string(stats_json);
    return true;
}

bool test_chain_conversions(const fs::path& dir) {
    oaiof::DocumentModel start;
    {
        oaiof::Paragraph h;
        h.heading_level = 1;
        oaiof::TextRun hr;
        hr.text = L"项目汇报";
        hr.font_size_pt = 22.0f;
        hr.bold = true;
        h.runs.push_back(hr);
        start.blocks.push_back(oaiof::DocBlock::make_paragraph(h));

        oaiof::Paragraph body;
        oaiof::TextRun br;
        br.text = L"支持多格式无依赖极速转换。";
        body.runs.push_back(br);
        start.blocks.push_back(oaiof::DocBlock::make_paragraph(body));
    }

    std::string err;
    std::string f_docx = path_to_utf8(dir / "c1.docx");
    std::string f_html = path_to_utf8(dir / "c2.html");
    std::string f_md   = path_to_utf8(dir / "c3.md");
    std::string f_rtf  = path_to_utf8(dir / "c4.rtf");
    std::string f_txt  = path_to_utf8(dir / "c5.txt");
    std::string f_end  = path_to_utf8(dir / "c6.docx");

    CHECK(oaiof::save_model_to_file_utf8(start, f_docx, nullptr, &err));
    CHECK(oaiof::convert_file_utf8(f_docx, f_html, &err));
    CHECK(oaiof::convert_file_utf8(f_html, f_md, &err));
    CHECK(oaiof::convert_file_utf8(f_md, f_rtf, &err));
    CHECK(oaiof::convert_file_utf8(f_rtf, f_txt, &err));
    CHECK(oaiof::convert_file_utf8(f_txt, f_end, &err));

    oaiof::DocumentModel final_model;
    CHECK(oaiof::load_file_to_model_utf8(f_end, final_model, &err));
    std::wstring plain = final_model.plain_text();
    CHECK(plain.find(L"项目汇报") != std::wstring::npos);
    CHECK(plain.find(L"支持多格式无依赖极速转换") != std::wstring::npos);
    return true;
}

bool test_pdf_export_and_import(const fs::path& dir) {
    fs::path md_path = dir / "report.md";
    fs::path pdf_path = dir / "report.pdf";
    std::string md_u8 = oaiof::wide_to_utf8(L"# Open AI Office\n\n这是跨平台 C++20 版 **oaiof** 导出的 PDF 文档。\n");
    {
        std::ofstream ofs(md_path, std::ios::binary);
        CHECK(static_cast<bool>(ofs));
        ofs.write(md_u8.data(), static_cast<std::streamsize>(md_u8.size()));
    }

    std::string err;
    CHECK(oaiof::convert_file_utf8(path_to_utf8(md_path), path_to_utf8(pdf_path), &err));
    CHECK(fs::exists(pdf_path));
    auto pdf_bytes = read_raw(pdf_path);
    CHECK(pdf_bytes.size() > 200);
    std::string hdr(pdf_bytes.begin(), pdf_bytes.begin() + 5);
    CHECK(hdr == "%PDF-");

    oaiof::DocumentModel dummy;
#ifdef OAIOF_HAS_PDFIUM
    CHECK(oaiof::load_file_to_model_utf8(path_to_utf8(pdf_path), dummy, &err));
    CHECK(dummy.plain_text().find(L"这是跨平台") != std::wstring::npos);
#else
    CHECK(!oaiof::load_file_to_model_utf8(path_to_utf8(pdf_path), dummy, &err));
    CHECK(err.find("PDFium") != std::string::npos);
#endif
    return true;
}

bool test_mcp_protocol_and_tools(const fs::path& dir) {
    oaiof::McpServer srv;

    auto init_rep = srv.handle_request_json(
        R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2024-11-05","capabilities":{},"clientInfo":{"name":"test","version":"1.0"}}})");
    CHECK(init_rep.has_value());
    auto init_j = oaiof::Json::parse(*init_rep);
    CHECK(init_j.has_value());
    CHECK(init_j->find("result") != nullptr);
    CHECK(init_j->find("result")->get_string("protocolVersion") == "2024-11-05");
    CHECK(init_j->find("result")->find("serverInfo")->get_string("name") == "oaiof-mcp");

    auto notif = srv.handle_request_json(R"({"jsonrpc":"2.0","method":"notifications/initialized"})");
    CHECK(!notif.has_value());

    auto ping_rep = srv.handle_request_json(R"({"jsonrpc":"2.0","id":2,"method":"ping"})");
    CHECK(ping_rep.has_value());

    auto list_rep = srv.handle_request_json(R"({"jsonrpc":"2.0","id":3,"method":"tools/list"})");
    CHECK(list_rep.has_value());
    auto list_j = oaiof::Json::parse(*list_rep);
    CHECK(list_j.has_value());
    const auto* tools_arr = list_j->find("result")->find("tools");
    CHECK(tools_arr && tools_arr->is_array() && tools_arr->as_array().size() == 10);

    auto call_mcp_tool_fn = [&](int id, const std::string& name, const oaiof::Json& args) -> oaiof::Json {
        oaiof::Json req = oaiof::Json::object();
        req["jsonrpc"] = "2.0";
        req["id"] = id;
        req["method"] = "tools/call";
        oaiof::Json p = oaiof::Json::object();
        p["name"] = name;
        p["arguments"] = args;
        req["params"] = std::move(p);
        auto rep = srv.handle_request(req);
        if (!rep) return oaiof::Json{};
        const auto* res = rep->find("result");
        if (!res || res->get_bool("isError", true)) return oaiof::Json{};
        const auto* content = res->find("content");
        if (!content || !content->is_array() || content->as_array().empty()) return oaiof::Json{};
        auto parsed = oaiof::Json::parse(content->as_array()[0].get_string("text"));
        return parsed.value_or(oaiof::Json{});
    };

    std::string doc_path = path_to_utf8(dir / "mcp_demo.docx");

    {
        oaiof::Json a = oaiof::Json::object();
        a["path"] = doc_path;
        a["content"] = "# AI Office 报告\n\n初始段落内容。";
        auto out = call_mcp_tool_fn(10, "doc_create", a);
        CHECK(out.get_bool("created", false) == true);
    }
    {
        oaiof::Json a = oaiof::Json::object();
        a["path"] = doc_path;
        a["text"] = "第二章：MCP 工具调用";
        a["heading_level"] = 2;
        a["color"] = "#17365D";
        a["align"] = "center";
        auto out = call_mcp_tool_fn(11, "doc_append_paragraph", a);
        CHECK(out.get_int("appended_block_index", -1) >= 2);
    }
    {
        oaiof::Json a = oaiof::Json::object();
        a["path"] = doc_path;
        oaiof::Json hdrs = oaiof::Json::array();
        hdrs.push_back("模块");
        hdrs.push_back("状态");
        a["headers"] = std::move(hdrs);
        oaiof::Json rows = oaiof::Json::array();
        oaiof::Json r1 = oaiof::Json::array();
        r1.push_back("JSON-RPC");
        r1.push_back("PASS");
        rows.push_back(std::move(r1));
        a["rows"] = std::move(rows);
        auto out = call_mcp_tool_fn(12, "doc_append_table", a);
        CHECK(out.get_int("appended_block_index", -1) >= 3);
    }
    {
        oaiof::Json a = oaiof::Json::object();
        a["path"] = doc_path;
        a["find"] = "初始段落内容";
        a["replace"] = "已通过 MCP 更新的段落内容";
        auto out = call_mcp_tool_fn(13, "doc_replace_text", a);
        CHECK(out.get_int("replacements", 0) == 1);
    }
    {
        oaiof::Json a = oaiof::Json::object();
        a["path"] = doc_path;
        a["block_index"] = 0;
        a["font_family"] = "SimSun";
        a["font_size_pt"] = 20;
        auto out = call_mcp_tool_fn(14, "doc_set_style", a);
        CHECK(out.get_int("updated_block_index", -99) == 0);
    }
    {
        oaiof::Json a = oaiof::Json::object();
        a["path"] = doc_path;
        auto out = call_mcp_tool_fn(15, "doc_inspect", a);
        CHECK(out.get_int("table_count", 0) == 1);
        CHECK(out.find("outline") && out.find("outline")->as_array().size() >= 2);
    }
    {
        oaiof::Json a = oaiof::Json::object();
        a["path"] = doc_path;
        a["format"] = "blocks_json";
        auto out = call_mcp_tool_fn(16, "doc_read", a);
        CHECK(out.get_int("returned_blocks", 0) >= 4);
    }
    {
        oaiof::Json a = oaiof::Json::object();
        a["src_path"] = doc_path;
        a["dst_path"] = path_to_utf8(dir / "mcp_demo.pdf");
        auto out = call_mcp_tool_fn(17, "doc_convert", a);
        CHECK(out.get_int("output_bytes", 0) > 200);
    }
    {
        oaiof::Json a = oaiof::Json::object();
        a["path"] = doc_path;
        a["block_index"] = 1;
        auto out = call_mcp_tool_fn(18, "doc_delete_block", a);
        CHECK(out.get_int("deleted_block_index", -1) == 1);
    }

    {
        oaiof::DocumentModel images;
        oaiof::Paragraph p;
        oaiof::TextRun r;
        r.is_image = true;
        r.image.data = kTinyPng;
        r.image.width_twips = r.image.height_twips = 300;
        p.runs = {r,r};
        images.blocks.push_back(oaiof::DocBlock::make_paragraph(std::move(p)));
        std::string image_path = path_to_utf8(dir / "pictures.docx"), err;
        CHECK(oaiof::save_model_to_file_utf8(images, image_path, nullptr, &err));
        oaiof::Json a = oaiof::Json::object();
        a["path"] = image_path;
        a["output_dir"] = path_to_utf8(dir / "extracted_imgs");
        auto out = call_mcp_tool_fn(19, "doc_extract_images", a);
        CHECK(out.get_int("extracted_count", 0) == 2);
        CHECK(read_raw(dir / "extracted_imgs" / "image_1.png") == kTinyPng);
        CHECK(read_raw(dir / "extracted_imgs" / "image_2.png") == kTinyPng);
    }

    return true;
}

#ifdef _WIN32
bool test_hidden_gui_editing_and_saving(const fs::path& dir) {
    oaiof::MainWindow win;
    CHECK(win.create(SW_HIDE));
    CHECK(win.tab_count() == 1);
    HWND ed = win.current_editor();
    CHECK(ed != nullptr);

    SetWindowTextW(ed, L"Open AI Office 原生界面测试");
    SendMessageW(ed, EM_SETSEL, 0, -1);
    win.set_font_family(L"Consolas");
    win.set_font_size(15.0f);
    win.toggle_bold();
    win.set_text_color(RGB(0x1D, 0x4E, 0xD8));
    win.set_alignment(2);

    fs::path saved_docx = dir / L"gui_saved.docx";
    CHECK(win.save_tab_to(0, saved_docx.wstring()));
    CHECK(fs::exists(saved_docx));

    const auto* st = win.current_tab();
    CHECK(st != nullptr);
    CHECK(st->modified == false);

    oaiof::DocumentModel check_model;
    std::string err;
    CHECK(oaiof::load_file_to_model(saved_docx.wstring(), check_model, &err));
    CHECK(check_model.blocks.size() >= 1);
    CHECK(check_model.blocks[0].paragraph.align == 2);
    CHECK(check_model.plain_text().find(L"Open AI Office 原生界面测试") != std::wstring::npos);
    CHECK(check_model.blocks[0].paragraph.runs[0].font_family == L"Consolas");
    CHECK(std::abs(check_model.blocks[0].paragraph.runs[0].font_size_pt - 15.0f) < 0.1f);
    CHECK(check_model.blocks[0].paragraph.runs[0].bold == true);

    int t2 = win.new_tab();
    CHECK(t2 == 1);
    CHECK(win.tab_count() == 2);
    CHECK(win.open_path(saved_docx.wstring()));
    CHECK(win.current_tab_index() == 0);

    // A second save must preserve the original package and back up the
    // previous version. EM_REPLACESEL delivers a real RichEdit change event.
    auto initial_docx = read_raw(saved_docx);
    SendMessageW(ed, EM_SETSEL, 0, 4);
    SendMessageW(ed, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L"Edited"));
    CHECK(win.current_tab()->modified);
    CHECK(win.save_current());
    CHECK(!win.current_tab()->modified);
    CHECK(read_raw(saved_docx.wstring() + L".oaiof.bak") == initial_docx);
    CHECK(oaiof::load_file_to_model(saved_docx.wstring(), check_model, &err));
    CHECK(check_model.plain_text().find(L"Edited AI Office") != std::wstring::npos);

    const fs::path rtf_path = dir / L"gui_saved.rtf";
    CHECK(win.save_tab_to(0, rtf_path.wstring()));
    const auto first_rtf = read_raw(rtf_path);
    CHECK(!first_rtf.empty());
    SendMessageW(ed, EM_SETSEL, 0, 6);
    SendMessageW(ed, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L"Atomic"));
    CHECK(win.save_current());
    CHECK(read_raw(rtf_path.wstring() + L".oaiof.bak") == first_rtf);
    CHECK(read_raw(rtf_path) != first_rtf && !win.current_tab()->modified);

    for (const auto* ext : {L".xlsx", L".pptx", L".pdf", L".odt", L".docm"}) {
        const auto path = (dir / (std::wstring(L"preview") + ext)).wstring();
        oaiof::ActiveDocumentInfo imported{ed, L"preview", path, nullptr, true};
        CHECK(!oaiof::save_classic_document(imported, path, err));
        CHECK(!fs::exists(path));
    }

    win.close_tab(1, false);
    win.close_tab(0, false);
    return true;
}

bool test_real_spec_docx_parsing_and_layout(const fs::path& dir) {
    const std::wstring real_doc = _wgetenv(L"OAIOF_SPEC_DOCX");
    CHECK(fs::exists(real_doc));

    oaiof::DocumentModel model;
    std::string err;
    CHECK(oaiof::load_file_to_model(real_doc, model, &err));

    CHECK(model.table_count() == 8);
    CHECK(model.image_count() == 2);

    const auto& cover_p = model.blocks[0].paragraph;
    CHECK(cover_p.align == 1);
    CHECK(cover_p.runs[0].has_color && cover_p.runs[0].color == oaiof::make_color(0x17, 0x36, 0x5D));
    CHECK(std::abs(cover_p.runs[0].font_size_pt - 27.0f) < 0.1f);

    bool found_h1 = false;
    for (const auto& blk : model.blocks) {
        if (blk.kind == oaiof::DocBlock::Kind::Paragraph && blk.paragraph.heading_level == 1) {
            for (const auto& r : blk.paragraph.runs) {
                if (r.text.find(L"产品概述") != std::wstring::npos) {
                    CHECK(r.bold == true);
                    CHECK(r.has_color && r.color == oaiof::make_color(0x17, 0x36, 0x5D));
                    CHECK(std::abs(r.font_size_pt - 17.0f) < 0.1f);
                    found_h1 = true;
                }
            }
        }
    }
    CHECK(found_h1);

    std::string rtf = oaiof::model_to_rtf(model);
    CHECK(rtf.find("\\trowd") != std::string::npos);
    CHECK(rtf.find("\\clcbpat") != std::string::npos);
    CHECK(rtf.find("\\pngblip") != std::string::npos);

    oaiof::MainWindow win;
    CHECK(win.create(SW_HIDE));
    CHECK(win.open_path(real_doc));

    fs::path out_html = dir / L"spec_out.html";
    fs::path out_pdf = dir / L"spec_out.pdf";
    CHECK(win.save_tab_to(0, out_html.wstring()));
    auto html_bytes = read_raw(out_html);
    std::string html_str(html_bytes.begin(), html_bytes.end());
    CHECK(html_str.find("<table") != std::string::npos);
    CHECK(html_str.find("data:image/png;base64,") != std::string::npos);

    CHECK(win.save_tab_to(0, out_pdf.wstring()));
    auto pdf_bytes = read_raw(out_pdf);
    CHECK(pdf_bytes.size() > 5000);
    CHECK(std::string(pdf_bytes.begin(), pdf_bytes.begin() + 5) == "%PDF-");

    win.close_tab(0, false);
    return true;
}
#endif

} // namespace

int main() {
#ifdef _WIN32
    OleInitialize(nullptr);
    oaiof::ensure_richedit_loaded();
#endif

    fs::path temp_dir = fs::temp_directory_path() /
        ("oaiof-tests-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    if (!fs::create_directory(temp_dir, ec)) return 2;

    struct Case {
        const char* name;
        bool (*fn)(const fs::path&);
    };
    auto run_stats = [](const fs::path&) { return test_stats(); };

    Case cases[] = {
        {"test_stats", run_stats},
        {"test_zip_store_and_inflate", test_zip_store_and_inflate},
        {"test_docx_style_roundtrip", test_docx_style_roundtrip},
        {"test_c_api_and_html_image_table_roundtrip", test_c_api_and_html_image_table_roundtrip},
        {"test_chain_conversions", test_chain_conversions},
        {"test_pdf_export_and_import", test_pdf_export_and_import},
        {"test_mcp_protocol_and_tools", test_mcp_protocol_and_tools},
#ifdef _WIN32
        {"test_hidden_gui_editing_and_saving", test_hidden_gui_editing_and_saving},
        {"test_real_spec_docx_parsing_and_layout", test_real_spec_docx_parsing_and_layout},
#endif
    };

    int passed = 0;
    int total = static_cast<int>(std::size(cases));
    for (const auto& c : cases) {
#ifdef _WIN32
        if (c.fn == test_real_spec_docx_parsing_and_layout && !_wgetenv(L"OAIOF_SPEC_DOCX")) {
            std::cout << "[SKIP] optional real_spec_docx (OAIOF_SPEC_DOCX unset)\n";
            --total;
            continue;
        }
#endif
        bool ok = c.fn(temp_dir);
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << c.name << "\n";
        if (ok) ++passed;
    }

    fs::remove_all(temp_dir, ec);
    std::cout << passed << " / " << total << " tests passed.\n";

#ifdef _WIN32
    OleUninitialize();
#endif
    return (passed == total) ? 0 : 1;
}
