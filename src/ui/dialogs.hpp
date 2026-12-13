#pragma once

#include <windows.h>
#include <functional>
#include <string>

namespace oaiof {

struct DocumentModel;

class FindReplaceDialog {
public:
    using EditorProvider = std::function<HWND()>;

    explicit FindReplaceDialog(EditorProvider provider);
    ~FindReplaceDialog();

    void show(HWND parent);
    HWND hwnd() const { return hwnd_; }

private:
    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT handle_message(UINT msg, WPARAM wp, LPARAM lp);

    void create_controls();
    bool find_next(bool wrap = true);
    void replace_one();
    void replace_all();

    EditorProvider provider_;
    HWND hwnd_ = nullptr;
    HFONT ui_font_ = nullptr;
    HWND edit_find_ = nullptr;
    HWND edit_replace_ = nullptr;
    HWND chk_case_ = nullptr;
    HWND lbl_status_ = nullptr;
};

struct ActiveDocumentInfo {
    HWND editor_hwnd = nullptr;
    std::wstring title;
    std::wstring path;
    const DocumentModel* cached_model = nullptr;
    bool edited_since_load = true;
};

// The classic editor presents text, even for files containing several sheets
// or slides. These types must be exported to a different file.
bool classic_can_update(const std::wstring& path);
bool save_classic_document(const ActiveDocumentInfo& active, const std::wstring& destination, std::string& error);

inline constexpr wchar_t kClassicOpenFilter[] =
    L"所有支持的文档\0*.docx;*.xlsx;*.pptx;*.pdf;*.csv;*.tsv;*.rtf;*.html;*.htm;*.md;*.markdown;*.txt;"
    L"*.docm;*.dotx;*.dotm;*.xlsm;*.xltx;*.xltm;*.pptm;*.potx;*.potm;*.ppsx;*.ppsm;"
    L"*.doc;*.dot;*.odt;*.ott;*.fodt;*.wps;*.wpd;*.sxw;*.abw;*.xls;*.xlsb;*.xlt;*.ods;*.ots;*.fods;"
    L"*.et;*.dbf;*.dif;*.slk;*.sxc;*.ppt;*.pot;*.pps;*.odp;*.otp;*.fodp;*.dps;*.sxi\0"
    L"Word 与文本\0*.docx;*.doc;*.docm;*.dot;*.dotm;*.dotx;*.odt;*.rtf;*.html;*.htm;*.md;*.markdown;*.txt\0"
    L"工作簿（导入副本）\0*.xlsx;*.xls;*.xlsb;*.xlsm;*.xlt;*.xltm;*.xltx;*.ods;*.csv;*.tsv\0"
    L"演示文稿（导入副本）\0*.pptx;*.ppt;*.pptm;*.pot;*.potm;*.potx;*.pps;*.ppsx;*.ppsm;*.odp\0"
    L"PDF（导入副本）\0*.pdf\0"
    L"所有文件 (*.*)\0*.*\0";

void show_convert_dialog(
    HWND parent,
    const std::function<ActiveDocumentInfo()>& active_provider);

} // namespace oaiof
