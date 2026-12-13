#include "io/converter.hpp"
#include "io/zip_io.hpp"
#include "io/pdf_font.hpp"
#include "io/media.hpp"
#include <map>
#include <set>
#include <unordered_map>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <locale>
#include <mutex>
#include <sstream>

#ifdef OAIOF_HAS_PDFIUM
#include <fpdfview.h>
#include <fpdf_edit.h>
#include <fpdf_annot.h>
#include <fpdf_attachment.h>
#include <fpdf_text.h>
#include <cpp/fpdf_scopers.h>
#endif

namespace oaiof {
std::string_view bundled_pdf_font();
namespace {
using Bytes = std::vector<uint8_t>;

std::filesystem::path filename(const std::string& s) {
    return std::filesystem::path(std::u8string(s.begin(),s.end()));
}
bool fail(std::string* err, const std::string& s) { if (err) *err=s; return false; }
uint32_t be(const uint8_t* p) {
    return (uint32_t(p[0])<<24)|(uint32_t(p[1])<<16)|(p[2]<<8)|p[3];
}
#ifdef OAIOF_HAS_PDFIUM
void put32(Bytes& b, uint32_t v) {
    for (int i=24;i>=0;i-=8) b.push_back(uint8_t(v>>i));
}
void chunk(Bytes& b, const char* type, const Bytes& payload) {
    put32(b,static_cast<uint32_t>(payload.size()));
    auto pos=b.size();
    b.insert(b.end(),type,type+4);
    b.insert(b.end(),payload.begin(),payload.end());
    put32(b,crc32(b.data()+pos,b.size()-pos));
}
constexpr size_t image_budget = 128u * 1024 * 1024;

bool bitmap_as_png(FPDF_BITMAP bitmap, EmbeddedImage& image, size_t remaining) {
    const int width=FPDFBitmap_GetWidth(bitmap), height=FPDFBitmap_GetHeight(bitmap);
    const int format=FPDFBitmap_GetFormat(bitmap);
    const int stride=FPDFBitmap_GetStride(bitmap);
    const auto* base=static_cast<const uint8_t*>(FPDFBitmap_GetBuffer(bitmap));
    if (!base || width<=0 || height<=0 || width>2048 || height>2048) return false;
    const int channels=format==FPDFBitmap_Gray ? 1 : format==FPDFBitmap_BGR ? 3 : 4;
    if (format<FPDFBitmap_Gray || format>FPDFBitmap_BGRA_Premul || stride<channels*width) return false;
    const bool alpha=format==FPDFBitmap_BGRA || format==FPDFBitmap_BGRA_Premul;
    Bytes pixels;
    const size_t size=size_t(height)*(1+width*(alpha?4:3));
    if (size>remaining) return false;
    pixels.reserve(size);
    for (int y=0;y<height;++y) {
        auto row=base+size_t(y)*stride;
        pixels.push_back(0);
        for (int x=0;x<width;x++) {
            auto px=row+x*channels;
            for (int k=2;k>=0;--k) {
                int value=px[channels==1 ? 0 : k];
                if (format==FPDFBitmap_BGRA_Premul && px[3])
                    value=std::min(255,(value*255+px[3]/2)/px[3]);
                pixels.push_back(uint8_t(value));
            }
            if (alpha) pixels.push_back(px[3]);
        }
    }
    Bytes data{0x78,1};
    for(size_t i=0;i<pixels.size();) {
        auto n=std::min<size_t>(65535,pixels.size()-i);
        data.push_back(i+n==pixels.size());
        for(auto v:{n,~n}) { data.push_back(uint8_t(v)); data.push_back(uint8_t(v>>8)); }
        data.insert(data.end(),pixels.begin()+i,pixels.begin()+i+n);
        i+=n;
    }
    uint32_t a=1,b=0;
    for(auto v:pixels) { a=(a+v)%65521; b=(b+a)%65521; }
    put32(data,(b<<16)|a);
    auto& png=image.data;
    png={137,80,78,71,13,10,26,10};
    Bytes header;
    put32(header,width); put32(header,height);
    header.insert(header.end(),{8,uint8_t(alpha ? 6 : 2),0,0,0});
    chunk(png,"IHDR",header); chunk(png,"IDAT",data); chunk(png,"IEND",{});
    return png.size()<=remaining;
}

// Whole-page rendering remains the fallback for scanned pages without a text layer.
bool page_image(FPDF_PAGE page, EmbeddedImage& image, size_t remaining) {
    const double w=FPDF_GetPageWidthF(page), h=FPDF_GetPageHeightF(page);
    if (!(w>0 && h>0 && std::isfinite(w+h))) return false;
    const double scale=std::min(1.5,1200./std::max(w,h));
    int width=std::max(1,int(w*scale)), height=std::max(1,int(h*scale));
    ScopedFPDFBitmap bitmap(FPDFBitmap_Create(width,height,0));
    if (!bitmap || !FPDFBitmap_FillRect(bitmap.get(),0,0,width,height,0xffffffff)) return false;
    FPDF_RenderPageBitmap(bitmap.get(),page,0,0,width,height,0,FPDF_ANNOT);
    if (!bitmap_as_png(bitmap.get(),image,remaining)) return false;
    image.width_twips=width*15;
    image.height_twips=height*15;
    return true;
}

struct PageItem {
    int top=0, left=0;
    DocBlock block;
};

// Use the same device space for text and images, including rotated pages.
void position(FPDF_PAGE page,double x,double y,PageItem& item) {
    FPDF_PageToDevice(page,0,0,10000,10000,0,x,y,&item.left,&item.top);
}

FS_MATRIX compose(FS_MATRIX p, FS_MATRIX q) {
    return {p.a*q.a+p.c*q.b, p.b*q.a+p.d*q.b,
            p.a*q.c+p.c*q.d, p.b*q.c+p.d*q.d,
            p.a*q.e+p.c*q.f+p.e, p.b*q.e+p.d*q.f+p.f};
}

struct PdfImages {
    FPDF_DOCUMENT doc;
    size_t left=image_budget;
    size_t objectLimit=250000;
    unsigned imageLimit=2048;

