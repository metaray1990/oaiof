#include "io/office_formats.hpp"
#include "io/zip_io.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;

namespace {

using std::string;

#define CHECK(condition) do { if (!(condition)) throw std::runtime_error( \
    string(__FILE__) + ":" + std::to_string(__LINE__) + " " #condition); } while (0)

string path8(const fs::path& path) {
    auto bytes = path.u8string();
    return {bytes.begin(), bytes.end()};
}

string load(const string& path) {
    string html, error;
    if (!oaiof::office_to_html(path, html, &error)) throw std::runtime_error(error);
    return html;
}

void save(const string& html, const string& dest, const string& src = {}) {
    string error;
    if (!oaiof::office_from_html(html, src, dest, &error)) throw std::runtime_error(error);
}

string part(const string& file, const string& name) {
    oaiof::ZipReader zip;
    string bytes;
    CHECK(zip.open_file_utf8(file));
    CHECK(zip.read_entry(name, bytes));
    return bytes;
}

void change(string& html, const string& before, const string& after) {
    const auto pos = html.find(before);
    CHECK(pos != string::npos);
    html.replace(pos, before.size(), after);
}

void test_book(const fs::path& dir) {
    const string file = path8(dir / "book.xlsx"), edited = path8(dir / "edited.xlsx");
    save(R"(<section data-oaiof-sheet="订单"><table><tbody><tr>
<th style="background-color:#EFEFEF">数量</th><td>001</td><td>3.5</td><td>=C1*2</td></tr></tbody></table></section>
<section data-oaiof-sheet="Notes &amp; Data"><table><tr><td>甲 &lt; 乙</td></tr></table></section>)", file);
    auto html = load(file);
    CHECK(html.find("Notes &amp; Data") != string::npos);
    CHECK(html.find("甲 &lt; 乙") != string::npos);
    CHECK(html.find(R"(data-oaiof-formula="C1*2")") != string::npos);
    CHECK(html.find("font-weight:bold;background-color:#EFEFEF;") != string::npos);
    CHECK(part(file, "xl/worksheets/sheet1.xml").find("<v>3.5</v>") != string::npos);
    CHECK(part(file, "xl/worksheets/sheet1.xml").find(">001</t>") != string::npos);
    change(html, "3.5", "4.25");
    html += R"(<section data-oaiof-sheet="More"><table><tr><td>=SUM(1,2)</td></tr></table></section>)";
    save(html, edited, file);
    CHECK(load(edited).find(">4.25<") != string::npos);
    CHECK(load(edited).find("SUM(1,2)") != string::npos);
    CHECK(part(edited, "xl/styles.xml") == part(file, "xl/styles.xml"));
    CHECK(part(edited, "xl/worksheets/sheet1.xml").find("<f>C1*2</f>") != string::npos);
    CHECK(part(edited, "xl/worksheets/sheet2.xml") == part(file, "xl/worksheets/sheet2.xml"));
    string error;
    CHECK(!oaiof::office_from_html("<p>missing</p>", edited, edited, &error));
    CHECK(load(edited).find("More") != string::npos);

    // Non-sequential sheet paths and shared rich strings from other producers.
    oaiof::ZipReader zip;
    CHECK(zip.open_file_utf8(file));
    oaiof::ZipWriter writer;
    for (auto path : zip.entry_names()) {
        string bytes;
        CHECK(zip.read_entry(path, bytes));
        if (path == "xl/worksheets/sheet2.xml") {
            path = "xl/worksheets/custom.xml";
            bytes = R"(<worksheet><sheetData><row r="2"><c r="B2" t="s"><v>0</v></c>
<c r="C2"><f>B2&amp;"!"</f><v>20</v></c></row></sheetData></worksheet>)";
        } else if (path == "xl/_rels/workbook.xml.rels" || path == "[Content_Types].xml") {
            change(bytes, "sheet2.xml", "custom.xml");
        }
        writer.add_entry(path, bytes);
    }
    writer.add_entry("xl/sharedStrings.xml", R"(<sst><si><r><t>A</t></r><r><t>B</t></r></si></sst>)");
    writer.add_entry("xl/media/photo.png", string("hello\0world", 11));
    CHECK(writer.write_file_utf8(file));
    auto before = part(file, "xl/worksheets/custom.xml");
    html = load(file);
    CHECK(html.find(">AB<") != string::npos);
    CHECK(html.find(">20<") != string::npos);
    change(html, "数量", "单价");
    save(html, edited, file);
    CHECK(part(edited, "xl/media/photo.png") == string("hello\0world", 11));
    CHECK(part(edited, "xl/worksheets/custom.xml") == before);
    CHECK(load(edited).find("单价") != string::npos);

