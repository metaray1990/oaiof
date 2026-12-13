#include "io/converter.hpp"
#include "io/office_formats.hpp"
#include "io/media.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#elif defined(__linux__) && !defined(__ANDROID__)
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include <signal.h>
extern char** environ;
#endif

namespace oaiof {
namespace {
namespace fs = std::filesystem;
fs::path path8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
std::string str8(const fs::path& p) {
    auto u = p.u8string();
    return {u.begin(), u.end()};
}
bool fail(std::string* e, const std::string& s) { if (e) *e = s; return false; }
bool one_of(const std::string& ext, std::string_view list) {
    return !ext.empty() && list.find(" " + ext + " ") != std::string_view::npos;
}
bool native_grid(const std::string& e) { return one_of(e, " .xlsx .csv .tsv .pptx "); }
bool text_format(const std::string& e) { return one_of(e, " .docx .rtf .md .markdown .txt .html .htm "); }
// The input suffix is distinct from the working format. Macro and template
// packages are read only. Never copy their parts into an ordinary OOXML file.
std::string package(const std::string& e) {
    if (one_of(e, " .docm .dotm .dotx ")) return ".docx";
    if (one_of(e, " .xlsm .xltm .xltx ")) return ".xlsx";
    if (one_of(e, " .pptm .potm .potx .ppsx .ppsm ")) return ".pptx";
    return {};
}
std::string bridge(const std::string& e) {
    if (one_of(e, " .doc .dot .odt .ott .fodt .wps .wpd .sxw .abw ")) return ".docx";
    if (one_of(e, " .xls .xlsb .xlt .ods .ots .fods .et .dbf .dif .slk .sxc ")) return ".xlsx";
    if (one_of(e, " .ppt .pot .pps .odp .otp .fodp .dps .sxi ")) return ".pptx";
    return {};
}
bool writable(const std::string& e) {
    return native_grid(e) || text_format(e) || one_of(e," .pdf .doc .xls .ppt .odt .ods .odp .fodt .fods .fodp ");
}
bool same_file(const std::string& a, const std::string& b) {
    if (a.empty() || b.empty()) return false;
    std::error_code ec;
    return a == b || fs::equivalent(path8(a), path8(b), ec);
}

struct Scratch {
    fs::path dir;
    explicit Scratch(const fs::path& parent = fs::temp_directory_path()) {
        static std::atomic_uint serial{0};
        fs::create_directories(parent);
        for (int i=0; i<32; ++i) {
            auto name = ".oaiof-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())
                                  + "-" + std::to_string(serial++);
            if (fs::create_directory(parent / name)) { dir = parent / name; return; }
        }
        throw std::runtime_error("无法创建转换临时目录");
    }
    Scratch(const Scratch&) = delete;
    ~Scratch() { std::error_code ec; fs::remove_all(dir,ec); }
};

bool replace_file(const fs::path& tmp, const fs::path& dst, std::string* e) {
#ifdef _WIN32
    if (!MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return fail(e,"无法替换文件，请检查写入权限或文件占用（" + std::to_string(GetLastError()) + "）");
#else
    fs::rename(tmp,dst);
#endif
    return true;
}
template<class Writer>
bool atomic_save(const std::string& dest, std::string* e, Writer writer) {
    try {
        const auto dst = fs::absolute(path8(dest));
        Scratch temp(dst.parent_path());
        const auto file = temp.dir / ("content" + lowercase_ext_utf8(dest));
        if (!writer(str8(file))) return false;
        if (!fs::is_regular_file(file)) return fail(e, "未生成有效的输出文件");
        if (fs::exists(dst)) {
            if (!fs::is_regular_file(dst) || fs::is_symlink(dst)) return fail(e,"请选择普通文件作为保存目标");
            const auto backup = temp.dir / "backup";
            fs::copy_file(dst,backup);
#ifndef _WIN32
            fs::permissions(file,fs::status(dst).permissions());
#endif
            fs::path previous = dst;
            previous += ".oaiof.bak";
            if (!replace_file(backup,previous,e)) return false;
        }
        return replace_file(file,dst,e);
    } catch (const std::exception& ex) { return fail(e,ex.what()); }
}

#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
std::string file_uri(const fs::path& p) {
    std::string result = "file://";
#ifdef _WIN32
    result += "/";
#endif
    auto uri = p.generic_u8string();
    constexpr auto hex = "0123456789ABCDEF";
    for (unsigned char c : uri) {
        if (std::isalnum(c) || c=='-' || c=='/' || c=='.' || c=='_' || c==':') result += char(c);
        else { result += '%'; result += hex[c >> 4]; result += hex[c & 15]; }
    }
    return result;
}
bool run_office(std::vector<std::string> args) {
#ifdef _WIN32
    std::wstring cmd;
    for (auto& arg : args) {
        if (arg.find('"') != std::string::npos) return false;
        cmd += L"\"" + utf8_to_wide(arg) + L"\" ";
    }
    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, nullptr, &si, &pi)) return false;
    CloseHandle(pi.hThread);
    const auto state = WaitForSingleObject(pi.hProcess,120000);
    if (state==WAIT_TIMEOUT) TerminateProcess(pi.hProcess,1);
    DWORD code=1;
    GetExitCodeProcess(pi.hProcess,&code);
    CloseHandle(pi.hProcess);
    return state==WAIT_OBJECT_0 && code==0;
#else
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    // Keep converter progress out of the MCP protocol.
    posix_spawn_file_actions_addopen(&actions,STDIN_FILENO,"/dev/null",O_RDONLY,0);
    posix_spawn_file_actions_addopen(&actions,STDOUT_FILENO,"/dev/null",O_WRONLY,0);
    pid_t pid;
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr,POSIX_SPAWN_SETPGROUP);
    posix_spawnattr_setpgroup(&attr,0);
    int rc=posix_spawnp(&pid,argv[0],&actions,&attr,argv.data(),environ);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&actions);
    if (rc) return false;
    int status = 0;
    const auto deadline = std::chrono::steady_clock::now()+std::chrono::seconds(120);
    while (std::chrono::steady_clock::now()<deadline) {
        const auto n=waitpid(pid,&status,WNOHANG);
        if (n==pid) return WIFEXITED(status) && WEXITSTATUS(status)==0;
        if (n<0 && errno!=EINTR) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
    }
    // The launcher may still be waiting on its own office process.
    kill(-pid,SIGKILL);
    while (waitpid(pid,&status,0)<0 && errno==EINTR) {}
    return false;
