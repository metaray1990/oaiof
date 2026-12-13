#include "io/converter.hpp"
#include "io/media.hpp"
#include "io/zip_io.hpp"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>

using namespace oaiof;
namespace fs = std::filesystem;

namespace {
struct Scratch {
    fs::path dir = fs::temp_directory_path() /
        ("oaiof-word-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Scratch() { fs::create_directory(dir); }
    ~Scratch() {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    std::string path(const std::string& name) const {
        auto utf8 = (dir / name).u8string();
        return {utf8.begin(), utf8.end()};
    }
};

#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(std::string(#expr) + " " + err); } while (false)

std::string part(const ZipReader& zip, const std::string& name) {
    std::string data, err;
    CHECK(zip.read_entry(name, data, &err));
    return data;
}

// Add Word features absent from the in-memory model. This makes regressions in
// package preservation visible even when the normal reader cannot see them.
void decorate(const std::string& input, const std::string& output) {
    std::string err;
    ZipReader zip;
    ZipWriter dst;
    CHECK(zip.open_file_utf8(input, &err));
    for (const auto& name : zip.entry_names()) {
        auto xml = part(zip, name);
        if (name == "word/document.xml") {
            xml.insert(xml.find("<w:r>"), R"(<w:hyperlink r:id="external">)");
            xml.insert(xml.find("</w:r>") + 6, "</w:hyperlink>");
            xml.insert(xml.find("<w:pgSz"), R"(<w:headerReference w:type="default" r:id="hdr"/><w:footerReference w:type="default" r:id="ftr"/>)");
        } else if (name == "word/_rels/document.xml.rels") {
            xml.insert(xml.find("</Relationships>"),
                R"(<Relationship Id="external" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/hyperlink" Target="https://example.org/" TargetMode="External"/>)"
                R"(<Relationship Id="hdr" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/header" Target="header1.xml"/>)"
                R"(<Relationship Id="ftr" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/footer" Target="footer1.xml"/>)");
        } else if (name == "[Content_Types].xml") {
            xml.insert(xml.find("</Types>"),
                R"(<Override PartName="/word/header1.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.header+xml"/>)"
                R"(<Override PartName="/word/footer1.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.footer+xml"/>)");
        }
        dst.add_entry(name, xml);
    }
    dst.add_entry("word/header1.xml", R"(<w:hdr xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main"><w:p><w:r><w:t>保留页眉</w:t></w:r></w:p></w:hdr>)");
    dst.add_entry("word/footer1.xml", R"(<w:ftr xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main"><w:p><w:r><w:t>保留页脚</w:t></w:r></w:p></w:ftr>)");
    CHECK(dst.write_file_utf8(output, &err));
}

void media_previews(const Scratch& tmp) {
    std::string err;
    ZipWriter writer;
    const std::string mp4("\0\0\0\x10" "ftypisom\0\0\0\0", 16);
    writer.add_entry("word/media/a.mp4", mp4);
    writer.add_entry("word/media/mislabeled.mp4", std::string("not a movie"));
    writer.add_entry("word/embeddings/broken.bin", std::string("\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1"));
    writer.add_entry("[Content_Types].xml", "<Types></Types>");
    writer.add_entry("word/_rels/document.xml.rels", R"(<Relationships>
        <Relationship Id="clip" Target="media/a.mp4"/>
        <Relationship Id="ignore" TargetMode="External" Target="media/mislabeled.mp4"/>
        </Relationships>)");
    writer.add_entry("word/document.xml", R"(<w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main"
        xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships"
        xmlns:o="urn:schemas-microsoft-com:office:office"><w:body>
        <w:p><w:r><w:t>标题</w:t></w:r></w:p>
        <w:p><w:r><w:object><o:OLEObject r:id="clip"/></w:object></w:r></w:p>
        <w:p><w:r><w:object><o:OLEObject r:id="ignore"/></w:object></w:r></w:p>
        </w:body></w:document>)");
    const auto src = tmp.path("media.docx");
    CHECK(writer.write_file_utf8(src, &err));
    ZipReader zip;
    CHECK(zip.open_file_utf8(src, &err));
    EmbeddedMedia m;
    size_t budget = 1024;
    CHECK(!read_package_media(zip,"word/embeddings/broken.bin",m,budget));
    CHECK(!m.note.empty() && m.data.empty());
    CHECK(!read_package_media(zip,"word/media/mislabeled.mp4",m,budget));
    budget=mp4.size()-1;
    CHECK(!read_package_media(zip,"word/media/a.mp4",m,budget));
    CHECK(m.data.empty() && !m.note.empty());
    DocumentModel model;
    CHECK(load_file_to_model_utf8(src,model,&err));
    CHECK(model.media.size()==1 && model.media.front().mime=="video/mp4");
    auto html = model_to_html_body(model);
    CHECK(html.find("<video controls")!=std::string::npos);
    CHECK(html.find("mislabeled")==std::string::npos);
    DocumentModel edited;
    CHECK(parse_html_string_to_model(html, edited));
    CHECK(edited.plain_text()==model.plain_text());
    CHECK(edited.media.size()==1 && edited.media.front().data==model.media.front().data);
    CHECK(attach_docx_source(src, edited, &err));
    edited.blocks.erase(edited.blocks.begin()+1);
    CHECK(!save_text_document_utf8(edited,tmp.path("missing.docx"),nullptr,&err));
}

void roundtrip(const Scratch& tmp) {
    std::string err;
    DocumentModel model;
    CHECK(parse_markdown_string_to_model("1. 标题\n2. **加粗**\n- 文字\n| 甲 | 乙 |\n| --- | --- |\n| 丙 | 丁 |", model, &err));
    CHECK(model.table_count() == 1 && model.blocks.at(1).paragraph.runs.at(0).bold);
    model.blocks.reserve(model.blocks.size() + 1);
    auto& table = model.blocks.back().table;
    table.col_widths_twips = {2400, 5600};
    table.rows[0].cells[0].bottom.color = make_color(1, 2, 3);
    table.rows[0].cells[0].bottom.size_eighth_pt = 8;
    model.blocks[0].paragraph.space_before_twips = 180;
    model.blocks[0].paragraph.heading_level = 2;
    model.blocks[0].paragraph.runs[0].text = L"测试  链接 \U0001F4C4";
    DocumentModel images;
    CHECK(parse_html_string_to_model(R"(<p><img src="data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+jRZkAAAAASUVORK5CYII="/></p>)", images));
    CHECK(images.image_count() == 1);
    model.blocks.push_back(images.blocks.front());
    const auto src = tmp.path("source.docx");
    const auto dst = tmp.path("saved.docx");
    CHECK(save_text_document_utf8(model, tmp.path("seed.docx"), nullptr, &err));
    decorate(tmp.path("seed.docx"), src);
    DocumentModel loaded;
    CHECK(load_text_document_utf8(src, loaded, &err));
    CHECK(loaded.blocks.at(0).paragraph.list_type == 2);
    CHECK(loaded.blocks.at(2).paragraph.list_type == 1);
    CHECK(loaded.image_count() == 1);

    auto html = model_to_html_body(loaded);
    CHECK(html.find("<ol>") != std::string::npos);
    DocumentModel edited;
    CHECK(parse_html_string_to_model(html, edited));
    CHECK(edited.plain_text() == loaded.plain_text());
    CHECK(edited.blocks[0].paragraph.space_before_twips == 180);
    CHECK(edited.blocks[0].paragraph.heading_level == 2);
    CHECK(edited.blocks[3].table.col_widths_twips == table.col_widths_twips);
    const auto& border = edited.blocks[3].table.rows[0].cells[0].bottom;
    CHECK(border.present && border.color == make_color(1, 2, 3) && border.size_eighth_pt == 8);
    CHECK(attach_docx_source(src, edited, &err));
    CHECK(save_text_document_utf8(edited, dst, nullptr, &err));
    ZipReader before, after;
    CHECK(before.open_file_utf8(src, &err));
    CHECK(after.open_file_utf8(dst, &err));
    for (const auto& name : before.entry_names()) CHECK(part(before, name) == part(after, name));

    auto& first = edited.blocks[0].paragraph;
    first.align = 2;
    first.runs[0].bold = true;
    first.runs[0].text = L"链接 & 说明";
    edited.blocks[3].table.rows[1].cells[0].paragraphs[0].runs[0].text = L"新单元格";
    edited.blocks.erase(edited.blocks.begin() + 2);
    Paragraph last;
    last.runs.emplace_back().text = L"最后一段";
    edited.blocks.push_back(DocBlock::make_paragraph(last));
    CHECK(save_text_document_utf8(edited, dst, nullptr, &err));
    CHECK(after.open_file_utf8(dst, &err));
    for (const auto& name : before.entry_names()) {
        if (name != "word/document.xml") CHECK(part(before, name) == part(after, name));
    }
    auto xml = part(after, "word/document.xml");
    CHECK(xml.find("<w:hyperlink") != std::string::npos && xml.find("<w:headerReference") != std::string::npos);
    CHECK(xml.find("<w:footerReference") != std::string::npos);
    CHECK(load_text_document_utf8(dst, loaded, &err));
    CHECK(loaded.plain_text() == edited.plain_text());
    CHECK(loaded.blocks[0].paragraph.runs[0].bold && loaded.blocks[0].paragraph.align == 2);
    CHECK(loaded.image_count() == 1);
    CHECK(loaded.blocks.at(2).table.col_widths_twips == table.col_widths_twips);

    edited.blocks[0].paragraph.runs.emplace_back().text = L"无法对应的链接分段";
    CHECK(!save_text_document_utf8(edited, dst, nullptr, &err));
    CHECK(after.open_file_utf8(dst, &err) && part(after, "word/document.xml") == xml);

    const auto rtf = tmp.path("document.rtf");
    CHECK(save_text_document_utf8(model, rtf, nullptr, &err));
    DocumentModel rich;
    CHECK(load_text_document_utf8(rtf, rich, &err));
    CHECK(rich.image_count() == 1 && rich.table_count() == 1);
    CHECK(rich.plain_text() == model.plain_text());
    CHECK(rich.blocks[3].table.rows[0].is_header);
    CHECK(rich.blocks.at(0).paragraph.list_type == 2);
    CHECK(rich.blocks.at(3).table.col_widths_twips == table.col_widths_twips);
    CHECK(rich.blocks.at(3).table.rows[1].cells[0].paragraphs[0].runs[0].text == L"丙");
    CHECK(rich.blocks.back().paragraph.runs[0].image.data == images.blocks.front().paragraph.runs[0].image.data);
}
} // namespace

int main() {
    try {
        roundtrip(Scratch{});
        media_previews(Scratch{});
        std::cout << "Word round-trip tests passed\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "Word round-trip failure: " << ex.what() << "\n";
        return 1;
    }
}
