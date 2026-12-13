// Font data is owned by the application, never by an input document.
// Android supplies the same view from its APK assets in oaiof_jni.cpp.
#include <string_view>

#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <fstream>
#include <string>
#elif defined(__linux__)
extern "C" __attribute__((visibility("hidden"))) const char oaiof_font_start[OAIOF_FONT_SIZE];
asm(".pushsection .rodata\n"
    ".balign 4\n"
    ".global oaiof_font_start\n"
    ".hidden oaiof_font_start\n"
    "oaiof_font_start:\n"
    ".incbin \"" OAIOF_FONT_FILE "\"\n"
    ".size oaiof_font_start, . - oaiof_font_start\n"
    ".popsection\n");
#endif

namespace oaiof {
std::string_view bundled_pdf_font() {
#ifdef _WIN32
    HRSRC resource=FindResourceW(nullptr,L"OAIOF_SANS",RT_RCDATA);
    if (!resource) return {};
    auto bytes=static_cast<const char*>(LockResource(LoadResource(nullptr,resource)));
    return bytes ? std::string_view(bytes,SizeofResource(nullptr,resource)) : std::string_view{};
#elif defined(__APPLE__)
    static const std::string data=[]() -> std::string {
        auto url=CFBundleCopyResourceURL(CFBundleGetMainBundle(),CFSTR("OaiofSans"),CFSTR("ttf"),nullptr);
        if (!url) return {};
        UInt8 path[4096];
        bool ok=CFURLGetFileSystemRepresentation(url,true,path,sizeof(path));
        CFRelease(url);
        if (!ok) return {};
        std::ifstream f(reinterpret_cast<const char*>(path),std::ios::binary|std::ios::ate);
        if (!f || f.tellg()<=0) return {};
        std::string bytes(static_cast<size_t>(f.tellg()),'\0');
        f.seekg(0);
        if (!f.read(bytes.data(),static_cast<std::streamsize>(bytes.size()))) return {};
        return bytes;
    }();
    return data;
#else
    return {oaiof_font_start,sizeof(oaiof_font_start)};
#endif
}
} // namespace oaiof
