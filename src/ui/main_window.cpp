#include "ui/main_window.hpp"

#include <commctrl.h>
#include <commdlg.h>
#include <richedit.h>
#include <uxtheme.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>

#include "io/converter.hpp"
#include "ui/resource_ids.hpp"
#include "ui/richedit_bridge.hpp"

namespace oaiof {

namespace {

constexpr wchar_t kMainWindowClass[] = L"OaiofMainWindowClass";
constexpr float kFontSizes[] = {8, 9, 10, 10.5f, 11, 12, 14, 15, 16, 18, 20, 22, 24, 26, 28, 36, 48, 72};

std::wstring filename_from_path(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    return pos == std::wstring::npos ? path : path.substr(pos + 1);
}

std::wstring replace_ext(const std::wstring& path, const std::wstring& ext) {
    size_t slash = path.find_last_of(L"\\/");
    size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) {
        return path + ext;
    }
    return path.substr(0, dot) + ext;
}

std::wstring get_combo_text(HWND combo) {
    int len = GetWindowTextLengthW(combo);
    if (len <= 0) return {};
    std::wstring s(static_cast<size_t>(len + 1), L'\0');
    int got = GetWindowTextW(combo, s.data(), len + 1);
    s.resize(static_cast<size_t>(got > 0 ? got : 0));
    return s;
}

int CALLBACK enum_fonts_proc(const LOGFONTW* lf, const TEXTMETRICW*, DWORD, LPARAM lp) {
    auto* names = reinterpret_cast<std::set<std::wstring>*>(lp);
    if (lf && lf->lfFaceName[0] != L'\0' && lf->lfFaceName[0] != L'@') {
        names->insert(lf->lfFaceName);
    }
    return 1;
}

} // namespace

std::wstring TabState::title() const {
    if (!file_path.empty()) {
        return filename_from_path(file_path);
    }
    return L"未命名文档 " + std::to_wstring(untitled_index);
}

std::wstring TabState::tab_label() const {
    return modified ? (title() + L" *") : title();
}

MainWindow::MainWindow() = default;