    bool extract(FPDF_PAGE page, FPDF_PAGEOBJECT obj, FS_MATRIX matrix, PageItem& item) {
        if (!imageLimit) return false;
        --imageLimit;
        unsigned width=0,height=0;
        if (!FPDFImageObj_GetImagePixelSize(obj,&width,&height) || !width || !height ||
            uint64_t(width)*height>40000000) return false;
        const double w=std::abs(double(matrix.a))+std::abs(double(matrix.c));
        const double h=std::abs(double(matrix.b))+std::abs(double(matrix.d));
        if (!(w>0 && h>0 && std::isfinite(w+h+matrix.e+matrix.f))) return false;
        position(page,matrix.e+0.5*(matrix.a+matrix.c),matrix.f+0.5*(matrix.b+matrix.d),item);

        TextRun run;
        run.is_image=true;
        auto& image=run.image;
        image.width_twips=std::clamp(int(std::min(1000000.,w*20)),1,1000000);
        image.height_twips=std::clamp(int(std::min(1000000.,h*20)),1,1000000);
        // Preserve a direct, opaque JPEG without decoding or re-encoding.
        if (matrix.a>0 && matrix.d>0 && matrix.b==0 && matrix.c==0 &&
            !FPDFPageObj_HasTransparency(obj) && FPDFImageObj_GetImageFilterCount(obj)==1) {
            char filter[32]{};
            auto size=FPDFImageObj_GetImageFilter(obj,0,filter,sizeof(filter));
            if (size && size<=sizeof(filter) && std::string_view(filter)=="DCTDecode") {
                auto n=FPDFImageObj_GetImageDataRaw(obj,nullptr,0);
                if (n>=3 && n<=left) {
                    image.data.resize(n);
                    if (FPDFImageObj_GetImageDataRaw(obj,image.data.data(),n)!=n ||
                        image.data[0]!=0xff || image.data[1]!=0xd8) return false;
                    image.format="jpeg";
                }
            }
        }
        if (image.data.empty()) {
            // PDFium renders the mask and image transform. Bound the temporary
            // raster independently of the display dimensions in the PDF.
            const double scale=std::min({2048./w,2048./h,std::max(width/w,height/h)});
            FS_MATRIX saved{};
            if (!FPDFPageObj_GetMatrix(obj,&saved)) return false;
            FS_MATRIX preview{float(matrix.a*scale),float(matrix.b*scale),
                              float(matrix.c*scale),float(matrix.d*scale),0,0};
            if (!FPDFPageObj_SetMatrix(obj,&preview)) return false;
            ScopedFPDFBitmap bitmap(FPDFImageObj_GetRenderedBitmap(doc,page,obj));
            if (!FPDFPageObj_SetMatrix(obj,&saved)) return false;
            if (!bitmap && width<=2048 && height<=2048) bitmap.reset(FPDFImageObj_GetBitmap(obj));
            if (!bitmap || !bitmap_as_png(bitmap.get(),image,left)) return false;
        }
        left-=image.data.size();
        item.block.paragraph.runs.push_back(std::move(run));
        return true;
    }

