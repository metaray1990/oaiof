#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

#include "io/converter.hpp"
#include "io/zip_io.hpp"
#include "mcp/mcp_server.hpp"
#include "oaiof_c_api.h"

#ifdef OAIOF_HAS_PDFIUM
#include <bit>
#include <cstdint>
#include <fpdf_edit.h>
#include <fpdf_text.h>
#include <fpdfview.h>
#include <cpp/fpdf_scopers.h>
#endif

namespace fs=std::filesystem;
using namespace oaiof;
namespace {
std::string error;
#define CHECK(condition) do { if(!(condition)) throw std::runtime_error(\
    std::to_string(__LINE__) + " " #condition " " + error); } while(false)
std::string path8(const fs::path& p) {
    auto u=p.u8string();
    return {u.begin(),u.end()};
}
std::string bytes(const std::string& path) {
    std::ifstream f(fs::path(std::u8string(path.begin(),path.end())),std::ios::binary);
    CHECK(f.good());
    return {std::istreambuf_iterator<char>(f),{}};
}
McpServer mcp;
Json call(const std::string& name,Json args) {
    bool failed=false;
    auto res=mcp.call_tool(name,args,failed);
    if (failed) throw std::runtime_error(res.dump());
    auto j=Json::parse(res.find("content")->as_array()[0].get_string("text"));
    CHECK(j);
    return *j;
}
void office(const fs::path& dir,const std::string& ext,const std::string& html) {
    auto path=path8(dir/("input"+ext));
    auto dest=path8(dir/("edited"+ext));
    Json req=Json::object();
    req["path"]=path;
    req["content_format"]="html";
    req["content"]=html;
    CHECK(call("doc_create",req).get_bool("created"));
    req["format"]="editable_html";
    auto source=call("doc_read",req).get_string("content");
    CHECK(source.find("Office")!=std::string::npos);
    auto pos=source.find("Office");
    source.replace(pos,6,"报告");
    req["source_path"]=path;
    req["content"]=source;
    req["path"]=dest;
    CHECK(call("doc_create",req).get_bool("created"));
    auto original=bytes(dest);
    req["find"]="报告";
    req["replace"]="整理";
    CHECK(call("doc_replace_text",req).get_int("replacements")==1);
    CHECK(bytes(dest+".oaiof.bak")==original);
    char *data=nullptr,*message=nullptr;
    CHECK(oaiof_load_file_to_html(dest.c_str(),&data,&message)==0);
    std::string view(data);
    oaiof_free_string(data);
    CHECK(view.find("整理")!=std::string::npos);
    if (ext==".xlsx") {
        CHECK(call("doc_inspect",req).get_int("sheet_count")==2);
        CHECK(view.find("B1*2")!=std::string::npos);
        CHECK(view.find("另一表")!=std::string::npos);
    } else {
        CHECK(call("doc_inspect",req).get_int("slide_count")==2);
        CHECK(view.find("第二页")!=std::string::npos);
    }
    auto before=bytes(dest);
    CHECK(oaiof_save_edited_html("<p>bad</p>",dest.c_str(),dest.c_str(),&message)!=0);
    oaiof_free_string(message);
    CHECK(bytes(dest)==before);
    CHECK(bytes(dest+".oaiof.bak")==original);
    CHECK(!convert_file_utf8(dest,dest,&error));
    CHECK(bytes(dest)==before);
}
#ifdef OAIOF_HAS_PDFIUM
// Normalize the ink in a character's PDFium bounds to an 8x8 mask. This
// tolerates rasterizer differences while catching blank or repeated tofu.
uint64_t glyph_mask(FPDF_PAGE page, FPDF_TEXTPAGE text, FPDF_BITMAP image, int index) {
    const int width=FPDFBitmap_GetWidth(image), height=FPDFBitmap_GetHeight(image);
    double left,right,bottom,top;
    CHECK(FPDFText_GetCharBox(text,index,&left,&right,&bottom,&top));
    int x0,y0,x1,y1;
    CHECK(FPDF_PageToDevice(page,0,0,width,height,0,left,top,&x0,&y0));
    CHECK(FPDF_PageToDevice(page,0,0,width,height,0,right,bottom,&x1,&y1));
    CHECK(x0>=0 && y0>=0 && x1<=width && y1<=height && x1-x0>=8 && y1-y0>=8);
    const auto* pixels=static_cast<const uint8_t*>(FPDFBitmap_GetBuffer(image));
    CHECK(pixels);
    const int stride=FPDFBitmap_GetStride(image);
    uint64_t mask=0;
    for(int r=0;r<8;++r) for(int c=0;c<8;++c) {
        const int x_begin=x0+c*(x1-x0)/8, x_end=x0+(c+1)*(x1-x0)/8;
        const int y_begin=y0+r*(y1-y0)/8, y_end=y0+(r+1)*(y1-y0)/8;
        int ink=0;
        for(int y=y_begin;y<y_end;++y) for(int x=x_begin;x<x_end;++x) {
            if(pixels[y*stride+4*x]<128) ++ink;
        }
        if(ink*5>(x_end-x_begin)*(y_end-y_begin)) mask |= uint64_t{1} << (8*r+c);
    }
    return mask;
}

void check_pdf_rendering(const std::string& data) {
    // The core's first read_pdf() call initializes its own static library.
    // Finish this isolated renderer before that first call.
    struct Library {
        Library() { FPDF_InitLibrary(); }
        ~Library() { FPDF_DestroyLibrary(); }
    } library;
    ScopedFPDFDocument doc(FPDF_LoadMemDocument64(data.data(),data.size(),nullptr));
    CHECK(doc && FPDF_GetPageCount(doc.get())==1);
    ScopedFPDFPage page(FPDF_LoadPage(doc.get(),0));
    CHECK(page);
    ScopedFPDFTextPage text(FPDFText_LoadPage(page.get()));
    CHECK(text);
    std::wstring extracted;
    const int count=FPDFText_CountChars(text.get());
    for(int i=0;i<count;++i) extracted+=static_cast<wchar_t>(FPDFText_GetUnicode(text.get(),i));
    const std::wstring title=L"向日葵幼苗观察记录";
    const auto start=extracted.find(title);
    CHECK(start!=std::wstring::npos);
    CHECK(extracted.find(L"叶片数量")!=std::wstring::npos);
    CHECK(extracted.find(L"葉片數量")!=std::wstring::npos);
    CHECK(extracted.find(L"Day 3 幼苗 12 cm")!=std::wstring::npos);

    const auto object=FPDFText_GetTextObject(text.get(),static_cast<int>(start));
    CHECK(object);
    const auto font=FPDFTextObj_GetFont(object);
    CHECK(font && FPDFFont_GetIsEmbedded(font)==1);
    size_t font_size=0;
    CHECK(FPDFFont_GetFontData(font,nullptr,0,&font_size) && font_size>0);

    const int w=static_cast<int>(FPDF_GetPageWidthF(page.get())*3);
    const int h=static_cast<int>(FPDF_GetPageHeightF(page.get())*3);
    ScopedFPDFBitmap image(FPDFBitmap_Create(w,h,0));
    CHECK(image && FPDFBitmap_FillRect(image.get(),0,0,w,h,0xffffffff));
    FPDF_RenderPageBitmap(image.get(),page.get(),0,0,w,h,0,0);
    uint64_t first=0;
    int distinct=0;
    for(size_t i=0;i<title.size();++i) {
        const auto mask=glyph_mask(page.get(),text.get(),image.get(),static_cast<int>(start+i));
        CHECK(mask!=0);
        if(i==0) first=mask;
        else if(std::popcount(mask^first)>=8) ++distinct;
    }
    CHECK(distinct>=4);
}

// Standalone PDF fixture: image inside a Form XObject, attached file
// annotation (not in the catalog), and a separate RichMedia annotation.
std::string media_fixture(const std::string& video) {
    auto stream=[](const std::string& meta,const std::string& bytes) {
        return "<< "+meta+" /Length "+std::to_string(bytes.size())+" >>\nstream\n"+bytes+"\nendstream";
    };
    std::vector<std::string> objects{
        "<< /Type /Catalog /Pages 2 0 R >>",
        "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 400] /Resources << /Font << /F 4 0 R >> "
        "/XObject << /Logo 6 0 R >> >> /Contents 5 0 R /Annots [8 0 R 9 0 R 12 0 R] >>",
        "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
        stream("", "BT /F 12 Tf 10 330 Td (top) Tj ET\nq 80 0 0 60 10 200 cm /Logo Do Q\n"
                   "BT /F 12 Tf 10 100 Td (bottom) Tj ET"),
        stream("/Type /XObject /Subtype /Form /BBox [0 0 1 1] /Resources << /XObject << /Im 7 0 R >> >>", "/Im Do"),
        stream("/Type /XObject /Subtype /Image /Width 2 /Height 1 /ColorSpace /DeviceRGB /BitsPerComponent 8",
               std::string("\xff\0\0\0\0\xff",6)),
        "<< /Type /Annot /Subtype /RichMedia /Rect [0 0 20 20] >>",
        "<< /Type /Annot /Subtype /FileAttachment /Rect [20 0 40 20] /FS 10 0 R >>",
        "<< /Type /Filespec /F (demo.mp4) /EF << /F 11 0 R >> >>",
        stream("/Type /EmbeddedFile /Subtype /video#2Fmp4", video),
        "<< /Type /Annot /Subtype /FileAttachment /Rect [40 0 60 20] /FS 13 0 R >>",
        "<< /Type /Filespec /F (other.txt) /EF << /F 14 0 R >> >>",
        stream("/Type /EmbeddedFile /Subtype /text#2Fplain", "reference")
    };
    std::string pdf="%PDF-1.7\n";
    std::string xref="xref\n0 "+std::to_string(objects.size()+1)+"\n0000000000 65535 f \n";
    for (size_t i=0;i<objects.size();++i) {
        auto pos=std::to_string(pdf.size());
        xref+=std::string(10-pos.size(),'0')+pos+" 00000 n \n";
        pdf+=std::to_string(i+1)+" 0 obj\n"+objects[i]+"\nendobj\n";
    }
    return pdf+xref+"trailer\n<< /Root 1 0 R /Size "+std::to_string(objects.size()+1)+
           " >>\nstartxref\n"+std::to_string(pdf.size())+"\n%%EOF\n";
}

void mixed_pdf(const fs::path& dir) {
    const auto input=path8(dir/"mixed.pdf");
    const auto output=path8(dir/"attachments.pdf");
    CHECK(save_edited_html("<p>图片上方</p>"
        "<p><img src=\"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+ip1sAAAAASUVORK5CYII=\"></p>"
        "<p>图片下方</p>", "",input,&error));
    DocumentModel mixed;
    CHECK(read_pdf(input,mixed,&error));
    CHECK(mixed.image_count()==1 && mixed.blocks.size()==3);
    CHECK(mixed.blocks.front().paragraph.runs.at(0).text==L"图片上方");
    CHECK(mixed.blocks[1].paragraph.runs.at(0).is_image);
    CHECK(mixed.blocks.back().paragraph.runs.at(0).text==L"图片下方");
    std::string html;
    CHECK(load_editable_html(input,html,&error));
    CHECK(html.find("图片上方")<html.find("data:image/png;base64,"));
    CHECK(html.find("data:image/png;base64,")<html.find("图片下方"));

    // The core transports byte streams without invoking a video decoder.
    // Default tests use container headers. An optional pair of actual clips
    // exercises the same byte-for-byte checks without requiring FFmpeg in CI.
    std::string mp4("\0\0\0\x10" "ftypisom\0\0\0\0",16);
    std::string webm="\x1a\x45\xdf\xa3\x87\x42\x82\x84webm";
    if (auto* folder=std::getenv("OAIOF_TEST_MEDIA_DIR"); folder && *folder) {
        mp4=bytes(path8(fs::path(folder)/"clip.mp4"));
        webm=bytes(path8(fs::path(folder)/"clip.webm"));
    }
    mixed.media.push_back({"视频.mp4","video/mp4",{mp4.begin(),mp4.end()},{}});
    mixed.media.push_back({"clip.webm","video/webm",{webm.begin(),webm.end()},{}});
    CHECK(write_portable_pdf(mixed,output,&error));
    const auto original=bytes(output);
    CHECK(original.find("/EmbeddedFiles")!=std::string::npos);
    CHECK(original.find("/RichMedia")==std::string::npos);
    DocumentModel decoded;
    CHECK(read_pdf(output,decoded,&error));
    CHECK(decoded.media.size()==2 && decoded.image_count()==1);
    CHECK(decoded.plain_text()==mixed.plain_text());
    for (const auto& expected:mixed.media) {
        bool found=false;
        for (const auto& m:decoded.media)
            if (m.name==expected.name && m.mime==expected.mime && m.data==expected.data && m.note.empty()) found=true;
        CHECK(found);
    }
    CHECK(load_editable_html(output,html,&error));
    CHECK(html.find("data:video/mp4;base64,")!=std::string::npos);
    CHECK(html.find("data:video/webm;base64,")!=std::string::npos);
    auto pos=html.find("图片上方");
    CHECK(pos!=std::string::npos);
    html.replace(pos,std::string("图片上方").size(),"改过的标题");
    const auto revised=path8(dir/"edited-media.pdf");
    CHECK(save_edited_html(html,output,revised,&error));
    DocumentModel copy;
    CHECK(read_pdf(revised,copy,&error));
    CHECK(copy.plain_text().find(L"改过的标题")!=std::wstring::npos);
    CHECK(copy.image_count()==1 && copy.media.size()==2);
    for (size_t i=0;i<copy.media.size();++i)
        CHECK(copy.media[i].name==decoded.media[i].name && copy.media[i].data==decoded.media[i].data);
    CHECK(bytes(output)==original);
    mixed.media[0].data={1,2,3};
    CHECK(!write_portable_pdf(mixed,output,&error));
    CHECK(bytes(output)==original);
    error.clear();

    const auto annotated=path8(dir/"annotations.pdf");
    CHECK(write_bytes_atomically(annotated,media_fixture(mp4),&error));
    CHECK(read_pdf(annotated,decoded,&error));
    CHECK(decoded.blocks.size()==3 && decoded.image_count()==1);
    const auto& image=decoded.blocks[1].paragraph.runs.at(0).image;
    CHECK(!image.data.empty() && image.width_twips==1600 && image.height_twips==1200);
    // The fixture's left and right pixels are red and blue. Check the actual
    // rendered colors, not just the presence of an image object or a PNG header.
    const auto& png=image.data;
    CHECK(png.size()>63 && png[0]==137 && png[1]=='P' && png[37]=='I' && png[38]=='D');
    const size_t idat=(uint32_t(png[33])<<24)|(png[34]<<16)|(png[35]<<8)|png[36];
    CHECK(idat>6 && idat<=png.size()-41);
    std::vector<uint8_t> pixels;
    CHECK(inflate_raw(png.data()+43,idat-6,pixels,&error));
    const int channels=png[25]==6 ? 4 : 3;
    CHECK(pixels.size()>=size_t(1+2*channels));
    CHECK(pixels[1]>pixels[3] && pixels[1+channels]<pixels[3+channels]);
    CHECK(decoded.media.size()==3);
    CHECK(decoded.media[0].name.find("RichMedia")!=std::string::npos);
    CHECK(decoded.media[0].data.empty() && !decoded.media[0].note.empty());
    CHECK(decoded.media[1].name=="demo.mp4" && decoded.media[1].mime=="video/mp4");
    CHECK(std::string(decoded.media[1].data.begin(),decoded.media[1].data.end())==mp4);
    CHECK(decoded.media[2].name=="other.txt" && !decoded.media[2].note.empty() && decoded.media[2].data.empty());
    CHECK(!write_portable_pdf(decoded,output,&error));
    CHECK(bytes(output)==original);
    error.clear();
    CHECK(write_bytes_atomically(annotated,media_fixture("not a video"),&error));
    CHECK(read_pdf(annotated,decoded,&error));
    CHECK(decoded.media[1].mime.empty() && decoded.media[1].data.empty() && !decoded.media[1].note.empty());
}
#endif

void pdf(const fs::path& dir) {
    error.clear();
    auto path=path8(dir/"sample.pdf");
    auto txt=path8(dir/"sample.txt");
    std::string content="A中文B\n";
    for(int i=1;i<=60;i++) content+="line "+std::to_string(i)+"\n";
    content+="last";
    CHECK(write_bytes_atomically(txt,content,&error));
    CHECK(convert_file_utf8(txt,path,&error));
    auto data=bytes(path);
    CHECK(data.find("/Count 2")!=std::string::npos);
    const auto report=path8(dir/"sunflower.pdf");
    CHECK(save_edited_html("<h1>向日葵幼苗观察记录</h1>"
                           "<table><tr><th>叶片数量</th><th>葉片數量</th></tr>"
                           "<tr><td>Day 3 幼苗 12 cm</td><td>4</td></tr></table>",
                           "",report.c_str(),&error));
    const auto report_data=bytes(report);
    for (const auto* marker : {"/Identity-H","/CIDFontType2","/FontFile2","/ToUnicode","beginbfchar"}) {
        if(report_data.find(marker)==std::string::npos)
            throw std::runtime_error(std::string("sunflower.pdf missing ")+marker);
    }
#ifdef OAIOF_HAS_PDFIUM
    check_pdf_rendering(report_data);
    std::string html;
    CHECK(load_editable_html(path,html,&error));
    CHECK(html.find("A中文B")!=std::string::npos);
    CHECK(html.find("data-oaiof-page=\"2\"")!=std::string::npos);
    CHECK(html.find("last")!=std::string::npos);
    CHECK(!save_edited_html(html,path,path,&error));
    CHECK(bytes(path)==data);
    const std::string scan=path8(dir/"scan.pdf");
    CHECK(save_edited_html("<p><img src=\"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+ip1sAAAAASUVORK5CYII=\"></p>","",scan,&error));
    CHECK(bytes(scan).find("/Subtype /Image")!=std::string::npos);
    DocumentModel image;
    CHECK(load_file_to_model_utf8(scan,image,&error));
    CHECK(image.image_count()==1);
    mixed_pdf(dir);
#endif
}
void compatibility(const fs::path& dir) {
    auto roundtrip=[&](const char* source,const char* extension) {
        auto path=path8(dir/(std::string("legacy")+extension));
        CHECK(convert_file_utf8(path8(dir/source),path,&error));
        auto original=bytes(path);
        CHECK(!original.empty());
        std::string html;
        CHECK(load_editable_html(path,html,&error));
        CHECK(html.find("Office")!=std::string::npos);
        CHECK(!save_edited_html(html,path,path,&error));
        CHECK(bytes(path)==original);
        error.clear();
        std::cout << extension << " OK\n";
    };
    CHECK(save_edited_html("<p>Office</p>","",path8(dir/"input.docx"),&error));
    for (auto ext:{".doc",".odt",".fodt"}) roundtrip("input.docx",ext);
    for (auto ext:{".xls",".ods",".fods"}) roundtrip("input.xlsx",ext);
    for (auto ext:{".ppt",".odp",".fodp"}) roundtrip("input.pptx",ext);
}
void paging(const fs::path& dir) {
    auto path=path8(dir/"paging.txt");
    CHECK(write_bytes_atomically(path,"第一页\n第二页",&error));
    Json args=Json::object();
    args["path"]=path;
    args["format"]="text";
    args["limit"]=1;
    CHECK(call("doc_read",args).get_string("content")=="第一页");
    args["offset"]=1;
    CHECK(call("doc_read",args).get_string("content")=="第二页");
    CHECK(write_bytes_atomically(path,"甲\n新内容",&error));
    CHECK(call("doc_read",args).get_string("content")=="新内容");
    args["find"]="新内容";
    args["replace"]="已修改";
    CHECK(call("doc_replace_text",args).get_int("replacements")==1);
    CHECK(call("doc_read",args).get_string("content")=="已修改");
}
void word(const fs::path& dir) {
    auto path=path8(dir/"mixed.docx");
    CHECK(save_edited_html("<p>原合<b>同</b> <i>合同</i></p>","",path,&error));
    Json args=Json::object();
    args["path"]=path;
    args["find"]="合同"; args["replace"]="协议";
    args["replace_all"]=false;
    CHECK(call("doc_replace_text",args).get_int("replacements")==1);
    args["format"]="text";
    CHECK(call("doc_read",args).get_string("content")=="原协议 合同");
    args["replace_all"]=true;
    CHECK(call("doc_replace_text",args).get_int("replacements")==1);
    CHECK(call("doc_read",args).get_string("content")=="原协议 协议");
    args["content"]="| 列 | 数量 |\n| --- | --- |\n| 甲 | 42 |";
    args["path"]=path8(dir/"table.docx");
    CHECK(call("doc_create",args).get_bool("created"));
    CHECK(call("doc_inspect",args).get_int("table_count")==1);
}
} // namespace
int main() {
    auto dir=fs::temp_directory_path()/("oaiof-pipeline-"+std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    if(!fs::create_directory(dir)) return 2;
    try {
        office(dir,".xlsx",R"(<section data-oaiof-sheet="表一"><table><tr><td>Office</td><td>3</td><td>=B1*2</td></tr></table></section><section data-oaiof-sheet="另一表"><table><tr><td>保留</td></tr></table></section>)");
        office(dir,".pptx",R"(<section data-oaiof-slide="1"><h2>Office</h2><p>第一段</p></section><section data-oaiof-slide="2"><h2>第二页</h2></section>)");
        pdf(dir);
        paging(dir);
        word(dir);
        const char* legacy=std::getenv("OAIOF_TEST_LIBREOFFICE");
        if (legacy && std::string(legacy)=="1") compatibility(dir);
        fs::remove_all(dir);
    } catch(const std::exception& e) {
        std::cerr<<e.what()<<" in "<<dir<<'\n';
        return 1;
    }
    return 0;
}