#endif
}
#endif

bool office_convert(const std::string& src, const std::string& dst, std::string* e) {
#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
    Scratch work(fs::absolute(path8(dst)).parent_path());
    const std::string ext=lowercase_ext_utf8(dst);
    const auto input=work.dir/("input"+lowercase_ext_utf8(src));
    fs::copy_file(path8(src),input);
    const auto output=work.dir/("input"+ext);
    std::string exe;
    if (const char* path=std::getenv("OAIOF_SOFFICE")) exe=path;
#ifdef _WIN32
    if (exe.empty()) {
        for (const auto* var : {L"ProgramW6432",L"ProgramFiles",L"ProgramFiles(x86)"}) {
            if (auto* dir=_wgetenv(var)) {
                auto candidate=fs::path(dir)/L"LibreOffice/program/soffice.com";
                if (fs::exists(candidate)) { exe=str8(candidate); break; }
            }
        }
    }
    if (exe.empty()) exe="soffice.exe";
#else
    if (exe.empty()) exe="soffice";
#endif
    const bool ok = run_office({exe,"-env:UserInstallation="+file_uri(work.dir/"profile"),
        "--headless","--nologo","--nodefault","--norestore","--convert-to",ext.substr(1),
        "--outdir",str8(work.dir),str8(input)});
    if (!ok || !fs::exists(output) || fs::file_size(output)==0)
        return fail(e,"转换失败。请确认已安装 LibreOffice、格式受支持，或设置 OAIOF_SOFFICE 指向 soffice。");
    fs::rename(output,path8(dst));
    return true;
#else
    return fail(e,"此格式需要桌面版 LibreOffice，请先转为 DOCX、XLSX 或 PPTX。");
#endif
}