MainWindow::~MainWindow() {
    find_dlg_.reset();
    if (accel_) DestroyAcceleratorTable(accel_);
    if (ui_font_) DeleteObject(ui_font_);
    if (ui_font_bold_) DeleteObject(ui_font_bold_);
    if (brush_toolbar_) DeleteObject(brush_toolbar_);
    if (brush_canvas_) DeleteObject(brush_canvas_);
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

int MainWindow::scale(int px) const {
    return MulDiv(px, dpi_, 96);
}

HWND MainWindow::find_dialog_hwnd() const {
    return find_dlg_ ? find_dlg_->hwnd() : nullptr;
}

bool MainWindow::create(int nCmdShow, const std::vector<std::wstring>& initial_files) {
    ensure_richedit_loaded();
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_TAB_CLASSES | ICC_BAR_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    HINSTANCE hinst = GetModuleHandleW(nullptr);
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = wnd_proc;
        wc.hInstance = hinst;
        wc.hIcon = static_cast<HICON>(LoadImageW(
            hinst, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
            GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
        if (!wc.hIcon) {
            wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        }
        wc.hIconSm = static_cast<HICON>(LoadImageW(
            hinst, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
            GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
        if (!wc.hIconSm) {
            wc.hIconSm = wc.hIcon;
        }
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;
        wc.lpszClassName = kMainWindowClass;
        if (!RegisterClassExW(&wc)) {
            return false;
        }
        registered = true;
    }

    brush_toolbar_ = CreateSolidBrush(RGB(0xFF, 0xFF, 0xFF));
    brush_canvas_ = CreateSolidBrush(RGB(0xEE, 0xF1, 0xF6));

    hwnd_ = CreateWindowExW(
        0,
        kMainWindowClass,
        L"oaiof - Open AI Office",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, 1220, 820,
        nullptr,
        nullptr,
        hinst,
        this);
    if (!hwnd_) {
        return false;
    }

    for (const auto& f : initial_files) {
        open_path(f);
    }
    if (tabs_.empty()) {
        new_tab();
    }

    ShowWindow(hwnd_, nCmdShow);
    UpdateWindow(hwnd_);
    return true;
}

LRESULT CALLBACK MainWindow::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    MainWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = reinterpret_cast<MainWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) {
        return self->handle_message(msg, wp, lp);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT MainWindow::handle_message(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        HDC hdc = GetDC(hwnd_);
        dpi_ = hdc ? GetDeviceCaps(hdc, LOGPIXELSY) : 96;
        if (hdc) ReleaseDC(hwnd_, hdc);
        ui_font_ = CreateFontW(
            -scale(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei");
        ui_font_bold_ = CreateFontW(
            -scale(14), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei");

        create_menu_bar();
        create_accelerators();
        create_toolbar_and_chrome();
        populate_fonts();
        layout_children();
        return 0;
    }
    case WM_DPICHANGED: {
        dpi_ = HIWORD(wp);
        auto* pr = reinterpret_cast<RECT*>(lp);
        SetWindowPos(hwnd_, nullptr, pr->left, pr->top, pr->right - pr->left, pr->bottom - pr->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        layout_children();
        return 0;
    }
    case WM_SIZE:
        layout_children();
        InvalidateRect(hwnd_, nullptr, TRUE);
        return 0;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN: {
        HDC hdc = reinterpret_cast<HDC>(wp);
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(0x1E, 0x29, 0x3B));
        return reinterpret_cast<LRESULT>(brush_toolbar_);
    }
    case WM_PAINT:
        on_paint();
        return 0;
    case WM_COMMAND:
        on_command(LOWORD(wp), HIWORD(wp), reinterpret_cast<HWND>(lp));
        return 0;
    case WM_NOTIFY:
        on_notify(reinterpret_cast<NMHDR*>(lp));
        return 0;
    case WM_CLOSE: {
        for (int i = static_cast<int>(tabs_.size()) - 1; i >= 0; --i) {
            if (!confirm_save_tab(i)) {
                return 0;
            }
        }
        DestroyWindow(hwnd_);
        return 0;
    }
    case WM_DESTROY:
        hwnd_ = nullptr;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

void MainWindow::create_menu_bar() {
    HMENU menubar = CreateMenu();

    HMENU file_m = CreatePopupMenu();
    AppendMenuW(file_m, MF_STRING, IDM_FILE_NEW, L"新建(&N)\tCtrl+N");
    AppendMenuW(file_m, MF_STRING, IDM_FILE_OPEN, L"打开(&O)...\tCtrl+O");
    AppendMenuW(file_m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(file_m, MF_STRING, IDM_FILE_SAVE, L"保存(&S)\tCtrl+S");
    AppendMenuW(file_m, MF_STRING, IDM_FILE_SAVE_AS, L"另存为(&A)...\tCtrl+Shift+S");
    AppendMenuW(file_m, MF_STRING, IDM_FILE_EXPORT_PDF, L"导出为 PDF(&P)...");
    AppendMenuW(file_m, MF_STRING, IDM_FILE_CONVERT, L"格式转换器(&C)...");
    AppendMenuW(file_m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(file_m, MF_STRING, IDM_FILE_CLOSE_TAB, L"关闭标签页\tCtrl+W");
    AppendMenuW(file_m, MF_STRING, IDM_FILE_EXIT, L"退出(&X)\tCtrl+Q");
    AppendMenuW(menubar, MF_POPUP, reinterpret_cast<UINT_PTR>(file_m), L"文件(&F)");

    HMENU edit_m = CreatePopupMenu();
    AppendMenuW(edit_m, MF_STRING, IDM_EDIT_UNDO, L"撤销\tCtrl+Z");
    AppendMenuW(edit_m, MF_STRING, IDM_EDIT_REDO, L"重做\tCtrl+Y");
    AppendMenuW(edit_m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(edit_m, MF_STRING, IDM_EDIT_CUT, L"剪切\tCtrl+X");
    AppendMenuW(edit_m, MF_STRING, IDM_EDIT_COPY, L"复制\tCtrl+C");
    AppendMenuW(edit_m, MF_STRING, IDM_EDIT_PASTE, L"粘贴\tCtrl+V");
    AppendMenuW(edit_m, MF_STRING, IDM_EDIT_SELECT_ALL, L"全选\tCtrl+A");
    AppendMenuW(edit_m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(edit_m, MF_STRING, IDM_EDIT_FIND, L"查找与替换...\tCtrl+F");
    AppendMenuW(menubar, MF_POPUP, reinterpret_cast<UINT_PTR>(edit_m), L"编辑(&E)");

    HMENU fmt_m = CreatePopupMenu();
    AppendMenuW(fmt_m, MF_STRING, IDM_FMT_BOLD, L"加粗\tCtrl+B");
    AppendMenuW(fmt_m, MF_STRING, IDM_FMT_ITALIC, L"斜体\tCtrl+I");
    AppendMenuW(fmt_m, MF_STRING, IDM_FMT_UNDERLINE, L"下划线\tCtrl+U");
    AppendMenuW(fmt_m, MF_STRING, IDM_FMT_STRIKE, L"删除线");
    AppendMenuW(fmt_m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(fmt_m, MF_STRING, IDM_FMT_COLOR, L"字体颜色...");
    AppendMenuW(fmt_m, MF_STRING, IDM_FMT_HIGHLIGHT, L"高亮底色...");
    AppendMenuW(fmt_m, MF_STRING, IDM_FMT_CLEAR, L"清除格式");
    AppendMenuW(fmt_m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(fmt_m, MF_STRING, IDM_FMT_ALIGN_LEFT, L"左对齐");
    AppendMenuW(fmt_m, MF_STRING, IDM_FMT_ALIGN_CENTER, L"居中对齐");
    AppendMenuW(fmt_m, MF_STRING, IDM_FMT_ALIGN_RIGHT, L"右对齐");
    AppendMenuW(fmt_m, MF_STRING, IDM_FMT_ALIGN_JUSTIFY, L"两端对齐");
    AppendMenuW(fmt_m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(fmt_m, MF_STRING, IDM_FMT_BULLET, L"项目符号列表");
    AppendMenuW(fmt_m, MF_STRING, IDM_FMT_NUMBERED, L"编号列表");
    AppendMenuW(menubar, MF_POPUP, reinterpret_cast<UINT_PTR>(fmt_m), L"格式(&O)");

    HMENU view_m = CreatePopupMenu();
    AppendMenuW(view_m, MF_STRING, IDM_VIEW_ZOOM_IN, L"放大视图 (+10%)");
    AppendMenuW(view_m, MF_STRING, IDM_VIEW_ZOOM_OUT, L"缩小视图 (-10%)");
    AppendMenuW(view_m, MF_STRING, IDM_VIEW_ZOOM_RESET, L"重置缩放 (100%)");
    AppendMenuW(menubar, MF_POPUP, reinterpret_cast<UINT_PTR>(view_m), L"视图(&V)");

    HMENU tools_m = CreatePopupMenu();
    AppendMenuW(tools_m, MF_STRING, IDM_TOOLS_CONVERT, L"文档格式转换器...");
    AppendMenuW(tools_m, MF_STRING, IDM_TOOLS_STATS, L"字数统计...");
    AppendMenuW(menubar, MF_POPUP, reinterpret_cast<UINT_PTR>(tools_m), L"工具(&T)");

    HMENU help_m = CreatePopupMenu();
    AppendMenuW(help_m, MF_STRING, IDM_HELP_ABOUT, L"关于 oaiof...");
    AppendMenuW(menubar, MF_POPUP, reinterpret_cast<UINT_PTR>(help_m), L"帮助(&H)");

    SetMenu(hwnd_, menubar);
}

void MainWindow::create_accelerators() {
    ACCEL accels[] = {
        {FCONTROL | FVIRTKEY, 'N', IDM_FILE_NEW},
        {FCONTROL | FVIRTKEY, 'O', IDM_FILE_OPEN},
        {FCONTROL | FVIRTKEY, 'S', IDM_FILE_SAVE},
        {FCONTROL | FSHIFT | FVIRTKEY, 'S', IDM_FILE_SAVE_AS},
        {FCONTROL | FVIRTKEY, 'W', IDM_FILE_CLOSE_TAB},
        {FCONTROL | FVIRTKEY, 'Q', IDM_FILE_EXIT},
        {FCONTROL | FVIRTKEY, 'F', IDM_EDIT_FIND},
        {FCONTROL | FVIRTKEY, 'B', IDM_FMT_BOLD},
        {FCONTROL | FVIRTKEY, 'I', IDM_FMT_ITALIC},
        {FCONTROL | FVIRTKEY, 'U', IDM_FMT_UNDERLINE},
    };
    accel_ = CreateAcceleratorTableW(accels, static_cast<int>(std::size(accels)));
}

void MainWindow::create_toolbar_and_chrome() {
    HINSTANCE hi = GetModuleHandleW(nullptr);
    auto make_btn = [&](const wchar_t* text, int id, bool toggle = false) -> HWND {
        DWORD style = WS_CHILD | WS_VISIBLE | (toggle ? (BS_AUTOCHECKBOX | BS_PUSHLIKE) : BS_PUSHBUTTON);
        HWND h = CreateWindowExW(0, L"BUTTON", text, style, 0, 0, 50, 26, hwnd_,
                                 reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hi, nullptr);
        SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font_), TRUE);
        return h;
    };

    // Row 1
    btn_new_ = make_btn(L"新建", IDM_FILE_NEW);
    btn_open_ = make_btn(L"打开", IDM_FILE_OPEN);
    btn_save_ = make_btn(L"保存", IDM_FILE_SAVE);
    btn_save_as_ = make_btn(L"另存为", IDM_FILE_SAVE_AS);
    btn_undo_ = make_btn(L"撤销", IDM_EDIT_UNDO);
    btn_redo_ = make_btn(L"重做", IDM_EDIT_REDO);
    btn_find_ = make_btn(L"查找替换", IDM_EDIT_FIND);
    btn_pdf_ = make_btn(L"导出 PDF", IDM_FILE_EXPORT_PDF);
    btn_convert_ = make_btn(L"格式转换", IDM_FILE_CONVERT);

    // Row 2
    combo_heading_ = CreateWindowExW(
        0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL,
        0, 0, 88, 220, hwnd_, reinterpret_cast<HMENU>(IDC_COMBO_HEADING), hi, nullptr);
    SendMessageW(combo_heading_, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font_), TRUE);
    for (const wchar_t* label : {L"正文", L"标题 1", L"标题 2", L"标题 3"}) {
        SendMessageW(combo_heading_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
    }
    SendMessageW(combo_heading_, CB_SETCURSEL, 0, 0);

    combo_font_ = CreateWindowExW(
        0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL,
        0, 0, 165, 300, hwnd_, reinterpret_cast<HMENU>(IDC_COMBO_FONT), hi, nullptr);
    SendMessageW(combo_font_, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font_), TRUE);

    combo_size_ = CreateWindowExW(
        0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWN | WS_VSCROLL,
        0, 0, 62, 260, hwnd_, reinterpret_cast<HMENU>(IDC_COMBO_SIZE), hi, nullptr);
    SendMessageW(combo_size_, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font_), TRUE);
    for (float sz : kFontSizes) {
        wchar_t buf[16]{};
        if (std::abs(sz - std::round(sz)) < 0.05f) {
            swprintf_s(buf, L"%d", static_cast<int>(std::round(sz)));
        } else {
            swprintf_s(buf, L"%.1f", sz);
        }
        SendMessageW(combo_size_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(buf));
    }
    SetWindowTextW(combo_size_, L"12");

    btn_bold_ = make_btn(L"B", IDM_FMT_BOLD, true);
    SendMessageW(btn_bold_, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font_bold_), TRUE);
    btn_italic_ = make_btn(L"I", IDM_FMT_ITALIC, true);
    btn_under_ = make_btn(L"U", IDM_FMT_UNDERLINE, true);
    btn_strike_ = make_btn(L"S", IDM_FMT_STRIKE, true);
    btn_color_ = make_btn(L"字色", IDM_FMT_COLOR);
    btn_hilite_ = make_btn(L"高亮", IDM_FMT_HIGHLIGHT);
    btn_clear_ = make_btn(L"清除格式", IDM_FMT_CLEAR);

    btn_align_l_ = make_btn(L"左对齐", IDM_FMT_ALIGN_LEFT, true);
    btn_align_c_ = make_btn(L"居中", IDM_FMT_ALIGN_CENTER, true);
    btn_align_r_ = make_btn(L"右对齐", IDM_FMT_ALIGN_RIGHT, true);
    btn_align_j_ = make_btn(L"两端", IDM_FMT_ALIGN_JUSTIFY, true);

    btn_bullet_ = make_btn(L"• 列表", IDM_FMT_BULLET, true);
    btn_number_ = make_btn(L"1. 编号", IDM_FMT_NUMBERED, true);

    // Tab strip
    tab_ctrl_ = CreateWindowExW(
        0, WC_TABCONTROLW, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | TCS_TABS,
        0, 0, 400, 28, hwnd_, reinterpret_cast<HMENU>(IDC_TAB_CTRL), hi, nullptr);
    SendMessageW(tab_ctrl_, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font_), TRUE);

    btn_tab_new_ = make_btn(L"+ 新建页", IDC_BTN_TAB_NEW);
    btn_tab_close_ = make_btn(L"× 关闭页", IDC_BTN_TAB_CLOSE);

    // Status bar
    status_bar_ = CreateWindowExW(
        0, STATUSCLASSNAMEW, L"", WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP,
        0, 0, 0, 0, hwnd_, reinterpret_cast<HMENU>(IDC_STATUSBAR), hi, nullptr);
    SendMessageW(status_bar_, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font_), TRUE);
}

void MainWindow::populate_fonts() {
    std::set<std::wstring> fonts;
    HDC hdc = GetDC(hwnd_);
    LOGFONTW lf{};
    lf.lfCharSet = DEFAULT_CHARSET;
    EnumFontFamiliesExW(hdc, &lf, enum_fonts_proc, reinterpret_cast<LPARAM>(&fonts), 0);
    ReleaseDC(hwnd_, hdc);

    // Ensure key fonts exist at top
    for (const wchar_t* preferred : {L"Microsoft YaHei", L"SimSun", L"SimHei", L"KaiTi", L"Consolas"}) {
        fonts.insert(preferred);
    }

    for (const auto& name : fonts) {
        SendMessageW(combo_font_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.c_str()));
    }
    int idx = static_cast<int>(SendMessageW(combo_font_, CB_FINDSTRINGEXACT, static_cast<WPARAM>(-1),
                                            reinterpret_cast<LPARAM>(L"Microsoft YaHei")));
    if (idx != CB_ERR) {
        SendMessageW(combo_font_, CB_SETCURSEL, idx, 0);
    }
}

void MainWindow::layout_children() {
    if (!hwnd_) return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    int cw = rc.right - rc.left;
    int ch = rc.bottom - rc.top;

    // StatusBar resize first
    SendMessageW(status_bar_, WM_SIZE, 0, 0);
    RECT sb_rc{};
    GetWindowRect(status_bar_, &sb_rc);
    int sb_h = sb_rc.bottom - sb_rc.top;
    int parts[4] = {std::max(scale(220), cw - scale(460)), cw - scale(330), cw - scale(95), -1};
    SendMessageW(status_bar_, SB_SETPARTS, 4, reinterpret_cast<LPARAM>(parts));

    const int pad = scale(8);
    const int btn_h = scale(26);
    int x = pad;
    int y = scale(6);

    auto place = [&](HWND h, int w, int gap = 4) {
        MoveWindow(h, x, y, scale(w), btn_h, TRUE);
        x += scale(w + gap);
    };

    // Row 1
    place(btn_new_, 54);
    place(btn_open_, 54);
    place(btn_save_, 54);
    place(btn_save_as_, 66, 14);
    place(btn_undo_, 52);
    place(btn_redo_, 52, 14);
    place(btn_find_, 74, 14);
    place(btn_pdf_, 76);
    place(btn_convert_, 76);

    // Row 2
    x = pad;
    y += btn_h + scale(6);
    MoveWindow(combo_heading_, x, y, scale(84), scale(200), TRUE);
    x += scale(84 + 6);
    MoveWindow(combo_font_, x, y, scale(158), scale(280), TRUE);
    x += scale(158 + 6);
    MoveWindow(combo_size_, x, y, scale(60), scale(240), TRUE);
    x += scale(60 + 10);

    place(btn_bold_, 30);
    place(btn_italic_, 30);
    place(btn_under_, 30);
    place(btn_strike_, 30, 10);
    place(btn_color_, 50);
    place(btn_hilite_, 50);
    place(btn_clear_, 72, 12);

    place(btn_align_l_, 58);
    place(btn_align_c_, 46);
    place(btn_align_r_, 58);
    place(btn_align_j_, 46, 10);

    place(btn_bullet_, 62);
    place(btn_number_, 62);

    // Tab bar
    y += btn_h + scale(8);
    toolbar_bottom_ = y;
    int tab_h = scale(28);
    int right_btns_w = scale(154);
    MoveWindow(tab_ctrl_, pad, y + scale(2), std::max(scale(180), cw - right_btns_w - pad * 2), tab_h, TRUE);
    MoveWindow(btn_tab_new_, cw - right_btns_w, y + scale(2), scale(72), tab_h - scale(2), TRUE);
    MoveWindow(btn_tab_close_, cw - scale(78), y + scale(2), scale(70), tab_h - scale(2), TRUE);

    // Paper canvas area
    int canvas_top = y + tab_h + scale(4);
    int canvas_bottom = std::max(canvas_top + scale(60), ch - sb_h);
    int avail_w = std::max(scale(320), cw - scale(48));
    int paper_w = std::min(scale(920), avail_w);
    int paper_x = (cw - paper_w) / 2;
    int paper_y = canvas_top + scale(14);
    int paper_b = std::max(paper_y + scale(60), canvas_bottom - scale(14));

    paper_rect_ = {paper_x, paper_y, paper_x + paper_w, paper_b};

    for (const auto& t : tabs_) {
        if (t.editor) {
            MoveWindow(t.editor, paper_x + 1, paper_y + 1,
                       std::max(100, paper_w - 2), std::max(60, (paper_b - paper_y) - 2), TRUE);
            RECT inner{scale(36), scale(22), std::max(scale(100), paper_w - scale(36)),
                       std::max(scale(40), (paper_b - paper_y) - scale(16))};
            SendMessageW(t.editor, EM_SETRECT, 0, reinterpret_cast<LPARAM>(&inner));
        }
    }
}

void MainWindow::on_paint() {
    PAINTSTRUCT ps{};
    HDC hdc = BeginPaint(hwnd_, &ps);
    RECT rc{};
    GetClientRect(hwnd_, &rc);

    // Top toolbar white area
    RECT tb_rc{0, 0, rc.right, toolbar_bottom_};
    FillRect(hdc, &tb_rc, brush_toolbar_);

    // Canvas area
    RECT cv_rc{0, toolbar_bottom_, rc.right, rc.bottom};
    FillRect(hdc, &cv_rc, brush_canvas_);

    // Toolbar divider line
    HPEN div_pen = CreatePen(PS_SOLID, 1, RGB(0xE2, 0xE8, 0xF0));
    HGDIOBJ old_pen = SelectObject(hdc, div_pen);
    MoveToEx(hdc, 0, toolbar_bottom_ - 1, nullptr);
    LineTo(hdc, rc.right, toolbar_bottom_ - 1);

    // Paper frame border
    if (paper_rect_.right > paper_rect_.left && paper_rect_.bottom > paper_rect_.top) {
        HPEN border_pen = CreatePen(PS_SOLID, 1, RGB(0xD0, 0xD7, 0xE2));
        SelectObject(hdc, border_pen);
        HGDIOBJ old_brush = SelectObject(hdc, brush_toolbar_);
        Rectangle(hdc, paper_rect_.left, paper_rect_.top, paper_rect_.right, paper_rect_.bottom);
        SelectObject(hdc, old_brush);
        DeleteObject(border_pen);
    }

    SelectObject(hdc, old_pen);
    DeleteObject(div_pen);
    EndPaint(hwnd_, &ps);
}

int MainWindow::current_tab_index() const {
    if (!tab_ctrl_ || tabs_.empty()) return -1;
    int idx = TabCtrl_GetCurSel(tab_ctrl_);
    if (idx < 0 || idx >= static_cast<int>(tabs_.size())) return -1;
    return idx;
}

HWND MainWindow::current_editor() const {
    int idx = current_tab_index();
    return (idx >= 0) ? tabs_[static_cast<size_t>(idx)].editor : nullptr;
}

const TabState* MainWindow::current_tab() const {
    int idx = current_tab_index();
    return (idx >= 0) ? &tabs_[static_cast<size_t>(idx)] : nullptr;
}

int MainWindow::new_tab() {
    ++untitled_counter_;
    int ctrl_id = IDC_RICHEDIT_BASE + untitled_counter_;
    HWND ed = CreateWindowExW(
        0,
        MSFTEDIT_CLASS,
        L"",
        WS_CHILD | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN | ES_NOHIDESEL,
        0, 0, 600, 500,
        hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(ctrl_id)),
        GetModuleHandleW(nullptr),
        nullptr);

    SendMessageW(ed, EM_SETTEXTMODE, TM_RICHTEXT | TM_MULTILEVELUNDO | TM_MULTICODEPAGE, 0);
    attach_richedit_ole_callback(ed);
    SendMessageW(ed, EM_SETEVENTMASK, 0, ENM_CHANGE | ENM_SELCHANGE);
    SendMessageW(ed, EM_SETBKGNDCOLOR, 0, RGB(0xFF, 0xFF, 0xFF));

    CHARFORMAT2W cf{};
    cf.cbSize = sizeof(cf);
    cf.dwMask = CFM_FACE | CFM_SIZE | CFM_COLOR;
    cf.yHeight = 12 * 20;
    cf.crTextColor = RGB(0x1E, 0x29, 0x3B);
    wcscpy_s(cf.szFaceName, L"Microsoft YaHei");
    SendMessageW(ed, EM_SETCHARFORMAT, SCF_ALL, reinterpret_cast<LPARAM>(&cf));
    SendMessageW(ed, EM_SETMODIFY, FALSE, 0);

    TabState st;
    st.editor = ed;
    st.untitled_index = untitled_counter_;
    st.modified = false;
    tabs_.push_back(st);

    int new_idx = static_cast<int>(tabs_.size()) - 1;
    TCITEMW item{};
    item.mask = TCIF_TEXT;
    std::wstring label = st.tab_label();
    item.pszText = label.data();
    TabCtrl_InsertItem(tab_ctrl_, new_idx, &item);
    TabCtrl_SetCurSel(tab_ctrl_, new_idx);

    for (size_t i = 0; i < tabs_.size(); ++i) {
        ShowWindow(tabs_[i].editor, static_cast<int>(i) == new_idx ? SW_SHOW : SW_HIDE);
    }
    layout_children();
    SetFocus(ed);
    sync_ui_from_current_tab();
    return new_idx;
}

bool MainWindow::open_path(const std::wstring& path) {
    // Reuse if already open
    for (size_t i = 0; i < tabs_.size(); ++i) {
        if (!tabs_[i].file_path.empty() && _wcsicmp(tabs_[i].file_path.c_str(), path.c_str()) == 0) {
            TabCtrl_SetCurSel(tab_ctrl_, static_cast<int>(i));
            for (size_t j = 0; j < tabs_.size(); ++j) {
                ShowWindow(tabs_[j].editor, j == i ? SW_SHOW : SW_HIDE);
            }
            sync_ui_from_current_tab();
            return true;
        }
    }

    DocumentModel model;
    std::string err;
    if (!load_file_to_model(path, model, &err)) {
        MessageBoxW(hwnd_, utf8_to_wide(err).c_str(), L"打开失败", MB_ICONERROR);
        return false;
    }

    int idx = current_tab_index();
    bool reuse_empty = false;
    if (idx >= 0) {
        const auto& cur = tabs_[static_cast<size_t>(idx)];
        if (cur.file_path.empty() && !cur.modified && GetWindowTextLengthW(cur.editor) == 0) {
            reuse_empty = true;
        }
    }
    if (!reuse_empty) {
        idx = new_tab();
    }

    TabState& target = tabs_[static_cast<size_t>(idx)];
    bool loaded = false;
    if (lowercase_ext(path) == L".rtf") {
        // Load the original stream so RichEdit can retain its native features.
        // The portable model above is still used for conversions and statistics.
        std::ifstream input(std::filesystem::path(path), std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        loaded = !bytes.empty() && load_rtf_into_richedit(target.editor, bytes);
    }
    if (!loaded) load_model_into_richedit(target.editor, model);
    SendMessageW(target.editor, EM_SETMODIFY, FALSE, 0);
    target.file_path = path;
    target.modified = false;
    target.cached_model = std::move(model);
    target.has_cached_model = true;
    target.edited_since_load = false;
    update_tab_label(idx);
    sync_ui_from_current_tab();
    return true;
}

bool MainWindow::save_tab_to(int index, const std::wstring& path) {
    if (index < 0 || index >= static_cast<int>(tabs_.size())) return false;
    TabState& st = tabs_[static_cast<size_t>(index)];
    std::string err;
    const ActiveDocumentInfo active{st.editor, st.title(), st.file_path,
                                    st.has_cached_model ? &st.cached_model : nullptr,
                                    st.edited_since_load};
    if (!save_classic_document(active, path, err)) {
        MessageBoxW(hwnd_, utf8_to_wide(err).c_str(), L"保存失败", MB_ICONERROR);
        return false;
    }
    if (classic_can_update(path)) {
        st.file_path = path;
        st.modified = false;
        // Rebase subsequent edits on the actual saved package and its new IDs.
        st.has_cached_model = load_file_to_model(path, st.cached_model, &err);
        st.edited_since_load = false;
        SendMessageW(st.editor, EM_SETMODIFY, FALSE, 0);
        update_tab_label(index);
    }
    sync_ui_from_current_tab();
    return true;
}

bool MainWindow::save_current() {
    int idx = current_tab_index();
    if (idx < 0) return false;
    if (!classic_can_update(tabs_[static_cast<size_t>(idx)].file_path)) {
        return save_current_as();
    }
    return save_tab_to(idx, tabs_[static_cast<size_t>(idx)].file_path);
}

bool MainWindow::save_current_as() {
    int idx = current_tab_index();
    if (idx < 0) return false;
    const auto& st = tabs_[static_cast<size_t>(idx)];

    wchar_t buf[MAX_PATH]{};
    std::wstring suggested = st.file_path.empty() ? st.title() : replace_ext(st.file_path, L"");
    if (!st.file_path.empty() && !classic_can_update(st.file_path)) suggested += L" - 副本";
    wcsncpy_s(buf, suggested.c_str(), _TRUNCATE);

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter =
        L"Word 文档 (*.docx)\0*.docx\0"
        L"RTF 富文本 (*.rtf)\0*.rtf\0"
        L"Markdown 文档 (*.md)\0*.md\0"
        L"网页文件 (*.html)\0*.html\0"
        L"纯文本 (*.txt)\0*.txt\0";
    static constexpr const wchar_t* kExts[] = {L".docx", L".rtf", L".md", L".html", L".txt"};
    ofn.nFilterIndex = 1;
    for (DWORD i = 0; i < std::size(kExts); ++i) {
        if (lowercase_ext(st.file_path) == kExts[i]) ofn.nFilterIndex = i + 1;
    }
    ofn.lpstrDefExt = kExts[ofn.nFilterIndex - 1] + 1;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_EXPLORER | OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;

    if (!GetSaveFileNameW(&ofn)) return false;

    std::wstring out = buf;
    if (lowercase_ext(out).empty()) {
        DWORD fi = ofn.nFilterIndex >= 1 && ofn.nFilterIndex <= std::size(kExts) ? ofn.nFilterIndex - 1 : 0;
        out += kExts[fi];
    }
    if (!classic_can_update(out)) {
        MessageBoxW(hwnd_, L"请选择可编辑的文档格式。导出其他格式请使用“格式转换”。", L"另存为", MB_ICONINFORMATION);
        return false;
    }
    return save_tab_to(idx, out);
}

bool MainWindow::export_pdf_current() {
    int idx = current_tab_index();
    if (idx < 0) return false;
    const auto& st = tabs_[static_cast<size_t>(idx)];

    wchar_t buf[MAX_PATH]{};
    std::wstring suggested = st.file_path.empty()
        ? (st.title() + L".pdf")
        : replace_ext(st.file_path, lowercase_ext(st.file_path) == L".pdf" ? L" - 副本.pdf" : L".pdf");
    wcsncpy_s(buf, suggested.c_str(), _TRUNCATE);

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = L"PDF 文档 (*.pdf)\0*.pdf\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = L"pdf";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;

    if (!GetSaveFileNameW(&ofn)) return false;
    std::wstring out = buf;
    if (lowercase_ext(out) != L".pdf") out += L".pdf";

    if (save_tab_to(idx, out)) {
        MessageBoxW(hwnd_, (L"已成功导出 PDF 至：\n" + out).c_str(), L"导出成功", MB_ICONINFORMATION);
        return true;
    }
    return false;
}

bool MainWindow::confirm_save_tab(int index) {
    if (index < 0 || index >= static_cast<int>(tabs_.size())) return true;
    if (!tabs_[static_cast<size_t>(index)].modified) return true;

    TabCtrl_SetCurSel(tab_ctrl_, index);
    for (size_t i = 0; i < tabs_.size(); ++i) {
        ShowWindow(tabs_[i].editor, static_cast<int>(i) == index ? SW_SHOW : SW_HIDE);
    }

    std::wstring msg = L"文档“" + tabs_[static_cast<size_t>(index)].title() + L"”尚未保存，是否先保存？";
    int ans = MessageBoxW(hwnd_, msg.c_str(), L"未保存的更改", MB_YESNOCANCEL | MB_ICONQUESTION);
    if (ans == IDCANCEL) return false;
    if (ans == IDYES) {
        return save_current() && !tabs_[static_cast<size_t>(index)].modified;
    }
    return true;
}

bool MainWindow::close_tab(int index, bool prompt_if_modified) {
    if (index < 0 || index >= static_cast<int>(tabs_.size())) return true;
    if (prompt_if_modified && !confirm_save_tab(index)) {
        return false;
    }
    DestroyWindow(tabs_[static_cast<size_t>(index)].editor);
    tabs_.erase(tabs_.begin() + index);
    TabCtrl_DeleteItem(tab_ctrl_, index);

    if (tabs_.empty()) {
        new_tab();
    } else {
        int next_idx = std::min(index, static_cast<int>(tabs_.size()) - 1);
        TabCtrl_SetCurSel(tab_ctrl_, next_idx);
        for (size_t i = 0; i < tabs_.size(); ++i) {
            ShowWindow(tabs_[i].editor, static_cast<int>(i) == next_idx ? SW_SHOW : SW_HIDE);
        }
        SetFocus(tabs_[static_cast<size_t>(next_idx)].editor);
        sync_ui_from_current_tab();
    }
    return true;
}

void MainWindow::update_tab_label(int index) {
    if (index < 0 || index >= static_cast<int>(tabs_.size())) return;
    std::wstring label = tabs_[static_cast<size_t>(index)].tab_label();
    TCITEMW item{};
    item.mask = TCIF_TEXT;
    item.pszText = label.data();
    TabCtrl_SetItem(tab_ctrl_, index, &item);
}

void MainWindow::update_status_bar() {
    const TabState* st = current_tab();
    if (!st || !st->editor) return;

    std::wstring path_text = st->file_path.empty() ? (L"新建文档 (" + st->title() + L")") : st->file_path;
    if (!st->file_path.empty() && !classic_can_update(st->file_path))
        path_text = L"内容预览 · 编辑后请另存副本    " + path_text;
    SendMessageW(status_bar_, SB_SETTEXTW, 0, reinterpret_cast<LPARAM>(path_text.c_str()));

    CHARRANGE cr{};
    SendMessageW(st->editor, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&cr));
    LONG line = static_cast<LONG>(SendMessageW(st->editor, EM_EXLINEFROMCHAR, 0, cr.cpMin));
    LONG line_start = static_cast<LONG>(SendMessageW(st->editor, EM_LINEINDEX, static_cast<WPARAM>(line), 0));
    LONG col = std::max(0L, cr.cpMin - line_start);
    std::wstring pos_text = L"行 " + std::to_wstring(line + 1) + L", 列 " + std::to_wstring(col + 1);
    SendMessageW(status_bar_, SB_SETTEXTW, 1, reinterpret_cast<LPARAM>(pos_text.c_str()));

    GETTEXTLENGTHEX gtl{GTL_DEFAULT | GTL_NUMCHARS, 1200};
    LONG total_chars = static_cast<LONG>(SendMessageW(st->editor, EM_GETTEXTLENGTHEX, reinterpret_cast<WPARAM>(&gtl), 0));
    std::wstring plain;
    if (total_chars > 0) {
        plain.resize(static_cast<size_t>(total_chars + 1), L'\0');
        GETTEXTEX gt{static_cast<DWORD>(plain.size() * sizeof(wchar_t)), GT_DEFAULT, 1200, nullptr, nullptr};
        LRESULT got = SendMessageW(st->editor, EM_GETTEXTEX, reinterpret_cast<WPARAM>(&gt), reinterpret_cast<LPARAM>(plain.data()));
        plain.resize(static_cast<size_t>(got > 0 ? got : 0));
    }
    DocumentStats stats = compute_stats_from_text(plain);
    std::wstring stats_text = L"字数: " + std::to_wstring(stats.words) +
                              L" | 非空: " + std::to_wstring(stats.non_space_chars) +
                              L" | 段落: " + std::to_wstring(stats.paragraphs);
    SendMessageW(status_bar_, SB_SETTEXTW, 2, reinterpret_cast<LPARAM>(stats_text.c_str()));

    std::wstring zoom_text = L"缩放 " + std::to_wstring(st->zoom_num) + L"%";
    SendMessageW(status_bar_, SB_SETTEXTW, 3, reinterpret_cast<LPARAM>(zoom_text.c_str()));
}

void MainWindow::sync_ui_from_current_tab() {
    const TabState* st = current_tab();
    if (!st || !st->editor) return;

    SetWindowTextW(hwnd_, (st->tab_label() + L" - oaiof (Open AI Office)").c_str());

    syncing_toolbar_ = true;
    CHARFORMAT2W cf{};
    cf.cbSize = sizeof(cf);
    SendMessageW(st->editor, EM_GETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&cf));

    if ((cf.dwMask & CFM_FACE) && cf.szFaceName[0] != L'\0') {
        int f_idx = static_cast<int>(SendMessageW(combo_font_, CB_FINDSTRINGEXACT, static_cast<WPARAM>(-1),
                                                  reinterpret_cast<LPARAM>(cf.szFaceName)));
        if (f_idx != CB_ERR) {
            SendMessageW(combo_font_, CB_SETCURSEL, f_idx, 0);
        }
    }
    if ((cf.dwMask & CFM_SIZE) && cf.yHeight > 0) {
        float pt = static_cast<float>(cf.yHeight) / 20.0f;
        wchar_t buf[16]{};
        if (std::abs(pt - std::round(pt)) < 0.05f) {
            swprintf_s(buf, L"%d", static_cast<int>(std::round(pt)));
        } else {
            swprintf_s(buf, L"%.1f", pt);
        }
        SetWindowTextW(combo_size_, buf);
    }

    auto set_chk = [](HWND btn, bool on) {
        SendMessageW(btn, BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0);
    };
    set_chk(btn_bold_, (cf.dwMask & CFM_BOLD) && (cf.dwEffects & CFE_BOLD));
    set_chk(btn_italic_, (cf.dwMask & CFM_ITALIC) && (cf.dwEffects & CFE_ITALIC));
    set_chk(btn_under_, (cf.dwMask & CFM_UNDERLINE) && (cf.dwEffects & CFE_UNDERLINE));
    set_chk(btn_strike_, (cf.dwMask & CFM_STRIKEOUT) && (cf.dwEffects & CFE_STRIKEOUT));

    PARAFORMAT2 pf{};
    pf.cbSize = sizeof(pf);
    SendMessageW(st->editor, EM_GETPARAFORMAT, 0, reinterpret_cast<LPARAM>(&pf));
    set_chk(btn_align_l_, pf.wAlignment == PFA_LEFT || pf.wAlignment == 0);
    set_chk(btn_align_c_, pf.wAlignment == PFA_CENTER);
    set_chk(btn_align_r_, pf.wAlignment == PFA_RIGHT);
    set_chk(btn_align_j_, pf.wAlignment == PFA_JUSTIFY);
    set_chk(btn_bullet_, pf.wNumbering == PFN_BULLET);
    set_chk(btn_number_, pf.wNumbering >= PFN_ARABIC);

    syncing_toolbar_ = false;
    update_status_bar();
}

// ---------------------------------------------------------------------------
// Formatting Actions
// ---------------------------------------------------------------------------
void MainWindow::set_font_family(const std::wstring& family) {
    HWND ed = current_editor();
    if (!ed || family.empty()) return;
    CHARFORMAT2W cf{};
    cf.cbSize = sizeof(cf);
    cf.dwMask = CFM_FACE;
    wcsncpy_s(cf.szFaceName, family.c_str(), _TRUNCATE);
    SendMessageW(ed, EM_SETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&cf));
    SetFocus(ed);
    sync_ui_from_current_tab();
}

void MainWindow::set_font_size(float pt) {
    HWND ed = current_editor();
    if (!ed || pt < 4.0f || pt > 200.0f) return;
    CHARFORMAT2W cf{};
    cf.cbSize = sizeof(cf);
    cf.dwMask = CFM_SIZE;
    cf.yHeight = static_cast<LONG>(std::lround(pt * 20.0f));
    SendMessageW(ed, EM_SETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&cf));
    SetFocus(ed);
    sync_ui_from_current_tab();
}

static void toggle_char_effect(HWND ed, DWORD mask, DWORD effect) {
    if (!ed) return;
    CHARFORMAT2W cf{};
    cf.cbSize = sizeof(cf);
    SendMessageW(ed, EM_GETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&cf));
    bool on = ((cf.dwMask & mask) && (cf.dwEffects & effect));
    CHARFORMAT2W next{};
    next.cbSize = sizeof(next);
    next.dwMask = mask;
    next.dwEffects = on ? 0 : effect;
    SendMessageW(ed, EM_SETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&next));
}

