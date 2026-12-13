#include "ui/dialogs.hpp"

#include <commctrl.h>
#include <commdlg.h>
#include <richedit.h>
#include <cwctype>
#include <filesystem>
#include <iterator>
#include <vector>

#include "core/document_model.hpp"
#include "io/converter.hpp"
#include "ui/resource_ids.hpp"
#include "ui/richedit_bridge.hpp"

namespace oaiof {

namespace {

HFONT create_dialog_ui_font() {
    return CreateFontW(
        -15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei");
}

std::wstring get_window_text_str(HWND hwnd) {
    int len = GetWindowTextLengthW(hwnd);
    if (len <= 0) return {};
    std::wstring s(static_cast<size_t>(len + 1), L'\0');
    int got = GetWindowTextW(hwnd, s.data(), len + 1);
    s.resize(static_cast<size_t>(got > 0 ? got : 0));
    return s;
}

bool equals_ignore_case(const std::wstring& a, const std::wstring& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::towlower(a[i]) != std::towlower(b[i])) return false;
    }
    return true;
}

std::wstring replace_extension(const std::wstring& path, const std::wstring& ext) {
    if (path.empty()) return {};
    size_t slash = path.find_last_of(L"\\/");
    size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) {
        return path + ext;
    }
    return path.substr(0, dot) + ext;
}

bool same_path(const std::wstring& a, const std::wstring& b) {
    std::error_code ec;
    return !a.empty() && (equals_ignore_case(a, b) || std::filesystem::equivalent(a, b, ec));
}

std::wstring suggested_conversion(const std::wstring& path, const std::wstring& ext) {
    return replace_extension(path, lowercase_ext(path) == ext ? L" - 副本" + ext : ext);
}

} // namespace

bool classic_can_update(const std::wstring& path) {
    const auto ext = lowercase_ext(path);
    return ext == L".docx" || ext == L".rtf" || ext == L".txt" || ext == L".md" ||
           ext == L".markdown" || ext == L".html" || ext == L".htm";
}

bool save_classic_document(const ActiveDocumentInfo& active, const std::wstring& destination, std::string& error) {
    const auto target = lowercase_ext(destination);
    const auto from = lowercase_ext(active.path);
    const bool same = same_path(active.path, destination);
    if (same && !classic_can_update(active.path)) {
        error = "经典编辑器仅导入该文件的内容。请另存副本以保留原始结构。";
        return false;
    }
    if (active.cached_model && !active.edited_since_load && !active.path.empty()) {
        if (same && GetFileAttributesW(active.path.c_str()) != INVALID_FILE_ATTRIBUTES) return true;
        if (target == from || is_office_grid_or_deck(wide_to_utf8(active.path)))
            return convert_file(active.path, destination, &error);
    }
    if (target == L".rtf" && (!active.cached_model || active.edited_since_load)) {
        std::string bytes;
        if (!stream_out_rtf_from_richedit(active.editor_hwnd, bytes)) {
            error = "无法读取编辑器中的 RTF 内容。原文件已保留。";
            return false;
        }
        return write_bytes_atomically(wide_to_utf8(destination), bytes, &error);
    }
    if (active.cached_model && !active.edited_since_load)
        return save_model_to_file(*active.cached_model, destination, active.editor_hwnd, &error);

    auto model = extract_model_from_richedit(active.editor_hwnd);
    model.source_path = wide_to_utf8(active.path);
    if (target == L".docx" && from == L".docx") {
        // RichEdit exposes objects and tables as text in this extraction path.
        // Reject ambiguous edits instead of deleting them from the Word package.
        if (active.cached_model && (active.cached_model->image_count() || active.cached_model->table_count())) {
            error = "此 Word 文档含图片或表格。请使用 WebView 编辑，或另存为 RTF 副本。";
            return false;
        }
        // RichEdit has no HTML block IDs. For appended paragraphs, preserve
        // the existing IDs only if the preceding text still matches.
        if (active.cached_model && model.blocks.size() > active.cached_model->blocks.size()) {
            auto text = [](const Paragraph& p) {
                std::wstring result;
                for (const auto& run : p.runs) result += run.text;
                return result;
            };
            for (size_t i = 0; i < active.cached_model->blocks.size(); ++i) {
                const auto& old = active.cached_model->blocks[i];
                if (text(old.paragraph) != text(model.blocks[i].paragraph)) {
                    error = "无法对应原 Word 段落。请另存为 RTF 副本。";
                    return false;
                }
                model.blocks[i].source_block = old.source_block;
            }
        }
        if (!attach_docx_source(model.source_path, model, &error)) return false;
    }
    return save_model_to_file(model, destination, active.editor_hwnd, &error);
}