    save(R"(<h1>项目</h1><p><span style="color:rgb(12, 34, 56);">明细</span></p>)", file);
    CHECK(load(file).find("color:#0C2238;") != string::npos);
    CHECK(part(file, "xl/worksheets/sheet1.xml").find(R"(r="A2")") != string::npos);
}

void test_deck(const fs::path& dir) {
    const string file = path8(dir / "deck.pptx"), edited = path8(dir / "edited.pptx");
    const string initial = R"(<section data-oaiof-slide="1"><h2>标题</h2><p>一<br>二</p></section>
<section data-oaiof-slide="2"><h2>Extra</h2><p>Body &amp; more</p></section>)";
    save(initial, file);
    save(initial, file, file);
    auto html = load(file);
    CHECK(html.find("一<br>二") != string::npos);
    CHECK(html.find("Body &amp; more") != string::npos);
    CHECK(html.find(R"(data-oaiof-slide="2")") != string::npos);
    change(html, "标题", "新标题");
    html += R"(<section data-oaiof-slide="3"><h2>新增</h2><p>第三页</p></section>)";
    save(html, edited, file);
    CHECK(part(edited, "ppt/slides/slide2.xml") == part(file, "ppt/slides/slide2.xml"));
    CHECK(part(edited, "ppt/slides/_rels/slide1.xml.rels") == part(file, "ppt/slides/_rels/slide1.xml.rels"));
    CHECK(load(edited).find("新标题") != string::npos);
    CHECK(load(edited).find("第三页") != string::npos);
    save("<h1>Title A</h1><p>First</p><h1>Title B</h1><p>Second</p>", file);
    CHECK(load(file).find(R"(data-oaiof-slide="2")") != string::npos);
}