void MainWindow::toggle_bold() {
    toggle_char_effect(current_editor(), CFM_BOLD, CFE_BOLD);
    if (current_editor()) SetFocus(current_editor());
    sync_ui_from_current_tab();
}

void MainWindow::toggle_italic() {
    toggle_char_effect(current_editor(), CFM_ITALIC, CFE_ITALIC);
    if (current_editor()) SetFocus(current_editor());
    sync_ui_from_current_tab();
}

void MainWindow::toggle_underline() {
    toggle_char_effect(current_editor(), CFM_UNDERLINE, CFE_UNDERLINE);
    if (current_editor()) SetFocus(current_editor());
    sync_ui_from_current_tab();
}

void MainWindow::toggle_strike() {
    toggle_char_effect(current_editor(), CFM_STRIKEOUT, CFE_STRIKEOUT);
    if (current_editor()) SetFocus(current_editor());
    sync_ui_from_current_tab();
}

void MainWindow::set_text_color(COLORREF color) {
    HWND ed = current_editor();
    if (!ed) return;
    CHARFORMAT2W cf{};
    cf.cbSize = sizeof(cf);
    cf.dwMask = CFM_COLOR;
    cf.dwEffects = 0;
    cf.crTextColor = color;
    SendMessageW(ed, EM_SETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&cf));
    SetFocus(ed);
}

