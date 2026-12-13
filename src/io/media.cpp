#include "io/media.hpp"
#include "io/converter.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string_view>

namespace oaiof {
namespace {
using View = std::string_view;
constexpr uint32_t end_of_chain = 0xfffffffeu;

uint16_t u16(View v, size_t n) {
    return uint8_t(v[n]) | (uint16_t(uint8_t(v[n+1])) << 8);
}
uint32_t u32(View v, size_t n) {
    return u16(v,n) | (uint32_t(u16(v,n+2)) << 16);
}

// Walk only the CFB streams needed for a Package object. No file is written
// and neither the object's class nor any path in its header is invoked.
bool native_stream(View file, std::string& stream) {
    if (file.size() < 512 || !file.starts_with("\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1") ||
        u16(file,28) != 0xfffe || u16(file,32) != 6 || u32(file,56) != 4096) return false;
    const auto shift = u16(file,30);
    if (shift != 9 && shift != 12) return false;
    const size_t size = size_t(1) << shift;
    if (file.size() % size || file.size() < 2*size) return false;
    const size_t count = file.size()/size - 1;
    auto sector = [&](uint32_t id) -> View {
        return id < count ? file.substr((size_t(id)+1)*size,size) : View{};
    };
    // Header DIFAT entries cover most objects. Larger clips use more sectors.
    const size_t tables = u32(file,44);
    if (!tables || tables > count || tables*size/4 < count) return false;
    std::vector<View> fat;
    std::vector<bool> used(count);
    View ids = file.substr(76,109*4);
    uint32_t next = u32(file,68);
    while (fat.size() < tables) {
        for (size_t i=0; i<ids.size() && fat.size()<tables; i+=4) {
            auto id = u32(ids,i);
            if (id >= count || used[id]) return false;
            used[id] = true;
            fat.push_back(sector(id));
        }
        if (fat.size() == tables) break;
        if (next >= count || used[next]) return false;
        used[next] = true;
        auto list = sector(next);
        ids = list.substr(0,size-4);
        next = u32(list,size-4);
    }
    auto read_chain = [&](uint32_t id, size_t limit, std::string& data) {
        while (id != end_of_chain) {
            if (id >= count || used[id] || data.size() >= limit) return false;
            used[id] = true;
            data.append(sector(id).substr(0,limit-data.size()));
            id = u32(fat[id/(size/4)],(id%(size/4))*4);
        }
        return true;
    };
    std::string directory;
    if (!read_chain(u32(file,48),1024*1024,directory) || directory.empty() || directory[66] != 5)
        return false;
    View entry;
    constexpr View name = "\1Ole10Native";
    for (size_t i=128; i+128<=directory.size(); i+=128) {
        auto d = View(directory).substr(i,128);
        if (d[66]!=2 || u16(d,64)!=(name.size()+1)*2) continue;
        size_t j=0;
        while (j<name.size() && u16(d,2*j)==uint8_t(name[j])) ++j;
        if (j==name.size()) { entry=d; break; }
    }
    if (entry.empty() || u32(entry,124)) return false;
    const auto len = u32(entry,120);
    auto start = u32(entry,116);
    if (len < 10 || len > file.size()) return false;
    if (len >= 4096) return read_chain(start,len,stream) && stream.size()==len;

    // Small native streams occupy 64-byte sectors in the root mini stream.
    std::string mini_fat, root;
    const size_t root_size = u32(directory,120);
    if (!root_size || root_size > file.size() || !read_chain(u32(file,60),file.size(),mini_fat) ||
        !read_chain(u32(directory,116),root_size,root) || root.size()!=root_size) return false;
    std::vector<bool> seen(root.size()/64);
    while (start != end_of_chain) {
        if (stream.size()>=len || start>=seen.size() || seen[start] || start>=mini_fat.size()/4) return false;
        seen[start]=true;
        stream.append(root,start*64,std::min<size_t>(64,len-stream.size()));
        start=u32(mini_fat,start*4);
    }
    return stream.size()==len;
}

View basename(View path) {
    const auto at=path.find_last_of("/\\");
    return at==View::npos ? path : path.substr(at+1);
}

bool unpack_native(View& data, std::string& name) {
    if (data.size()<10 || u32(data,0)>data.size()-4 || u16(data,4)!=2) return false;
    data = data.substr(4,u32(data,0));
    size_t pos=2;
    auto string_field=[&](View& field){
        auto end=data.find('\0',pos);
        if (end==View::npos || end-pos>32768) return false;
        field=data.substr(pos,end-pos);
        pos=end+1;
        return true;
    };
    View label, path;
    if (!string_field(label) || !string_field(path) || data.size()-pos<8) return false;
    pos+=4; // flags and reserved word
    auto command_size=u32(data,pos);
    pos+=4;
    if (command_size>data.size()-pos) return false;
    pos+=command_size;
    if (data.size()-pos<4) return false;
    auto size=u32(data,pos);
    pos+=4;
    if (!size || size>data.size()-pos) return false;
    // The label may be in an unknown legacy code page. Keep a valid fallback.
    label=basename(label);
    if (!label.empty() && label.size()<=255 &&
        std::all_of(label.begin(),label.end(),[](unsigned char c){return c>=32 && c<127;})) name=label;
    data=data.substr(pos,size);
    return true;
}

} // namespace

std::string media_type(std::string_view data) {
    if (data.starts_with("\x89PNG\r\n\x1a\n")) return "image/png";
    if (data.starts_with("\xff\xd8\xff")) return "image/jpeg";
    if (data.starts_with("GIF89a") || data.starts_with("GIF87a")) return "image/gif";
    if (data.size()>=12 && data.starts_with("RIFF") && data.substr(8,4)=="WEBP") return "image/webp";
    if (data.size()>=12 && data.substr(4,4)=="ftyp") {
        auto brand=data.substr(8,4);
        if (brand=="isom" || brand.starts_with("iso") || brand.starts_with("mp4") ||
            brand=="MSNV" || brand=="avc1" || brand=="M4V " || brand=="dash") return "video/mp4";
    }
    if (data.starts_with("\x1a\x45\xdf\xa3") && data.substr(0,256).find("webm")!=View::npos)
        return "video/webm";
    return {};
}

// Some legacy filters discard Package objects even when the original OLE
// container still has the video. Only recover a document-wide preview here:
// the original BIFF sheet/shape coordinates aren't available in the new file.
bool read_legacy_video(const std::string& path, EmbeddedMedia& out) {
    const auto ext=lowercase_ext_utf8(path);
    if (ext!=".xls" && ext!=".doc" && ext!=".ppt") return false;
    std::ifstream file(std::filesystem::path(std::u8string(path.begin(),path.end())),
                       std::ios::binary | std::ios::ate);
    if (!file || file.tellg()<512 || file.tellg()>std::streamoff(media_preview_budget)) return false;
    std::string raw(static_cast<size_t>(file.tellg()),'\0'), native;
    file.seekg(0);
    if (!file.read(raw.data(),raw.size()) || !native_stream(raw,native)) return false;
    View data=native;
    std::string name="视频附件";
    if (!unpack_native(data,name)) return false;
    auto mime=media_type(data);
    if (!mime.starts_with("video/")) return false;
    out={name,mime,{data.begin(),data.end()},"来自旧版原件，另存新版 Office 格式可能丢失该视频。"};
    return true;
}

bool read_package_media(const ZipReader& zip, const std::string& part,
                        EmbeddedMedia& out, size_t& remaining) {
    out={};
    out.name=std::string(basename(part));
    auto failed=[&](const char* message){out.note=message; return false;};
    const auto bytes=zip.entry_size(part);
    if (!bytes) return failed("找不到嵌入的媒体文件");
    if (bytes>remaining) return failed("超过文档媒体预览大小限制");
    remaining-=bytes;
    std::string raw, native;
    if (!zip.read_entry(part,raw) || raw.size()!=bytes) return failed("无法读取嵌入的媒体文件");
    View data=raw;
    if (data.starts_with("\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1")) {
        if (!native_stream(data,native)) return failed("此嵌入对象不能预览");
        data=native;
        if (!unpack_native(data,out.name)) return failed("无法读取嵌入的文件包");
    }
    out.mime=media_type(data);
    if (out.mime.empty()) return failed("暂不支持此媒体格式");
    out.data.assign(data.begin(),data.end());
    return true;
}

} // namespace oaiof