template<class Action>
bool with_native_input(const std::string& path, std::string* e, Action action) {
    try {
        const auto ext=lowercase_ext_utf8(path);
        const auto work_ext=bridge(ext), copy_ext=package(ext);
        if (work_ext.empty() && copy_ext.empty()) return action(path);
#if defined(__ANDROID__) || defined(__APPLE__)
        // The picker has already copied the input to the app's writable cache.
        Scratch temp(fs::absolute(path8(path)).parent_path());
#else
        Scratch temp;
#endif
        const auto file=temp.dir/("converted"+(work_ext.empty()?copy_ext:work_ext));
        if (!work_ext.empty()) {
            if (!office_convert(path,str8(file),e)) return false;
        } else fs::copy_file(path8(path),file);
        return action(str8(file));
    } catch (const std::exception& ex) { return fail(e,ex.what()); }
}

bool parse_sections(const std::string& html, DocumentModel& model) {
    // Preserve page and slide boundaries in conversions to paged formats.
    model={};
    size_t pos=0;
    for (;;) {
        auto section=html.find("<section data-oaiof-",pos);
        if (section==std::string::npos) break;
        pos=section;
        auto begin=html.find('>',pos), end=html.find("</section>",begin);
        if (end==std::string::npos) break;
        DocumentModel page;
        if (!parse_html_string_to_model(html.substr(begin+1,end-begin-1),page)) return false;
        if (!model.blocks.empty() && !page.blocks.empty()) {
            if (page.blocks.front().kind==DocBlock::Kind::Paragraph)
                page.blocks.front().paragraph.page_break_before=true;
        }
        for(auto& b:page.blocks) model.blocks.push_back(std::move(b));
        for(auto& m:page.media) model.media.push_back(std::move(m));
        pos=end+10;
    }
    if (model.blocks.empty()) return parse_html_string_to_model(html,model);
    // PDF attachments are document-wide and follow the last page section.
    if (html.find("data-oaiof-media=",pos)!=std::string::npos) {
        DocumentModel attachments;
        if (!parse_html_string_to_model(html.substr(pos),attachments)) return false;
        for (auto& m:attachments.media) model.media.push_back(std::move(m));
    }
    return true;
}
} // namespace

bool is_readable_extension(const std::wstring& ext) {
    const auto e=wide_to_utf8(ext);
    return writable(e) || !bridge(e).empty() || !package(e).empty();
}
bool is_writable_extension(const std::wstring& ext) { return writable(wide_to_utf8(ext)); }
bool is_office_grid_or_deck(const std::string& path) {
    auto e=lowercase_ext_utf8(path);
    return native_grid(e)||native_grid(bridge(e))||native_grid(package(e));
}

bool write_bytes_atomically(const std::string& dst,const std::string& bytes,std::string* e) {
    return atomic_save(dst,e,[&](const auto& file){
        std::ofstream out(path8(file),std::ios::binary);
        out.write(bytes.data(),static_cast<std::streamsize>(bytes.size()));
        out.close();
        return bool(out)||fail(e,"写入失败");
    });
}

bool load_file_to_model_utf8(const std::string& path, DocumentModel& out, std::string* e) {
    out={};
    return with_native_input(path,e,[&](const std::string& file) {
        const auto ext=lowercase_ext_utf8(file);
        if (native_grid(ext)) {
            std::string html;
            if (!office_to_html(file,html,e) || !parse_sections(html,out)) return false;
        } else if (ext==".pdf") {
            if (!read_pdf(file,out,e)) return false;
        } else if (!load_text_document_utf8(file,out,e)) return false;
        if (file!=path) {
            out.docx_source.reset();
            EmbeddedMedia item;
            if (std::none_of(out.media.begin(),out.media.end(),[](const auto& m){return m.mime.starts_with("video/");})
                && read_legacy_video(path,item)) out.media.push_back(std::move(item));
        }
        out.source_path=path;
        return true;
    });
}
bool load_editable_html(const std::string& path,std::string& html,std::string* e) {
    return with_native_input(path,e,[&](const std::string& file){
        const auto ext=lowercase_ext_utf8(file);
        DocumentModel model;
        if (ext!=".pdf") {
            if (native_grid(ext)) {
                if (!office_to_html(file,html,e)) return false;
            } else {
                if (!load_text_document_utf8(file,model,e)) return false;
                html=model_to_html_body(model);
            }
            EmbeddedMedia item;
            if (file!=path && html.find("<video ")==std::string::npos && read_legacy_video(path,item))
                html+=media_to_html(item);
            return true;
        }
        if (!read_pdf(file,model,e)) return false;
        html.clear();
        int n=0;
        DocumentModel page;
        auto emit=[&]{
            html+="<section data-oaiof-page=\""+std::to_string(++n)+"\">"+model_to_html_body(page)+"</section>";
            page.blocks.clear();
        };
        for (auto& b:model.blocks) {
            if (b.paragraph.page_break_before && !page.blocks.empty()) emit();
            b.paragraph.page_break_before=false;
            page.blocks.push_back(std::move(b));
        }
        emit();
        for (const auto& item:model.media) html+=media_to_html(item);
        return true;
    });
}