void MainWindow::set_highlight_color(COLORREF color, bool clear_bg) {
    HWND ed = current_editor();
    if (!ed) return;
    CHARFORMAT2W cf{};
    cf.cbSize = sizeof(cf);
    cf.dwMask = CFM_BACKCOLOR;
    if (clear_bg) {
        cf.dwEffects = CFE_AUTOBACKCOLOR;
    } else {
        cf.dwEffects = 0;
        cf.crBackColor = color;
    }
    SendMessageW(ed, EM_SETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&cf));
    SetFocus(ed);
}

void MainWindow::clear_formatting() {
    HWND ed = current_editor();
    if (!ed) return;
    CHARFORMAT2W cf{};
    cf.cbSize = sizeof(cf);
    cf.dwMask = CFM_FACE | CFM_SIZE | CFM_BOLD | CFM_ITALIC | CFM_UNDERLINE | CFM_STRIKEOUT | CFM_COLOR | CFM_BACKCOLOR;
    cf.dwEffects = CFE_AUTOBACKCOLOR;
    cf.yHeight = 12 * 20;
    cf.crTextColor = RGB(0x1E, 0x29, 0x3B);
    wcscpy_s(cf.szFaceName, L"Microsoft YaHei");
    SendMessageW(ed, EM_SETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&cf));
    SetFocus(ed);
    sync_ui_from_current_tab();
}