    bool collect(FPDF_PAGE page, std::vector<PageItem>& items, FPDF_PAGEOBJECT form=nullptr,
                 FS_MATRIX parent={1,0,0,1,0,0}, unsigned depth=0) {
        if (depth>24) return false;
        const int count=form ? FPDFFormObj_CountObjects(form) : FPDFPage_CountObjects(page);
        if (count<0 || size_t(count)>objectLimit) return false;
        objectLimit-=count;
        for (int i=0;i<count;++i) {
            auto obj=form ? FPDFFormObj_GetObject(form,i) : FPDFPage_GetObject(page,i);
            if (!obj) return false;
            const int kind=FPDFPageObj_GetType(obj);
            if (kind!=FPDF_PAGEOBJ_IMAGE && kind!=FPDF_PAGEOBJ_FORM) continue;
            FPDF_BOOL active=true;
            if (FPDFPageObj_GetIsActive(obj,&active) && !active) continue;
            FS_MATRIX local{};
            if (!FPDFPageObj_GetMatrix(obj,&local)) return false;
            auto m=compose(parent,local);
            if (kind==FPDF_PAGEOBJ_FORM) {
                if (!collect(page,items,obj,m,depth+1)) return false;
            } else {
                if (!extract(page,obj,m,items.emplace_back())) return false;
            }
        }
        return true;
    }
};

std::string attachment_string(FPDF_ATTACHMENT file, auto getter) {
    auto n=getter(file,nullptr,0);
    if (!n || n>2048 || n%2) return {};
    std::vector<FPDF_WCHAR> chars(n/2);
    if (getter(file,chars.data(),n)!=n) return {};
    std::wstring wide;
    for (size_t i=0;i<chars.size() && chars[i];++i) {
        uint32_t c=chars[i];
        if (c>=0xd800 && c<=0xdbff && i+1<chars.size() && chars[i+1]>=0xdc00 && chars[i+1]<=0xdfff) {
            if constexpr (sizeof(wchar_t)==2) wide.push_back(wchar_t(c));
            c=sizeof(wchar_t)==2 ? chars[i+1] : 0x10000+((c-0xd800)<<10)+(chars[i+1]-0xdc00);
            ++i;
        } else if (c>=0xd800 && c<=0xdfff) c=0xfffd;
        if (c>=32) wide.push_back(wchar_t(c));
    }
    return wide_to_utf8(wide);
}

struct PdfAttachments {
    std::vector<EmbeddedMedia>& media;
    std::set<FPDF_ATTACHMENT> seen;
    size_t remaining=media_preview_budget;
    size_t annotations=250000;
    static constexpr size_t max_items=128;

    void add(FPDF_ATTACHMENT file, const std::string& fallback) {
        if (file && !seen.insert(file).second) return;
        auto& m=media.emplace_back();
        m.name=file ? attachment_string(file,FPDFAttachment_GetName) : "";
        m.name=m.name.substr(m.name.find_last_of("/\\")+1);
        if (m.name.empty()) m.name=fallback;
        auto subtype=file ? attachment_string(file,FPDFAttachment_GetSubtype) : "";
        const auto ext=lowercase_ext_utf8(m.name);
        if (!file) { m.note="PDF 文件附件不可读取。"; return; }
        if (ext!=".mp4" && ext!=".m4v" && ext!=".webm" &&
            subtype!="video/mp4" && subtype!="video/webm") {
            m.note="PDF 文件附件，仅支持 MP4 和 WebM 视频预览。";
            return;
        }
        unsigned long size=0;
        if (!FPDFAttachment_GetFile(file,nullptr,0,&size) || !size) {
            m.note="无法读取 PDF 视频附件。";
            return;
        }
        if (size>remaining) {
            m.note="PDF 视频附件超过 32 MiB 的总预览限制。";
            return;
        }
        Bytes data(size);
        unsigned long got=0;
        if (!FPDFAttachment_GetFile(file,data.data(),size,&got) || got!=size) {
            m.note="无法读取完整的 PDF 视频附件。";
            return;
        }
        auto mime=media_type({reinterpret_cast<const char*>(data.data()),data.size()});
        if (mime!="video/mp4" && mime!="video/webm") {
            m.note="PDF 附件内容不是可预览的 MP4 或 WebM。";
            return;
        }
        remaining-=size;
        m.mime=std::move(mime);
        m.data=std::move(data);
    }