void test_embedded_media(const fs::path& dir, bool slides) {
    const string ext = slides ? ".pptx" : ".xlsx";
    const string original = path8(dir / ("media" + ext));
    const string edited = path8(dir / ("edited-media" + ext));
    save(slides
        ? R"(<section data-oaiof-slide="1"><h2>Edit me</h2></section><section data-oaiof-slide="2"><p>Movie</p></section>)"
        : R"(<section data-oaiof-sheet="A"><table><tr><td>Edit me</td></tr></table></section>
              <section data-oaiof-sheet="B"><table><tr><td>Movie</td></tr></table></section>)", original);

    // Small structural fixtures test package routing and preservation, not playback.
    constexpr char png[] =
        "\x89\x50\x4e\x47\x0d\x0a\x1a\x0a\x00\x00\x00\x0d\x49\x48\x44\x52"
        "\x00\x00\x00\x01\x00\x00\x00\x01\x08\x04\x00\x00\x00\xb5\x1c\x0c"
        "\x02\x00\x00\x00\x0b\x49\x44\x41\x54\x78\xda\x63\xfc\xff\x1f\x00"
        "\x03\x03\x02\x00\xef\xa2\xa7\x5b\x00\x00\x00\x00\x49\x45\x4e\x44\xae\x42\x60\x82";
    constexpr char mp4[] = "\0\0\0\x18" "ftypisom\0\0\2\0isommp41\0\0\0\x08" "mdat";
    const string base = slides ? "ppt/" : "xl/";
    std::map<string, string> keep{
        {base + "media/figure 1.png", string(png, sizeof(png) - 1)},
        {base + "media/clip.mp4", string(mp4, sizeof(mp4) - 1)},
        {base + "media/ignored.png", string(png, sizeof(png) - 1)}
    };
    auto add_rel = [&](const string& path, const string& extra) {
        auto links = slides ? part(original, path) : "<Relationships></Relationships>";
        change(links, "</Relationships>", extra + "</Relationships>");
        keep[path] = links;
    };
    const string img_link = R"(<Relationship Id="pic" Type="image" Target="../media/figure%201.png"/>
        <Relationship Id="external" Type="image" TargetMode="External" Target="../media/ignored.png"/>)";
    const string movie_link = "<Relationship Id=\"movie\" Type=\"video\" Target=\"/" + base + "media/clip.mp4\"/>";
    const string pic = R"(<a:blip r:embed="pic"/>)";
    const string remote = R"(<a:blip r:embed="external"/>)";
    const string first_path = slides ? "ppt/slides/slide1.xml" : "xl/worksheets/sheet1.xml";
    const string second_path = slides ? "ppt/slides/slide2.xml" : "xl/worksheets/sheet2.xml";
    auto first = part(original, first_path);
    auto second = part(original, second_path);
    if (slides) {
        // A local 96x48 picture inside a 2x group, with a non-zero child origin.
        change(first, "</p:spTree>", R"(<p:grpSp><p:grpSpPr><a:xfrm>
            <a:off x="190500" y="381000"/><a:ext cx="3657600" cy="1828800"/>
            <a:chOff x="95250" y="95250"/><a:chExt cx="1828800" cy="914400"/>
            </a:xfrm></p:grpSpPr><p:pic><p:blipFill>)" + pic + R"(</p:blipFill>
            <p:spPr><a:xfrm><a:off x="190500" y="285750"/><a:ext cx="914400" cy="457200"/>
            </a:xfrm></p:spPr></p:pic></p:grpSp>)" + remote + "</p:spTree>");
        add_rel("ppt/slides/_rels/slide1.xml.rels", img_link);
        // A movie-only slide must not acquire an empty text box on re-save.
        auto from = second.find("<p:sp ");
        auto to = second.find("</p:spTree>");
        CHECK(from != string::npos && to != string::npos);
        second.replace(from, to - from,
            R"(<p:pic><p:nvPicPr><p:nvPr><a:videoFile r:link="movie"/>
            <p14:media xmlns:p14="http://schemas.microsoft.com/office/powerpoint/2010/main" r:embed="movie2"/>
            </p:nvPr></p:nvPicPr><p:blipFill>)" + pic + R"(</p:blipFill>
            <p:spPr><a:xfrm><a:off x="95250" y="190500"/><a:ext cx="914400" cy="457200"/></a:xfrm></p:spPr></p:pic>)");
        add_rel("ppt/slides/_rels/slide2.xml.rels", img_link + movie_link +
            R"(<Relationship Id="movie2" Type="media" Target="../media/clip.mp4"/>)");
    } else {
        change(first, "<sheetData>", R"(<cols><col min="1" max="1" width="10"/>
            <col min="2" max="2" hidden="1"/></cols><sheetData>)");
        change(first, R"(<row r="1")", R"(<row ht="24" r="1")");
        change(first, "</worksheet>", R"(<drawing r:id="graphic"/></worksheet>)");
        add_rel("xl/worksheets/_rels/sheet1.xml.rels",
            R"(<Relationship Id="graphic" Type="drawing" Target="../drawings/drawing7.xml"/>)");
        keep["xl/drawings/drawing7.xml"] =
            R"(<xdr:wsDr><xdr:oneCellAnchor><xdr:from><xdr:col>2</xdr:col><xdr:row>1</xdr:row>
            <xdr:colOff>19050</xdr:colOff><xdr:rowOff>9525</xdr:rowOff></xdr:from>
            <xdr:ext cx="914400" cy="457200"/><xdr:pic>)" + pic + R"(</xdr:pic></xdr:oneCellAnchor>
            <xdr:twoCellAnchor><xdr:from><xdr:col>0</xdr:col><xdr:row>1</xdr:row></xdr:from>
            <xdr:to><xdr:col>1</xdr:col><xdr:row>3</xdr:row></xdr:to><xdr:pic>)" + pic +
            R"(</xdr:pic></xdr:twoCellAnchor><xdr:absoluteAnchor><xdr:pos x="95250" y="190500"/>
            <xdr:ext cx="95250" cy="95250"/><xdr:pic>)" + pic + "</xdr:pic></xdr:absoluteAnchor>" +
            "<xdr:twoCellAnchor>" + remote + "</xdr:twoCellAnchor></xdr:wsDr>";
        add_rel("xl/drawings/_rels/drawing7.xml.rels", img_link);
        change(second, "</worksheet>", R"(<legacyDrawing r:id="legacy"/>
            <oleObjects><oleObject shapeId="1025" r:id="movie"/></oleObjects></worksheet>)");
        add_rel("xl/worksheets/_rels/sheet2.xml.rels", movie_link +
            R"(<Relationship Id="legacy" Type="vmlDrawing" Target="../drawings/movie.vml"/>)");
        // Two shapes reuse one image. Only the first is the video's poster.
        keep["xl/drawings/movie.vml"] =
            R"(<xml xmlns:v="urn:schemas-microsoft-com:vml" xmlns:o="urn:schemas-microsoft-com:office:office">
            <v:shape id="_x0000_s1025" style="width:72pt;height:36pt"><v:imagedata o:relid="pic"/>
            <x:ClientData><x:Anchor>1, 2, 2, 3, 3, 4, 4, 5</x:Anchor></x:ClientData></v:shape>
            <v:shape id="_x0000_s1026"><v:imagedata o:relid="pic"/></v:shape></xml>)";
        add_rel("xl/drawings/_rels/movie.vml.rels", img_link);
    }
    keep[second_path] = second;
    oaiof::ZipReader source;
    CHECK(source.open_file_utf8(original));
    oaiof::ZipWriter package;
    for (const auto& name : source.entry_names()) {
        if (keep.count(name)) continue;
        string bytes;
        CHECK(source.read_entry(name, bytes));
        package.add_entry(name, name == first_path ? first : bytes);
    }
    for (const auto& [name, bytes] : keep) package.add_entry(name, bytes);
    CHECK(package.write_file_utf8(original));

    auto html = load(original);
    const auto boundary = html.find("</section>");
    CHECK(boundary != string::npos);
    CHECK(html.find("data:image/png;base64,iVBOR") < boundary);
    CHECK(html.find("ignored.png") == string::npos);
    auto video = html.find("data:video/mp4;base64,");
    CHECK(video != string::npos && video > boundary && html.rfind("data:video/mp4;base64,") == video);
    CHECK(html.find("poster=\"data:image/png;base64,", boundary) != string::npos);
    CHECK((html.find("<img ", boundary) == string::npos) == slides);
    CHECK(html.find("data-w-twips=\"1440\"") != string::npos);
    CHECK(html.find("data-h-twips=\"720\"") != string::npos);
    if (slides) {
        CHECK(html.find(R"(data-oaiof-slide-size="1280 720")") < boundary);
        CHECK(html.find(R"(data-oaiof-rect="40 80 192 96")") < boundary);
        CHECK(html.find(R"(data-oaiof-rect="10 20 96 48")", boundary) < video);
    } else {
        // All three references to the same PNG must retain distinct anchors.
        CHECK(html.find(R"(data-oaiof-grid-size="168 81")") < boundary);
        CHECK(html.find(R"(data-oaiof-rect="72 33 96 48")") < boundary);
        CHECK(html.find(R"(data-oaiof-rect="0 32 70 40")") < boundary);
        CHECK(html.find(R"(data-oaiof-rect="10 20 10 10")") < boundary);
        CHECK(html.find(R"(data-oaiof-rect="66 43 96 48")", boundary) < video);
    }
    change(html, "Edit me", "Edited");
    change(html, "</figure>", "<div>Preview-only caption</div></figure>");
    save(html, edited, original);
    for (const auto& [name, bytes] : keep) CHECK(part(edited, name) == bytes);
    CHECK(part(edited, first_path).find("Preview-only caption") == string::npos);
    auto reopened = load(edited);
    CHECK(reopened.find(slides ? R"(data-oaiof-rect="40 80 192 96")" : R"(data-oaiof-rect="72 33 96 48")") != string::npos);
    CHECK(reopened.find("Edited") != string::npos);
    CHECK(reopened.find("data:image/png;base64,iVBOR") != string::npos);
    CHECK(reopened.find("data:video/mp4;base64,") != string::npos);
}