void MainWindow::set_alignment(int align) {
    HWND ed = current_editor();
    if (!ed) return;
    PARAFORMAT2 pf{};
    pf.cbSize = sizeof(pf);
    pf.dwMask = PFM_ALIGNMENT;
    switch (align) {
    case 1: pf.wAlignment = PFA_CENTER; break;
    case 2: pf.wAlignment = PFA_RIGHT; break;
    case 3: pf.wAlignment = PFA_JUSTIFY; break;
    default: pf.wAlignment = PFA_LEFT; break;
    }
    SendMessageW(ed, EM_SETPARAFORMAT, 0, reinterpret_cast<LPARAM>(&pf));
    SetFocus(ed);
    sync_ui_from_current_tab();
}

void MainWindow::apply_heading_style(int level) {
    HWND ed = current_editor();
    if (!ed) return;
    CHARRANGE cr{};
    SendMessageW(ed, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&cr));
    if (cr.cpMin == cr.cpMax) {
        LONG line = static_cast<LONG>(SendMessageW(ed, EM_EXLINEFROMCHAR, 0, cr.cpMin));
        LONG start = static_cast<LONG>(SendMessageW(ed, EM_LINEINDEX, static_cast<WPARAM>(line), 0));
        LONG len = static_cast<LONG>(SendMessageW(ed, EM_LINELENGTH, start, 0));
        CHARRANGE line_cr{start, start + len};
        SendMessageW(ed, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&line_cr));
    }

    CHARFORMAT2W cf{};
    cf.cbSize = sizeof(cf);
    cf.dwMask = CFM_SIZE | CFM_BOLD;
    float pt = 12.0f;
    if (level == 1) pt = 22.0f;
    else if (level == 2) pt = 16.0f;
    else if (level == 3) pt = 13.5f;
    cf.yHeight = static_cast<LONG>(std::lround(pt * 20.0f));
    cf.dwEffects = (level > 0) ? CFE_BOLD : 0;
    SendMessageW(ed, EM_SETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&cf));
    SetFocus(ed);
    sync_ui_from_current_tab();
}