    bool catalog(FPDF_DOCUMENT doc) {
        int count=FPDFDoc_GetAttachmentCount(doc);
        if (count<0 || size_t(count)>max_items) return false;
        for (int i=0;i<count;++i) add(FPDFDoc_GetAttachment(doc,i),"PDF 附件 "+std::to_string(i+1));
        return true;
    }
    bool page(FPDF_PAGE page, int number) {
        int count=FPDFPage_GetAnnotCount(page);
        if (count<0 || size_t(count)>annotations) return false;
        annotations-=count;
        for (int i=0;i<count;++i) {
            ScopedFPDFAnnotation annotation(FPDFPage_GetAnnot(page,i));
            if (!annotation) continue;
            int type=FPDFAnnot_GetSubtype(annotation.get());
            if (type!=FPDF_ANNOT_FILEATTACHMENT && type!=FPDF_ANNOT_RICHMEDIA &&
                type!=FPDF_ANNOT_MOVIE && type!=FPDF_ANNOT_SCREEN) continue;
            if (media.size()>=max_items) return false;
            auto label="第 "+std::to_string(number)+" 页 ";
            if (type==FPDF_ANNOT_FILEATTACHMENT) {
                add(FPDFAnnot_GetFileAttachment(annotation.get()),label+"文件附件");
            } else {
                auto& m=media.emplace_back();
                m.name=label+(type==FPDF_ANNOT_RICHMEDIA?"RichMedia":type==FPDF_ANNOT_MOVIE?"Movie":"Screen");
                m.note="PDF 交互式媒体批注，无法作为普通视频附件预览。请在原 PDF 中查看。";
            }
        }
        return true;
    }
};
#endif

struct Raster {
    int width=0,height=0;
    std::string payload;
    std::string color="/DeviceRGB";
    std::string filter;
};
bool read_image(const Bytes& bytes, Raster& out) {
    if (bytes.size()<10) return false;
    if (bytes[0]==0xff && bytes[1]==0xd8) {
        size_t i=2;
        while(i+9<bytes.size() && bytes[i]==0xff) {
            int t=bytes[i+1];
            int len=bytes[i+2]*256+bytes[i+3];
            if (len<2 || i+2+len>bytes.size()) return false;
            if ((t>=0xc0 && t<=0xc3) && len>=8) {
                out.height=bytes[i+5]*256+bytes[i+6];
                out.width=bytes[i+7]*256+bytes[i+8];
                if (bytes[i+9]==1) out.color="/DeviceGray";
                else if (bytes[i+9]==4) out.color="/DeviceCMYK";
                out.filter="/Filter /DCTDecode";
                out.payload.assign(bytes.begin(),bytes.end());
                return out.height>0 && out.width>0;
            }
            i+=len+2;
        }
        return false;
    }
    if (bytes.size()<33 || be(bytes.data())!=0x89504e47 || bytes[24]!=8 || bytes[28]) return false;
    auto w=be(&bytes[16]), h=be(&bytes[20]);
    if (!w || !h || uint64_t(w)*h>40000000) return false;
    out.width=int(w); out.height=int(h);
    int type=bytes[25], channels=type==6?4:type==4?2:type==2?3:1;
    Bytes data, palette;
    for (size_t i=8;i+12<=bytes.size();) {
        size_t len=be(&bytes[i]);
        if (len>bytes.size()-i-12) return false;
        auto tag=be(&bytes[i+4]);
        if (tag==0x49444154) data.insert(data.end(),bytes.begin()+i+8,bytes.begin()+i+8+len);
        if (tag==0x504c5445) palette.assign(bytes.begin()+i+8,bytes.begin()+i+8+len);
        i+=12+len;
    }
    if(data.size()<7) return false;
    const size_t stride=1+w*channels;
    Bytes raw;
    if(!inflate_raw(data.data()+2,data.size()-6,raw,nullptr) || raw.size()!=stride*h) return false;
    for (unsigned y=0;y<h;++y) {
        auto row=raw.data()+y*stride+1;
        int mode=row[-1];
        if (mode>4) return false;
        for (size_t x=0;x<stride-1;++x) {
            int a=x>=size_t(channels)?row[x-channels]:0;
            int b=y?(row-stride)[x]:0;
            int c=y && x>=size_t(channels)?(row-stride)[x-channels]:0;
            int da=std::abs(b-c), db=std::abs(a-c), dc=std::abs(a+b-2*c);
            int paeth=(da<=db && da<=dc)?a:(db<=dc?b:c);
            row[x]=uint8_t(row[x]+(mode==0?0:mode==1?a:mode==2?b:mode==3?(a+b)/2:paeth));
        }
        for(unsigned x=0;x<w;++x) {
            auto pixel=row+x*channels;
            int alpha=(type==6 || type==4)?pixel[channels-1]:255;
            if(type==3 && size_t(3*pixel[0]+2)>=palette.size()) return false;
            for (int k=0;k<3;++k) {
                int v=type==3?palette[3*pixel[0]+k]:pixel[channels<3?0:k];
                out.payload+=char((alpha*v+255*(255-alpha))/255);
            }
        }
    }
    return true;
}
std::string stream(const std::string& bytes,const std::string& meta={}) {
    return "<< "+meta+" /Length "+std::to_string(bytes.size())+" >>\nstream\n"+bytes+"\nendstream";
}
// The layout and PDF content streams use the same compact, 1-based character
// IDs. Each ID maps independently to a glyph for display and UTF-16 for copy.
template<class Visitor>
void unicode_scalars(std::wstring_view text,Visitor visit) {
    for (size_t i=0;i<text.size();++i) {
        uint32_t c=text[i];
        if constexpr (sizeof(wchar_t)==2) {
            if (c>=0xd800 && c<=0xdbff && i+1<text.size()) {
                const uint32_t low=text[i+1];
                if (low>=0xdc00 && low<=0xdfff) {
                    c=0x10000+((c-0xd800)<<10)+(low-0xdc00);
                    ++i;
                }
            }
        }
        if (c>0x10ffff || (c>=0xd800 && c<=0xdfff)) c=0xfffd;
        if (c!='\r') visit(c=='\t' ? uint32_t(' ') : c);
    }
}

void append_hex16(std::string& out,uint32_t value) {
    for (int i=12;i>=0;i-=4) out+="0123456789ABCDEF"[(value>>i)&15];
}

// The EmbeddedFiles name tree is passive. No actions, scripts, automatic
// playback, platform paths or RichMedia activation dictionaries are emitted.
bool add_pdf_attachments(const std::vector<EmbeddedMedia>& media,
                         std::vector<std::string>& objects, std::string* error) {
    if (media.empty()) return true;
    if (media.size()>128) return fail(error,"PDF 视频附件最多支持 128 项。");
    size_t remaining=media_preview_budget;
    std::map<std::string,std::string> names;
    for (const auto& file:media) {
        if (file.data.empty()) return fail(error,"无法保存未提取的媒体或 PDF 附件，请保留原件。");
        if (file.data.size()>remaining) return fail(error,"PDF 视频附件总大小超过 32 MiB。");
        std::string_view bytes(reinterpret_cast<const char*>(file.data.data()),file.data.size());
        const auto type=media_type(bytes);
        if ((type!="video/mp4" && type!="video/webm") || (!file.mime.empty() && file.mime!=type))
            return fail(error,"PDF 仅支持内容匹配的 MP4 或 WebM 视频附件。");
        remaining-=file.data.size();
        const std::string ext=type=="video/mp4" ? ".mp4" : ".webm";
        const std::string fallback="video-"+std::to_string(names.size()+1)+ext;
        std::string name=file.name.substr(file.name.find_last_of("/\\")+1);
        if (name.empty() || name.size()>512) name=fallback;
        if (lowercase_ext_utf8(name)!=ext) name+=ext;
        const auto prefix=name.substr(0,name.size()-ext.size());
        std::string key;
        for (int copy=1;;++copy) {
            if (copy>1) name=prefix+" ("+std::to_string(copy)+")"+ext;
            key="<FEFF";
            unicode_scalars(utf8_to_wide(name),[&](uint32_t c) {
                if (c<32) return;
                if (c>0xffff) {
                    c-=0x10000;
                    append_hex16(key,0xd800+(c>>10));
                    c=0xdc00+(c&1023);
                }
                append_hex16(key,c);
            });
            key+='>';
            if (!names.count(key)) break;
        }
        auto& embedded=objects.emplace_back("<< /Type /EmbeddedFile /Subtype /video#2F"+ext.substr(1)+
            " /Params << /Size "+std::to_string(bytes.size())+" >> /Length "+std::to_string(bytes.size())+" >>\nstream\n");
        embedded.append(bytes);
        embedded+="\nendstream";
        const auto ref=std::to_string(objects.size())+" 0 R";
        objects.push_back("<< /Type /Filespec /F ("+fallback+") /UF "+key+" /EF << /F "+ref+" /UF "+ref+" >> >>");
        names[key]=std::to_string(objects.size())+" 0 R";
    }
    std::string catalog="<< /Type /Catalog /Pages 2 0 R /Names << /EmbeddedFiles << /Names [";
    for (auto& [key,ref]:names) catalog+=key+" "+ref+" ";
    objects[0]=catalog+"] >> >> >>";
    return true;
}

struct PdfText {
    std::unordered_map<uint32_t,size_t> ids;
    std::vector<uint32_t> scalars;
    PdfFontSubset subset;