// ---------------------------------------------------------------------------
// FindReplaceDialog
// ---------------------------------------------------------------------------
FindReplaceDialog::FindReplaceDialog(EditorProvider provider)
    : provider_(std::move(provider)) {}

FindReplaceDialog::~FindReplaceDialog() {
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (ui_font_) {
        DeleteObject(ui_font_);
        ui_font_ = nullptr;
    }
}

void FindReplaceDialog::show(HWND parent) {
    if (!hwnd_) {
        static bool registered = false;
        HINSTANCE hinst = GetModuleHandleW(nullptr);
        if (!registered) {
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(wc);
            wc.lpfnWndProc = wnd_proc;
            wc.hInstance = hinst;
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
            wc.lpszClassName = L"OaiofFindReplaceClass";
            RegisterClassExW(&wc);
            registered = true;
        }
        ui_font_ = create_dialog_ui_font();
        hwnd_ = CreateWindowExW(
            WS_EX_TOOLWINDOW,
            L"OaiofFindReplaceClass",
            L"查找与替换 - oaiof",
            WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
            CW_USEDEFAULT, CW_USEDEFAULT, 440, 215,
            parent,
            nullptr,
            hinst,
            this);
    }

    // Center over parent if first show
    if (!IsWindowVisible(hwnd_) && parent) {
        RECT pr{}, dr{};
        GetWindowRect(parent, &pr);
        GetWindowRect(hwnd_, &dr);
        int x = pr.left + (pr.right - pr.left - (dr.right - dr.left)) / 2;
        int y = pr.top + (pr.bottom - pr.top - (dr.bottom - dr.top)) / 3;
        SetWindowPos(hwnd_, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    }

    ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
    SetFocus(edit_find_);
}

LRESULT CALLBACK FindReplaceDialog::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    FindReplaceDialog* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = reinterpret_cast<FindReplaceDialog*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<FindReplaceDialog*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) {
        return self->handle_message(msg, wp, lp);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void FindReplaceDialog::create_controls() {
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    auto set_font = [&](HWND h) {
        SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font_), TRUE);
    };

    HWND l1 = CreateWindowExW(0, L"STATIC", L"查找内容:", WS_CHILD | WS_VISIBLE, 16, 18, 74, 22, hwnd_, nullptr, hinst, nullptr);
    edit_find_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                                 96, 15, 314, 26, hwnd_, reinterpret_cast<HMENU>(IDC_FIND_TEXT), hinst, nullptr);

    HWND l2 = CreateWindowExW(0, L"STATIC", L"替换为:", WS_CHILD | WS_VISIBLE, 16, 54, 74, 22, hwnd_, nullptr, hinst, nullptr);
    edit_replace_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                                    96, 51, 314, 26, hwnd_, reinterpret_cast<HMENU>(IDC_REPLACE_TEXT), hinst, nullptr);

    chk_case_ = CreateWindowExW(0, L"BUTTON", L"区分大小写", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                                96, 86, 120, 22, hwnd_, reinterpret_cast<HMENU>(IDC_FIND_CASE), hinst, nullptr);

    HWND b1 = CreateWindowExW(0, L"BUTTON", L"查找下一个", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                              16, 118, 118, 30, hwnd_, reinterpret_cast<HMENU>(IDC_BTN_FIND_NEXT), hinst, nullptr);
    HWND b2 = CreateWindowExW(0, L"BUTTON", L"替换", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                              146, 118, 118, 30, hwnd_, reinterpret_cast<HMENU>(IDC_BTN_REPLACE_ONE), hinst, nullptr);
    HWND b3 = CreateWindowExW(0, L"BUTTON", L"全部替换", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                              276, 118, 134, 30, hwnd_, reinterpret_cast<HMENU>(IDC_BTN_REPLACE_ALL), hinst, nullptr);

    lbl_status_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 16, 156, 394, 20,
                                  hwnd_, reinterpret_cast<HMENU>(IDC_FIND_STATUS), hinst, nullptr);

    for (HWND h : {l1, edit_find_, l2, edit_replace_, chk_case_, b1, b2, b3, lbl_status_}) {
        set_font(h);
    }
}