void MainWindow::toggle_list(int list_type) {
    HWND ed = current_editor();
    if (!ed) return;
    PARAFORMAT2 cur{};
    cur.cbSize = sizeof(cur);
    SendMessageW(ed, EM_GETPARAFORMAT, 0, reinterpret_cast<LPARAM>(&cur));

    WORD target = (list_type == 2) ? PFN_ARABIC : PFN_BULLET;
    bool turn_off = (list_type == 1 && cur.wNumbering == PFN_BULLET) ||
                    (list_type == 2 && cur.wNumbering >= PFN_ARABIC);

    PARAFORMAT2 pf{};
    pf.cbSize = sizeof(pf);
    pf.dwMask = PFM_NUMBERING | PFM_OFFSET | PFM_STARTINDENT;
    if (turn_off) {
        pf.wNumbering = 0;
        pf.dxStartIndent = 0;
        pf.dxOffset = 0;
    } else {
        pf.wNumbering = target;
        pf.dxStartIndent = 360;
        pf.dxOffset = 360;
    }
    SendMessageW(ed, EM_SETPARAFORMAT, 0, reinterpret_cast<LPARAM>(&pf));
    SetFocus(ed);
    sync_ui_from_current_tab();
}

void MainWindow::set_zoom_percent(int percent) {
    int idx = current_tab_index();
    if (idx < 0) return;
    percent = std::clamp(percent, 50, 200);
    TabState& st = tabs_[static_cast<size_t>(idx)];
    st.zoom_num = percent;
    st.zoom_den = 100;
    SendMessageW(st.editor, EM_SETZOOM, percent, 100);
    update_status_bar();
}