    void collect(const Paragraph& p) {
        auto add=[&](std::wstring_view s) {
            unicode_scalars(s,[&](uint32_t cp) {
                if (cp!='\n' && ids.emplace(cp,scalars.size()+1).second) scalars.push_back(cp);
            });
        };
        if (p.list_type==2) add(L"0123456789. ");
        if (p.list_type==1) add(L"• ");
        for (const auto& r:p.runs) if (!r.is_image && !r.is_page_break) add(r.text);
    }

    // PDF readers need a UTF-16BE mapping even for code points outside the BMP.
    std::string to_unicode() const {
        std::string s="/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n"
            "/CIDSystemInfo << /Registry (Adobe) /Ordering (UCS) /Supplement 0 >> def\n"
            "/CMapName /Oaiof-UCS def\n/CMapType 2 def\n1 begincodespacerange\n"
            "<0000> <FFFF>\nendcodespacerange\n";
        for (size_t i=0;i<scalars.size();) {
            const size_t n=std::min<size_t>(100,scalars.size()-i);
            s+=std::to_string(n)+" beginbfchar\n";
            for (size_t j=0;j<n;++j,++i) {
                s+='<';
                append_hex16(s,static_cast<uint32_t>(i+1));
                s+="> <";
                uint32_t c=scalars[i];
                if (c>0xffff) {
                    c-=0x10000;
                    append_hex16(s,0xd800+(c>>10));
                    c=0xdc00+(c&1023);
                }
                append_hex16(s,c);
                s+=">\n";
            }
            s+="endbfchar\n";
        }
        return s+"endcmap\nCMapName currentdict /CMap defineresource pop\nend end\n";
    }