LRESULT FindReplaceDialog::handle_message(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        create_controls();
        return 0;
    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id == IDC_BTN_FIND_NEXT || id == IDOK) {
            find_next(true);
            return 0;
        }
        if (id == IDC_BTN_REPLACE_ONE) {
            replace_one();
            return 0;
        }
        if (id == IDC_BTN_REPLACE_ALL) {
            replace_all();
            return 0;
        }
        if (id == IDCANCEL) {
            ShowWindow(hwnd_, SW_HIDE);
            return 0;
        }
        break;
    }
    case WM_CLOSE:
        ShowWindow(hwnd_, SW_HIDE);
        return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

bool FindReplaceDialog::find_next(bool wrap) {
    HWND ed = provider_ ? provider_() : nullptr;
    std::wstring needle = get_window_text_str(edit_find_);
    if (!ed || needle.empty()) {
        return false;
    }

    CHARRANGE sel{};
    SendMessageW(ed, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&sel));

    WPARAM flags = FR_DOWN;
    if (SendMessageW(chk_case_, BM_GETCHECK, 0, 0) == BST_CHECKED) {
        flags |= FR_MATCHCASE;
    }

    FINDTEXTEXW ft{};
    ft.chrg.cpMin = sel.cpMax;
    ft.chrg.cpMax = -1;
    ft.lpstrText = needle.c_str();

    LRESULT pos = SendMessageW(ed, EM_FINDTEXTEXW, flags, reinterpret_cast<LPARAM>(&ft));
    if (pos == -1 && wrap && sel.cpMax > 0) {
        ft.chrg.cpMin = 0;
        ft.chrg.cpMax = sel.cpMax;
        pos = SendMessageW(ed, EM_FINDTEXTEXW, flags, reinterpret_cast<LPARAM>(&ft));
    }

    if (pos != -1) {
        SendMessageW(ed, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&ft.chrgText));
        SendMessageW(ed, EM_SCROLLCARET, 0, 0);
        SetWindowTextW(lbl_status_, L"已定位匹配项");
        return true;
    }
    SetWindowTextW(lbl_status_, (L"未找到“" + needle + L"”").c_str());
    return false;
}

void FindReplaceDialog::replace_one() {
    HWND ed = provider_ ? provider_() : nullptr;
    std::wstring needle = get_window_text_str(edit_find_);
    std::wstring repl = get_window_text_str(edit_replace_);
    if (!ed || needle.empty()) return;

    CHARRANGE sel{};
    SendMessageW(ed, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&sel));
    if (sel.cpMax > sel.cpMin) {
        std::wstring selected(static_cast<size_t>(sel.cpMax - sel.cpMin + 1), L'\0');
        SendMessageW(ed, EM_GETSELTEXT, 0, reinterpret_cast<LPARAM>(selected.data()));
        selected.resize(wcslen(selected.c_str()));
        bool match_case = SendMessageW(chk_case_, BM_GETCHECK, 0, 0) == BST_CHECKED;
        bool eq = match_case ? (selected == needle) : equals_ignore_case(selected, needle);
        if (eq) {
            SendMessageW(ed, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(repl.c_str()));
        }
    }
    find_next(true);
}

void FindReplaceDialog::replace_all() {
    HWND ed = provider_ ? provider_() : nullptr;
    std::wstring needle = get_window_text_str(edit_find_);
    std::wstring repl = get_window_text_str(edit_replace_);
    if (!ed || needle.empty()) return;

    WPARAM flags = FR_DOWN;
    if (SendMessageW(chk_case_, BM_GETCHECK, 0, 0) == BST_CHECKED) {
        flags |= FR_MATCHCASE;
    }

    FINDTEXTEXW ft{};
    ft.chrg.cpMin = 0;
    ft.chrg.cpMax = -1;
    ft.lpstrText = needle.c_str();

    int count = 0;
    while (SendMessageW(ed, EM_FINDTEXTEXW, flags, reinterpret_cast<LPARAM>(&ft)) != -1) {
        SendMessageW(ed, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&ft.chrgText));
        SendMessageW(ed, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(repl.c_str()));
        ft.chrg.cpMin = ft.chrgText.cpMin + static_cast<LONG>(repl.size());
        ft.chrg.cpMax = -1;
        ++count;
    }

    SetWindowTextW(lbl_status_, (L"共替换 " + std::to_wstring(count) + L" 处").c_str());
}