namespace {
bool write_document(const DocumentModel* model, const std::string* html, const std::string& source,
                    const std::string& dst, void* handle, std::string* e) {
    const auto ext=lowercase_ext_utf8(dst), from=lowercase_ext_utf8(source);
    if (!writable(ext)) return fail(e,"不支持写入此格式。宏和模板请另存为 DOCX、XLSX 或 PPTX。");
    if (same_file(source,dst)) {
        if (ext==".pdf") return fail(e,"PDF 导入仅用于重排或导出副本，请另存。");
        if (!bridge(ext).empty()) return fail(e,"此格式需转换，请另存副本以保留原件。");
        if (!html && native_grid(ext)) return fail(e,"请使用保留工作表和幻灯片结构的编辑接口。");
    }
    return atomic_save(dst,e,[&](const std::string& file) {
        auto target=bridge(ext);
        auto work=target.empty()?file:str8(path8(file).replace_extension(target));
        if (target.empty()) target=ext;
        if (native_grid(target)) {
            auto original=from==target?source:std::string();
            if (!office_from_html(html?*html:model_to_html_body(*model),original,work,e)) return false;
        } else if (html && (target==".html" || target==".htm") && is_office_grid_or_deck(source)) {
            std::ofstream out(path8(work),std::ios::binary);
            out<<"<!doctype html><meta charset=\"utf-8\"><body>"<<*html<<"</body>";
            out.close();
            if(!out) return fail(e,"无法写入 HTML");
        } else {
            DocumentModel edited;
            if (html) {
                if (!parse_sections(*html,edited)) return fail(e,"无法解析编辑内容");
                if (target==".docx" && from==".docx" && !attach_docx_source(source,edited,e)) return false;
            }
            if (!save_text_document_utf8(html?edited:*model,work,handle,e)) return false;
        }
        return work==file || office_convert(work,file,e);
    });
}
} // namespace
bool save_model_to_file_utf8(const DocumentModel& model,const std::string& path,void* handle,std::string* e) {
    return write_document(&model,nullptr,model.source_path,path,handle,e);
}
bool save_edited_html(const std::string& html,const std::string& src,const std::string& dst,std::string* e) {
    return write_document(nullptr,&html,src,dst,nullptr,e);
}
bool convert_file_utf8(const std::string& src,const std::string& dst,std::string* e) {
    if (same_file(src,dst)) return fail(e,"转换目标不能与原文件相同");
    const auto from=lowercase_ext_utf8(src), to=lowercase_ext_utf8(dst);
    if (!writable(to)) return fail(e,"目标文件格式只读或不受支持");
    if (from==to) {
        return atomic_save(dst,e,[&](const std::string& file){return fs::copy_file(path8(src),path8(file));});
    }
    if ((!bridge(from).empty() && (bridge(from)==to || to==".pdf" || bridge(to)==bridge(from))) ||
        (!bridge(to).empty() && bridge(to)==from)) {
        return atomic_save(dst,e,[&](const auto& file){return office_convert(src,file,e);});
    }
    if (is_office_grid_or_deck(src) || (native_grid(to) && (from==".html" || from==".htm"))) {
        std::string html;
        if (from==".html" || from==".htm") {
            std::ifstream in(path8(src),std::ios::binary);
            if (!in) return fail(e,"无法读取 HTML");
            html.assign(std::istreambuf_iterator<char>(in),{});
        } else if (!load_editable_html(src,html,e)) return false;
        return save_edited_html(html,src,dst,e);
    }
    DocumentModel model;
    return load_file_to_model_utf8(src,model,e) && save_model_to_file_utf8(model,dst,nullptr,e);
}
} // namespace oaiof