    bool prepare(const DocumentModel& model,std::vector<std::string>& objects,std::string* err) {
        using std::to_string;
        for (const auto& b:model.blocks) {
            if (b.kind==DocBlock::Kind::Paragraph) collect(b.paragraph);
            else for (const auto& row:b.table.rows)
                for (const auto& cell:row.cells)
                    for (const auto& p:cell.paragraphs) collect(p);
        }
        if (scalars.empty()) return true;
        if (scalars.size()>65535) return fail(err,"PDF 使用了超过 65535 种字符，请拆分文档。");
        auto font=bundled_pdf_font();
        if (font.empty()) return fail(err,"无法载入内置中文字体，已取消 PDF 导出。");
        if (!subset_pdf_font(font,scalars,subset,err)) return false;

        auto& f=subset;
        // Prefix the subset name so merged documents can distinguish their fonts.
        auto hash=crc32(reinterpret_cast<const uint8_t*>(f.ttf.data()),f.ttf.size());
        std::string name="/";
        for (int i=0;i<6;++i) { name+=char('A'+hash%26); hash/=26; }
        name+="+OaiofSans";
        std::string mapping(2,'\0'),widths;
        for (size_t i=0;i<scalars.size();++i) {
            mapping+=char(f.gids[i]>>8);
            mapping+=char(f.gids[i]&255);
            widths+=to_string(f.widths[i])+" ";
        }
        // Objects 1 and 2 are the catalog and pages. Reserve 3 to 8 for one
        // embedded, document-wide font, before allocating page/image objects.
        objects.push_back("<< /Type /Font /Subtype /Type0 /BaseFont "+name+
            " /Encoding /Identity-H /DescendantFonts [4 0 R] /ToUnicode 5 0 R >>");
        objects.push_back("<< /Type /Font /Subtype /CIDFontType2 /BaseFont "+name+
            " /CIDSystemInfo << /Registry (Adobe) /Ordering (Identity) /Supplement 0 >>"
            " /FontDescriptor 6 0 R /CIDToGIDMap 8 0 R /DW 1000 /W [1 ["+widths+"]] >>");
        objects.push_back(stream(to_unicode()));
        objects.push_back("<< /Type /FontDescriptor /FontName "+name+
            " /Flags 4 /FontBBox ["+to_string(f.x_min)+" "+to_string(f.y_min)+" "+
            to_string(f.x_max)+" "+to_string(f.y_max)+"] /ItalicAngle 0 /Ascent "+
            to_string(f.ascent)+" /Descent "+to_string(f.descent)+
            " /CapHeight 733 /StemV 80 /FontFile2 7 0 R >>");
        objects.push_back(stream(f.ttf,"/Length1 "+to_string(f.ttf.size())));
        objects.push_back(stream(mapping));
        return true;
    }