// ---------------------------------------------------------------------------
// Format Converter Modal Dialog
// ---------------------------------------------------------------------------
namespace {

struct ConvertDlgState {
    ActiveDocumentInfo active;
    HFONT ui_font = nullptr;
    HWND hwnd = nullptr;
    HWND radio_cur = nullptr;
    HWND radio_file = nullptr;
    HWND src_edit = nullptr;
    HWND src_browse = nullptr;
    HWND fmt_combo = nullptr;
    HWND dst_edit = nullptr;
    HWND dst_browse = nullptr;
    bool closed = false;

    static constexpr const wchar_t* kExts[] = {
        L".docx", L".pdf", L".rtf", L".html", L".md", L".txt", L".xlsx", L".pptx", L".csv", L".tsv",
        L".doc", L".xls", L".ppt", L".odt", L".ods", L".odp", L".fodt", L".fods", L".fodp"
    };
    static constexpr const wchar_t* kLabels[] = {
        L"Word 文档 (.docx)",
        L"PDF 文档 (.pdf)",
        L"RTF 富文本 (.rtf)",
        L"网页文件 (.html)",
        L"Markdown 文档 (.md)",
        L"纯文本 (.txt)",
        L"Excel 工作簿 (.xlsx)",
        L"PowerPoint 演示文稿 (.pptx)",
        L"逗号分隔值 (.csv)",
        L"制表符分隔值 (.tsv)",
        L"Word 97-2003 (.doc) · LibreOffice",
        L"Excel 97-2003 (.xls) · LibreOffice",
        L"PowerPoint (.ppt) · LibreOffice",
        L"OpenDocument (.odt) · LibreOffice",
        L"OpenDocument (.ods) · LibreOffice",
        L"OpenDocument (.odp) · LibreOffice",
        L"XML (.fodt) · LibreOffice",
        L"XML (.fods) · LibreOffice",
        L"XML (.fodp) · LibreOffice",
    };
    static_assert(std::size(kExts) == std::size(kLabels));

    std::wstring selected_ext() const {
        int idx = static_cast<int>(SendMessageW(fmt_combo, CB_GETCURSEL, 0, 0));
        if (idx < 0 || idx >= static_cast<int>(std::size(kExts))) return L".pdf";
        return kExts[idx];
    }

    void sync_mode() {
        bool use_cur = SendMessageW(radio_cur, BM_GETCHECK, 0, 0) == BST_CHECKED;
        EnableWindow(src_edit, !use_cur);
        EnableWindow(src_browse, !use_cur);
        std::wstring ext = selected_ext();

        if (use_cur) {
            if (!active.path.empty()) {
                SetWindowTextW(src_edit, active.path.c_str());
                SetWindowTextW(dst_edit, suggested_conversion(active.path, ext).c_str());
            } else {
                SetWindowTextW(src_edit, (L"[当前标签页] " + active.title).c_str());
                wchar_t desktop[MAX_PATH]{};
                GetCurrentDirectoryW(MAX_PATH, desktop);
                std::wstring stem = active.title.empty() ? L"document" : active.title;
                SetWindowTextW(dst_edit, (std::wstring(desktop) + L"\\" + stem + ext).c_str());
            }
        } else {
            std::wstring cur = get_window_text_str(src_edit);
            if (cur.rfind(L"[当前标签页]", 0) == 0) {
                SetWindowTextW(src_edit, L"");
                SetWindowTextW(dst_edit, L"");
            }
        }
    }

    void browse_src() {
        wchar_t buf[MAX_PATH]{};
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = hwnd;
        ofn.lpstrFilter = kClassicOpenFilter;
        ofn.lpstrFile = buf;
        ofn.nMaxFile = MAX_PATH;
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (GetOpenFileNameW(&ofn)) {
            SetWindowTextW(src_edit, buf);
            SetWindowTextW(dst_edit, suggested_conversion(buf, selected_ext()).c_str());
        }
    }