void test_text(const fs::path& dir) {
    auto csv = path8(dir / "sample.csv"), tsv = path8(dir / "sample.tsv");
    std::ofstream(dir / "sample.csv", std::ios::binary) << "\xef\xbb\xbf\"A,B\",\"C\"\"D\",\"Line\nTwo\",\r\n001,中文,\r\n";
    auto html = load(csv);
    CHECK(html.find("A,B") != string::npos);
    CHECK(html.find("C&quot;D") != string::npos);
    CHECK(html.find("Line<br>Two") != string::npos);
    save(html, tsv);
    CHECK(load(tsv) == html);
    save(html, csv);
    CHECK(load(csv) == html);
    save("<h1>A,B</h1><p>第二行</p>", csv);
    CHECK(load(csv).find("<tr><td>A,B</td></tr><tr><td>第二行</td></tr>") != string::npos);
    std::ofstream(dir / "sample.csv", std::ios::binary) << "\"open";
    string error;
    CHECK(!oaiof::office_to_html(csv, html, &error));
    CHECK(!error.empty() && html.empty());
}

} // namespace

int main() {
    const auto dir = fs::temp_directory_path() / ("oaiof-office-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(dir)) return 1;
    try {
        test_book(dir);
        test_deck(dir);
        test_embedded_media(dir, false);
        test_embedded_media(dir, true);
        test_text(dir);
        fs::remove_all(dir);
        std::cout << "XLSX, PPTX, CSV and TSV round trips passed.\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << ex.what() << "\nFixtures: " << dir << "\n";
        return 1;
    }
}