// ---------------------------------------------------------------------------
// Command & Notification Routing
// ---------------------------------------------------------------------------
void MainWindow::on_command(int id, int code, HWND ctrl) {
    if (syncing_toolbar_) return;

    switch (id) {
    case IDM_FILE_NEW:
    case IDC_BTN_TAB_NEW:
        new_tab();
        return;
    case IDM_FILE_OPEN:
        show_open_dialog();
        return;
    case IDM_FILE_SAVE:
        save_current();
        return;
    case IDM_FILE_SAVE_AS:
        save_current_as();
        return;
    case IDM_FILE_EXPORT_PDF:
        export_pdf_current();
        return;
    case IDM_FILE_CONVERT:
    case IDM_TOOLS_CONVERT: {
        show_convert_dialog(hwnd_, [this]() -> ActiveDocumentInfo {
            const TabState* st = current_tab();
            if (!st) return {};
            return {st->editor, st->title(), st->file_path,
                    st->has_cached_model ? &st->cached_model : nullptr,
                    st->edited_since_load};
        });
        return;
    }
    case IDM_FILE_CLOSE_TAB:
    case IDC_BTN_TAB_CLOSE:
        close_tab(current_tab_index(), true);
        return;
    case IDM_FILE_EXIT:
        PostMessageW(hwnd_, WM_CLOSE, 0, 0);
        return;

    case IDM_EDIT_UNDO:
        if (current_editor()) SendMessageW(current_editor(), EM_UNDO, 0, 0);
        return;
    case IDM_EDIT_REDO:
        if (current_editor()) SendMessageW(current_editor(), EM_REDO, 0, 0);
        return;
    case IDM_EDIT_CUT:
        if (current_editor()) SendMessageW(current_editor(), WM_CUT, 0, 0);
        return;
    case IDM_EDIT_COPY:
        if (current_editor()) SendMessageW(current_editor(), WM_COPY, 0, 0);
        return;
    case IDM_EDIT_PASTE:
        if (current_editor()) SendMessageW(current_editor(), WM_PASTE, 0, 0);
        return;
    case IDM_EDIT_SELECT_ALL:
        if (current_editor()) SendMessageW(current_editor(), EM_SETSEL, 0, -1);
        return;
    case IDM_EDIT_FIND:
        if (!find_dlg_) {
            find_dlg_ = std::make_unique<FindReplaceDialog>([this]() { return current_editor(); });
        }
        find_dlg_->show(hwnd_);
        return;

    case IDM_FMT_BOLD: toggle_bold(); return;
    case IDM_FMT_ITALIC: toggle_italic(); return;
    case IDM_FMT_UNDERLINE: toggle_underline(); return;
    case IDM_FMT_STRIKE: toggle_strike(); return;
    case IDM_FMT_COLOR: show_color_dialog(false); return;
    case IDM_FMT_HIGHLIGHT: show_color_dialog(true); return;
    case IDM_FMT_CLEAR: clear_formatting(); return;
    case IDM_FMT_ALIGN_LEFT: set_alignment(0); return;
    case IDM_FMT_ALIGN_CENTER: set_alignment(1); return;
    case IDM_FMT_ALIGN_RIGHT: set_alignment(2); return;
    case IDM_FMT_ALIGN_JUSTIFY: set_alignment(3); return;
    case IDM_FMT_BULLET: toggle_list(1); return;
    case IDM_FMT_NUMBERED: toggle_list(2); return;

    case IDM_VIEW_ZOOM_IN:
        if (const auto* st = current_tab()) set_zoom_percent(st->zoom_num + 10);
        return;
    case IDM_VIEW_ZOOM_OUT:
        if (const auto* st = current_tab()) set_zoom_percent(st->zoom_num - 10);
        return;
    case IDM_VIEW_ZOOM_RESET:
        set_zoom_percent(100);
        return;

    case IDM_TOOLS_STATS:
        show_stats_dialog();
        return;
    case IDM_HELP_ABOUT:
        show_about_dialog();
        return;

    case IDC_COMBO_HEADING:
        if (code == CBN_SELCHANGE) {
            int sel = static_cast<int>(SendMessageW(combo_heading_, CB_GETCURSEL, 0, 0));
            if (sel >= 0 && sel <= 3) apply_heading_style(sel);
        }
        return;
    case IDC_COMBO_FONT:
        if (code == CBN_SELCHANGE) {
            int sel = static_cast<int>(SendMessageW(combo_font_, CB_GETCURSEL, 0, 0));
            if (sel != CB_ERR) {
                int len = static_cast<int>(SendMessageW(combo_font_, CB_GETLBTEXTLEN, sel, 0));
                if (len > 0) {
                    std::wstring family(static_cast<size_t>(len + 1), L'\0');
                    SendMessageW(combo_font_, CB_GETLBTEXT, sel, reinterpret_cast<LPARAM>(family.data()));
                    family.resize(static_cast<size_t>(len));
                    set_font_family(family);
                }
            }
        }
        return;
    case IDC_COMBO_SIZE:
        if (code == CBN_SELCHANGE) {
            int sel = static_cast<int>(SendMessageW(combo_size_, CB_GETCURSEL, 0, 0));
            if (sel != CB_ERR) {
                int len = static_cast<int>(SendMessageW(combo_size_, CB_GETLBTEXTLEN, sel, 0));
                if (len > 0) {
                    std::wstring sz(static_cast<size_t>(len + 1), L'\0');
                    SendMessageW(combo_size_, CB_GETLBTEXT, sel, reinterpret_cast<LPARAM>(sz.data()));
                    sz.resize(static_cast<size_t>(len));
                    try { set_font_size(std::stof(sz)); } catch (...) {}
                }
            }
        } else if (code == CBN_KILLFOCUS) {
            std::wstring sz = get_combo_text(combo_size_);
            try { set_font_size(std::stof(sz)); } catch (...) {}
        }
        return;
    }

    // RichEdit EN_CHANGE notification
    if (id >= IDC_RICHEDIT_BASE && code == EN_CHANGE) {
        auto it = std::find_if(tabs_.begin(), tabs_.end(), [ctrl](const TabState& tab) { return tab.editor == ctrl; });
        if (it == tabs_.end()) return;
        const int idx = static_cast<int>(it - tabs_.begin());
        it->edited_since_load = true;
        if (!it->modified) {
            it->modified = true;
            update_tab_label(idx);
            if (idx == current_tab_index())
                SetWindowTextW(hwnd_, (it->tab_label() + L" - oaiof (Open AI Office)").c_str());
        }
        update_status_bar();
    }
}