    void browse_dst() {
        std::wstring ext = selected_ext();
        std::wstring initial = get_window_text_str(dst_edit);
        wchar_t buf[MAX_PATH]{};
        if (!initial.empty() && initial.size() < MAX_PATH) {
            wcsncpy_s(buf, initial.c_str(), _TRUNCATE);
        }
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = hwnd;
        ofn.lpstrFilter = L"所有文件 (*.*)\0*.*\0";
        ofn.lpstrFile = buf;
        ofn.nMaxFile = MAX_PATH;
        ofn.Flags = OFN_NOCHANGEDIR;
        if (GetSaveFileNameW(&ofn)) {
            std::wstring out = buf;
            if (lowercase_ext(out).empty()) out += ext;
            SetWindowTextW(dst_edit, out.c_str());
        }
    }

    void run_convert() {
        std::wstring dst = get_window_text_str(dst_edit);
        if (dst.empty()) {
            MessageBoxW(hwnd, L"请先指定输出文件路径。", L"提示", MB_ICONWARNING);
            return;
        }

        bool use_cur = SendMessageW(radio_cur, BM_GETCHECK, 0, 0) == BST_CHECKED;
        if (lowercase_ext(dst).empty()) dst += selected_ext();
        if (same_path(use_cur ? active.path : get_window_text_str(src_edit), dst)) {
            MessageBoxW(hwnd, L"请为转换结果选择与源文件不同的路径。", L"保留原件", MB_ICONWARNING);
            return;
        }
        if (GetFileAttributesW(dst.c_str()) != INVALID_FILE_ATTRIBUTES &&
            MessageBoxW(hwnd, (L"确定替换现有文件？\n" + dst).c_str(), L"确认覆盖",
                        MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING) != IDYES) return;
        std::string err;
        bool ok = false;
        if (use_cur) {
            if (!active.editor_hwnd) {
                MessageBoxW(hwnd, L"当前没有可转换的编辑标签页。", L"错误", MB_ICONERROR);
                return;
            }
            ok = save_classic_document(active, dst, err);
        } else {
            std::wstring src = get_window_text_str(src_edit);
            if (src.empty()) {
                MessageBoxW(hwnd, L"请选择要转换的源文件。", L"提示", MB_ICONWARNING);
                return;
            }
            ok = convert_file(src, dst, &err);
        }

        if (ok) {
            MessageBoxW(hwnd, (L"转换成功，已导出至：\n" + dst).c_str(), L"转换完成", MB_ICONINFORMATION);
            closed = true;
            DestroyWindow(hwnd);
        } else {
            MessageBoxW(hwnd, utf8_to_wide(err).c_str(), L"转换失败", MB_ICONERROR);
        }
    }
};

LRESULT CALLBACK convert_dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<ConvertDlgState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        st = reinterpret_cast<ConvertDlgState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
        st->hwnd = hwnd;
    }
    if (!st) return DefWindowProcW(hwnd, msg, wp, lp);

    switch (msg) {
    case WM_CREATE: {
        HINSTANCE hi = GetModuleHandleW(nullptr);
        auto setf = [&](HWND h) { SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(st->ui_font), TRUE); };

        st->radio_cur = CreateWindowExW(0, L"BUTTON", L"转换当前打开文档",
                                        WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON | WS_GROUP,
                                        18, 16, 170, 24, hwnd, reinterpret_cast<HMENU>(IDC_CONV_RADIO_CUR), hi, nullptr);
        st->radio_file = CreateWindowExW(0, L"BUTTON", L"选择本地文件转换",
                                         WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON,
                                         200, 16, 170, 24, hwnd, reinterpret_cast<HMENU>(IDC_CONV_RADIO_FILE), hi, nullptr);

        HWND l1 = CreateWindowExW(0, L"STATIC", L"源文件:", WS_CHILD | WS_VISIBLE, 18, 54, 72, 22, hwnd, nullptr, hi, nullptr);
        st->src_edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                       94, 51, 326, 26, hwnd, reinterpret_cast<HMENU>(IDC_CONV_SRC_EDIT), hi, nullptr);
        st->src_browse = CreateWindowExW(0, L"BUTTON", L"浏览...", WS_CHILD | WS_VISIBLE,
                                         428, 50, 74, 28, hwnd, reinterpret_cast<HMENU>(IDC_CONV_SRC_BROWSE), hi, nullptr);

        HWND l2 = CreateWindowExW(0, L"STATIC", L"目标格式:", WS_CHILD | WS_VISIBLE, 18, 92, 72, 22, hwnd, nullptr, hi, nullptr);
        st->fmt_combo = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL,
                                        94, 89, 220, 160, hwnd, reinterpret_cast<HMENU>(IDC_CONV_FMT_COMBO), hi, nullptr);
        for (auto label : ConvertDlgState::kLabels) {
            SendMessageW(st->fmt_combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
        }
        SendMessageW(st->fmt_combo, CB_SETCURSEL, 1, 0); // Default PDF

        HWND l3 = CreateWindowExW(0, L"STATIC", L"输出路径:", WS_CHILD | WS_VISIBLE, 18, 130, 72, 22, hwnd, nullptr, hi, nullptr);
        st->dst_edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                       94, 127, 326, 26, hwnd, reinterpret_cast<HMENU>(IDC_CONV_DST_EDIT), hi, nullptr);
        st->dst_browse = CreateWindowExW(0, L"BUTTON", L"选择...", WS_CHILD | WS_VISIBLE,
                                         428, 126, 74, 28, hwnd, reinterpret_cast<HMENU>(IDC_CONV_DST_BROWSE), hi, nullptr);

        HWND btn_run = CreateWindowExW(0, L"BUTTON", L"开始转换", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
                                       304, 174, 96, 30, hwnd, reinterpret_cast<HMENU>(IDC_CONV_RUN), hi, nullptr);
        HWND btn_close = CreateWindowExW(0, L"BUTTON", L"关闭", WS_CHILD | WS_VISIBLE,
                                         406, 174, 96, 30, hwnd, reinterpret_cast<HMENU>(IDC_CONV_CLOSE), hi, nullptr);

        for (HWND h : {st->radio_cur, st->radio_file, l1, st->src_edit, st->src_browse,
                       l2, st->fmt_combo, l3, st->dst_edit, st->dst_browse, btn_run, btn_close}) {
            setf(h);
        }

        SendMessageW(st->active.editor_hwnd ? st->radio_cur : st->radio_file, BM_SETCHECK, BST_CHECKED, 0);
        st->sync_mode();
        return 0;
    }
    case WM_COMMAND: {
        int id = LOWORD(wp);
        int code = HIWORD(wp);
        if (id == IDC_CONV_RADIO_CUR || id == IDC_CONV_RADIO_FILE) {
            st->sync_mode();
            return 0;
        }
        if (id == IDC_CONV_FMT_COMBO && code == CBN_SELCHANGE) {
            std::wstring cur_dst = get_window_text_str(st->dst_edit);
            if (!cur_dst.empty()) {
                SetWindowTextW(st->dst_edit, replace_extension(cur_dst, st->selected_ext()).c_str());
            }
            return 0;
        }
        if (id == IDC_CONV_SRC_BROWSE) {
            st->browse_src();
            return 0;
        }
        if (id == IDC_CONV_DST_BROWSE) {
            st->browse_dst();
            return 0;
        }
        if (id == IDC_CONV_RUN || id == IDOK) {
            st->run_convert();
            return 0;
        }
        if (id == IDC_CONV_CLOSE || id == IDCANCEL) {
            st->closed = true;
            DestroyWindow(hwnd);
            return 0;
        }
        break;
    }
    case WM_CLOSE:
        st->closed = true;
        DestroyWindow(hwnd);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

void show_convert_dialog(
    HWND parent,
    const std::function<ActiveDocumentInfo()>& active_provider) {
    static bool registered = false;
    HINSTANCE hi = GetModuleHandleW(nullptr);
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = convert_dlg_proc;
        wc.hInstance = hi;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        wc.lpszClassName = L"OaiofConvertDlgClass";
        RegisterClassExW(&wc);
        registered = true;
    }

    ConvertDlgState state;
    if (active_provider) state.active = active_provider();
    state.ui_font = create_dialog_ui_font();

    RECT pr{};
    GetWindowRect(parent, &pr);
    int w = 530, h = 252;
    int x = pr.left + (pr.right - pr.left - w) / 2;
    int y = pr.top + (pr.bottom - pr.top - h) / 2;

    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME,
        L"OaiofConvertDlgClass",
        L"文档格式转换 - oaiof",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
        x, y, w, h,
        parent,
        nullptr,
        hi,
        &state);

    if (parent) EnableWindow(parent, FALSE);
    ShowWindow(dlg, SW_SHOW);

    MSG msg{};
    while (!state.closed && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (parent) {
        EnableWindow(parent, TRUE);
        SetForegroundWindow(parent);
    }
    DeleteObject(state.ui_font);
}

} // namespace oaiof