    std::vector<std::string> wrap(std::wstring_view text,int width,int size) const {
        std::vector<std::string> lines(1);
        int used=0;
        unicode_scalars(text,[&](uint32_t cp) {
            if (cp=='\n') { lines.emplace_back(); used=0; return; }
            const size_t cid=ids.at(cp);
            const int advance=subset.widths[cid-1]*size;
            if (used+advance>width*1000 && !lines.back().empty()) {
                lines.emplace_back();
                used=0;
            }
            append_hex16(lines.back(),static_cast<uint32_t>(cid));
            used+=advance;
        });
        return lines;
    }
};
} // namespace

bool read_pdf(const std::string& path,DocumentModel& model,std::string* error) {
#ifdef OAIOF_HAS_PDFIUM
    static std::mutex lock;
    std::scoped_lock guard(lock);
    struct Library {
        Library() { FPDF_InitLibrary(); }
        ~Library() { FPDF_DestroyLibrary(); }
    };
    static Library library;
    std::ifstream input(filename(path),std::ios::binary|std::ios::ate);
    if (!input) return fail(error,"无法打开 PDF");
    auto size=input.tellg();
    if (size<=0 || size>256*1024*1024) return fail(error,"PDF 为空或超过 256 MiB，请拆分后再打开。");
    std::string bytes(static_cast<size_t>(size),'\0');
    input.seekg(0);
    if (!input.read(bytes.data(),size)) return fail(error,"PDF 读取不完整。");
    ScopedFPDFDocument doc(FPDF_LoadMemDocument64(bytes.data(),bytes.size(),nullptr));
    if (!doc) return fail(error,"PDF 无法读取，请检查文件或密码保护。");
    int count=FPDF_GetPageCount(doc.get());
    if (count<=0) return fail(error,"PDF 没有可读取的页面");
    DocumentModel result;
    PdfImages images{doc.get()};
    PdfAttachments attachments{result.media,{}};
    if (!attachments.catalog(doc.get())) return fail(error,"PDF 附件过多，请拆分后再打开。");
    for (int i=0;i<count;++i) {
        ScopedFPDFPage page(FPDF_LoadPage(doc.get(),i));
        if (!page) return fail(error,"PDF 页面加载失败");
        if (!attachments.page(page.get(),i+1)) return fail(error,"PDF 批注或附件过多，请拆分后再打开。");
        ScopedFPDFTextPage text(FPDFText_LoadPage(page.get()));
        std::wstring line;
        std::vector<PageItem> lines;
        int first=0;
        auto flush=[&] {
            if (line.empty()) return;
            auto& item=lines.emplace_back();
            auto& r=item.block.paragraph.runs.emplace_back();
            r.text.swap(line);
            double x=0,y=0;
            if (FPDFText_GetCharOrigin(text.get(),first,&x,&y)) position(page.get(),x,y,item);
        };
        if (text) {
            int n=FPDFText_CountChars(text.get());
            for (int j=0;j<n;++j) {
                auto c=FPDFText_GetUnicode(text.get(),j);
                if (c==10 || c==13) { flush(); continue; }
                if (!c || c>0x10ffff) continue;
                if (line.empty()) first=j;
                if constexpr (sizeof(wchar_t)==2) {
                    if (c>65535) { c-=65536; line+=wchar_t(0xd800+(c>>10)); c=0xdc00+(c&1023); }
                }
                line+=wchar_t(c);
            }
            flush();
        }
        const auto start=result.blocks.size();
        if (lines.empty()) {
            TextRun r; r.is_image=true;
            if (!page_image(page.get(),r.image,images.left))
                return fail(error,"无法渲染 PDF 图像页，或图像超过 128 MiB 总限制，请拆分后再打开。");
            images.left-=r.image.data.size();
            result.blocks.emplace_back().paragraph.runs.push_back(std::move(r));
        } else {
            std::vector<PageItem> pictures;
            if (!images.collect(page.get(),pictures))
                return fail(error,"第 "+std::to_string(i+1)+" 页图片无法解码或超出资源限制，已停止导入，避免丢失图片。");
            // Never reorder the text stream. Insert image occurrences between
            // the nearest lines, retaining multiple uses of one image resource.
            std::stable_sort(pictures.begin(),pictures.end(),[](const PageItem& a,const PageItem& b) {
                return a.top==b.top ? a.left<b.left : a.top<b.top;
            });
            auto image=pictures.begin();
            for (auto& row:lines) {
                while (image!=pictures.end() && image->top<=row.top)
                    result.blocks.push_back(std::move((image++)->block));
                result.blocks.push_back(std::move(row.block));
            }
            for (;image!=pictures.end();++image) result.blocks.push_back(std::move(image->block));
        }
        result.blocks[start].paragraph.page_break_before=i>0;
    }
    model=std::move(result);
    return true;
#else
    return fail(error,"此构建未启用 PDFium，无法读取 PDF。");
#endif
}

bool write_portable_pdf(const DocumentModel& model,const std::string& path,std::string* err) {
    using std::to_string;
    std::vector<std::string> objects{"<< /Type /Catalog /Pages 2 0 R >>", ""};
    PdfText text;
    if (!text.prepare(model,objects,err)) return false;
    if (!add_pdf_attachments(model.media,objects,err)) return false;
    const std::string fontResources=text.scalars.empty() ? "" : "/Font << /F1 3 0 R >> ";
    std::string content,resources,kids;
    int pageCount=0, y=790;
    auto add=[&](std::string obj){ objects.push_back(std::move(obj));return to_string(objects.size())+" 0 R"; };
    auto finish=[&] {
        auto ref=add(stream(content));
        kids+=add("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Contents "+ref+
            " /Resources << "+fontResources+"/XObject << "+resources+" >> >> >>")+" ";
        ++pageCount;
        resources.clear(); content.clear(); y=790;
    };
    auto ensure=[&](int h){ if(y-h<42 && !content.empty()) finish(); };
    auto draw=[&](const std::string& encoded,int x,int top,int pt) {
        if (encoded.empty()) return;
        content+="BT /F1 "+to_string(pt)+" Tf "+to_string(x)+" "+to_string(top-pt)+" Td <"+encoded+"> Tj ET\n";
    };
    auto picture=[&](const EmbeddedImage& img) {
        Raster pixels;
        if(!read_image(img.data,pixels)) return fail(err,"此图片无法嵌入 PDF，请使用普通 8 位 PNG 或 JPEG。");
        const auto name="Im"+to_string(objects.size());
        double width=img.width_twips>0?img.width_twips/20.:pixels.width*.75;
        double height=img.height_twips>0?img.height_twips/20.:width*pixels.height/pixels.width;
        const double scale=std::min({1.,495./width,734./height});
        int w=std::max(1,int(width*scale)),h=std::max(1,int(height*scale));
        ensure(h+5);
        resources+=" /"+name+" "+add(stream(pixels.payload,"/Type /XObject /Subtype /Image /Width "+
            to_string(pixels.width)+" /Height "+to_string(pixels.height)+" /ColorSpace "+pixels.color+
            " /BitsPerComponent 8 "+pixels.filter));
        y-=h;
        content+="q "+to_string(w)+" 0 0 "+to_string(h)+" 50 "+to_string(y)+" cm /"+name+" Do Q\n";
        y-=5;
        return true;
    };
    unsigned ordinal=0;
    for(const auto& block:model.blocks) {
        if (block.kind==DocBlock::Kind::Paragraph) {
            const auto& p=block.paragraph;
            if (p.page_break_before && !content.empty()) finish();
            const int size=p.heading_level?std::max(14,24-2*p.heading_level):
                (p.runs.empty()?12:std::clamp(int(p.runs[0].font_size_pt),7,48));
            std::wstring line;
            if (p.list_type==2) line=std::to_wstring(++ordinal)+L". ";
            else { ordinal=0; if(p.list_type==1) line=L"• "; }
            auto flush=[&] {
                for (auto& s:text.wrap(line,495,size)) {
                    ensure(size+5);
                    draw(s,50,y,size);
                    y-=size+5;
                }
                line.clear();
            };
            for (const auto& r:p.runs) {
                if (r.is_page_break||r.is_image) {
                    if (!line.empty()) flush();
                    if (r.is_page_break) finish();
                    else if (!picture(r.image)) return false;
                } else line+=r.text;
            }
            if (!line.empty()||p.runs.empty()) flush();
            y-=2;
        } else {
            for (const auto& row:block.table.rows) {
                // Wide worksheets are split horizontally into readable bands.
                for (size_t start=0;start<row.cells.size();start+=10) {
                    int n=int(std::min<size_t>(row.cells.size()-start,10));
                    int width=495/n;
                    std::vector<std::vector<std::string>> cells;
                    std::vector<const EmbeddedImage*> images;
                    size_t height=1;
                    for(int i=0;i<n;++i) {
                        std::wstring s;
                        for (auto& para:row.cells[start+i].paragraphs) {
                            if(!s.empty()) s+=L'\n';
                            for (auto& run:para.runs) {
                                if (run.is_image) images.push_back(&run.image);
                                else s+=run.text;
                            }
                        }
                        cells.push_back(text.wrap(s,width-8,10));
                        height=std::max(height,cells.back().size());
                    }
                    for(size_t j=0;j<height;++j) {
                        ensure(16);
                        for(int i=0;i<n;++i) {
                            int x=50+i*width;
                            content+="q 0.7 G "+to_string(x)+" "+to_string(y-16)+" "+to_string(width)+" 16 re S Q\n";
                            if (j<cells[i].size()) draw(cells[i][j],x+4,y-2,10);
                        }
                        y-=16;
                    }
                    for(auto img:images) if(!picture(*img)) return false;
                }
            }
            y-=5;
        }
    }
    if(!content.empty()||!pageCount) finish();
    objects[1]="<< /Type /Pages /Kids ["+kids+"] /Count "+to_string(pageCount)+" >>";
    std::ofstream output(filename(path),std::ios::binary);
    output.imbue(std::locale::classic());
    output<<"%PDF-1.7\n%\xE2\xE3\xCF\xD3\n";
    std::vector<std::streamoff> offsets;
    for(size_t i=0;i<objects.size();++i) {
        offsets.push_back(output.tellp());
        output<<i+1<<" 0 obj\n"<<objects[i]<<"\nendobj\n";
    }
    auto xref=output.tellp();
    output<<"xref\n0 "<<objects.size()+1<<"\n0000000000 65535 f \n";
    for(auto n:offsets) output<<std::setfill('0')<<std::setw(10)<<n<<" 00000 n \n";
    output<<"trailer\n<< /Size "<<objects.size()+1<<" /Root 1 0 R >>\nstartxref\n"<<xref<<"\n%%EOF\n";
    output.close();
    return bool(output)||fail(err,"写入 PDF 失败");
}
} // namespace oaiof