void MainWindow::on_notify(NMHDR* nm) {
    if (!nm) return;
    if (nm->idFrom == static_cast<UINT_PTR>(IDC_TAB_CTRL) && nm->code == TCN_SELCHANGE) {
        int sel = TabCtrl_GetCurSel(tab_ctrl_);
        for (size_t i = 0; i < tabs_.size(); ++i) {
            ShowWindow(tabs_[i].editor, static_cast<int>(i) == sel ? SW_SHOW : SW_HIDE);
        }
        if (sel >= 0 && sel < static_cast<int>(tabs_.size())) {
            SetFocus(tabs_[static_cast<size_t>(sel)].editor);
        }
        sync_ui_from_current_tab();
        return;
    }
    if (nm->code == EN_SELCHANGE) {
        sync_ui_from_current_tab();
    }
}

void MainWindow::show_open_dialog() {
    wchar_t buf[MAX_PATH]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = kClassicOpenFilter;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) {
        open_path(buf);
    }
}

void MainWindow::show_color_dialog(bool is_highlight) {
    static COLORREF custom_colors[16]{};
    CHOOSECOLORW cc{};
    cc.lStructSize = sizeof(cc);
    cc.hwndOwner = hwnd_;
    cc.rgbResult = is_highlight ? RGB(0xFE, 0xF0, 0x8A) : RGB(0x1E, 0x29, 0x3B);
    cc.lpCustColors = custom_colors;
    cc.Flags = CC_FULLOPEN | CC_RGBINIT;
    if (ChooseColorW(&cc)) {
        if (is_highlight) {
            set_highlight_color(cc.rgbResult, false);
        } else {
            set_text_color(cc.rgbResult);
        }
    }
}

void MainWindow::show_stats_dialog() {
    const TabState* st = current_tab();
    if (!st || !st->editor) return;
    DocumentModel model = (st->has_cached_model && !st->edited_since_load)
        ? st->cached_model
        : extract_model_from_richedit(st->editor);
    DocumentStats stats = model.compute_stats();
    std::wstring msg =
        L"文档名称：" + st->title() + L"\n"
        L"词/字数（中文单字 + 英文词）：" + std::to_wstring(stats.words) + L"\n"
        L"总字符数（含空白）：" + std::to_wstring(stats.total_chars) + L"\n"
        L"非空白字符数：" + std::to_wstring(stats.non_space_chars) + L"\n"
        L"有效段落数：" + std::to_wstring(stats.paragraphs) + L"\n"
        L"表格数量：" + std::to_wstring(model.table_count()) + L"\n"
        L"内嵌图片数量：" + std::to_wstring(model.image_count());
    MessageBoxW(hwnd_, msg.c_str(), L"文档字数统计 - oaiof", MB_ICONINFORMATION);
}

void MainWindow::show_about_dialog() {
    MessageBoxW(
        hwnd_,
        L"oaiof (Open AI Office) · 经典编辑器\n\n"
        L"支持 DOCX、RTF、HTML、Markdown、TXT 编辑及 PDF 导出。\n"
        L"工作簿、演示文稿与 PDF 的内容导入后请另存副本。\n"
        L"部分旧版格式的转换需要安装 LibreOffice。",
        L"关于 oaiof",
        MB_ICONINFORMATION);
}

} // namespace oaiof
