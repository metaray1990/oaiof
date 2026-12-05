#pragma once

#include <windows.h>
#include <memory>
#include <string>
#include <vector>

#include "core/document_model.hpp"
#include "ui/dialogs.hpp"

namespace oaiof {

struct TabState {
    HWND editor = nullptr;
    std::wstring file_path;
    int untitled_index = 1;
    bool modified = false;
    int zoom_num = 100;
    int zoom_den = 100;
    DocumentModel cached_model;
    bool has_cached_model = false;
    bool edited_since_load = false;

    std::wstring title() const;
    std::wstring tab_label() const;
};

class MainWindow {
public:
    MainWindow();
    ~MainWindow();

    bool create(int nCmdShow, const std::vector<std::wstring>& initial_files = {});
    HWND hwnd() const { return hwnd_; }
    HACCEL accel() const { return accel_; }
    HWND find_dialog_hwnd() const;

    // Document operations (also exercised by automated tests)
    int new_tab();
    bool open_path(const std::wstring& path);
    bool save_current();
    bool save_current_as();
    bool save_tab_to(int index, const std::wstring& path);
    bool export_pdf_current();
    bool close_tab(int index, bool prompt_if_modified = true);
    int tab_count() const { return static_cast<int>(tabs_.size()); }
    int current_tab_index() const;
    HWND current_editor() const;
    const TabState* current_tab() const;

    // Formatting operations
    void set_font_family(const std::wstring& family);
    void set_font_size(float pt);
    void toggle_bold();
    void toggle_italic();
    void toggle_underline();
    void toggle_strike();
    void set_text_color(COLORREF color);
    void set_highlight_color(COLORREF color, bool clear_bg = false);
    void clear_formatting();
    void set_alignment(int align); // 0=left, 1=center, 2=right, 3=justify
    void apply_heading_style(int level); // 0=normal, 1..3
    void toggle_list(int list_type); // 1=bullet, 2=numbered
    void set_zoom_percent(int percent);

private:
    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT handle_message(UINT msg, WPARAM wp, LPARAM lp);

    int scale(int px) const;
    void create_menu_bar();
    void create_accelerators();
    void create_toolbar_and_chrome();
    void populate_fonts();
    void layout_children();
    void sync_ui_from_current_tab();
    void update_tab_label(int index);
    void update_status_bar();

    void on_command(int id, int code, HWND ctrl);
    void on_notify(NMHDR* nm);
    void on_paint();
    bool confirm_save_tab(int index);

    void show_open_dialog();
    void show_color_dialog(bool is_highlight);
    void show_stats_dialog();
    void show_about_dialog();

    HWND hwnd_ = nullptr;
    HACCEL accel_ = nullptr;
    HFONT ui_font_ = nullptr;
    HFONT ui_font_bold_ = nullptr;
    HBRUSH brush_toolbar_ = nullptr;
    HBRUSH brush_canvas_ = nullptr;
    int dpi_ = 96;

    // Chrome & Toolbar controls
    HWND tab_ctrl_ = nullptr;
    HWND btn_tab_new_ = nullptr;
    HWND btn_tab_close_ = nullptr;
    HWND status_bar_ = nullptr;

    // Row 1 buttons
    HWND btn_new_ = nullptr, btn_open_ = nullptr, btn_save_ = nullptr, btn_save_as_ = nullptr;
    HWND btn_undo_ = nullptr, btn_redo_ = nullptr, btn_find_ = nullptr;
    HWND btn_pdf_ = nullptr, btn_convert_ = nullptr;

    // Row 2 controls
    HWND combo_heading_ = nullptr;
    HWND combo_font_ = nullptr;
    HWND combo_size_ = nullptr;
    HWND btn_bold_ = nullptr, btn_italic_ = nullptr, btn_under_ = nullptr, btn_strike_ = nullptr;
    HWND btn_color_ = nullptr, btn_hilite_ = nullptr, btn_clear_ = nullptr;
    HWND btn_align_l_ = nullptr, btn_align_c_ = nullptr, btn_align_r_ = nullptr, btn_align_j_ = nullptr;
    HWND btn_bullet_ = nullptr, btn_number_ = nullptr;

    RECT paper_rect_{};
    int toolbar_bottom_ = 0;

    std::vector<TabState> tabs_;
    int untitled_counter_ = 0;
    bool syncing_toolbar_ = false;
    std::unique_ptr<FindReplaceDialog> find_dlg_;
};

} // namespace oaiof
