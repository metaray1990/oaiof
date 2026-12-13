#include <gtk/gtk.h>
#include <webkit2/webkit2.h>

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#include "mcp/mcp_server.hpp"
#include "mcp/json_lite.hpp"
#include "oaiof_c_api.h"
#include "oaiof_ui_html.hpp"

namespace {

struct LinuxAppState {
    GtkWidget* window = nullptr;
    WebKitWebView* webview = nullptr;
    std::vector<std::string> pending_files;
    bool ready = false;
};

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (unsigned char c : s) {
        switch (c) {
        case '\\': out += "\\\\"; break;
        case '"': out += "\\\""; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buf[8]{};
                std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                out += buf;
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    return out;
}

void run_js(LinuxAppState* st, const std::string& script) {
#if WEBKIT_CHECK_VERSION(2, 40, 0)
    webkit_web_view_evaluate_javascript(st->webview, script.c_str(), -1, nullptr, nullptr, nullptr, nullptr, nullptr);
#else
    webkit_web_view_run_javascript(st->webview, script.c_str(), nullptr, nullptr, nullptr);
#endif
}

void open_file_in_ui(LinuxAppState* st, const std::string& path) {
    char* html = nullptr;
    char* err = nullptr;
    int rc = oaiof_load_file_to_html(path.c_str(), &html, &err);
    if (rc == 0 && html) {
        std::string title = std::filesystem::path(path).filename().string();
        std::string js = "window.oaiofHost.openDocument(\"" + json_escape(path) + "\", \"" +
                         json_escape(title) + "\", \"" + json_escape(html) + "\");";
        run_js(st, js);
    } else if (err) {
        GtkWidget* dlg = gtk_message_dialog_new(
            GTK_WINDOW(st->window), GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_OK,
            "打开失败: %s", err);
        gtk_dialog_run(GTK_DIALOG(dlg));
        gtk_widget_destroy(dlg);
    }
    oaiof_free_string(html);
    oaiof_free_string(err);
}

std::string choose_open_file(GtkWindow* parent) {
    GtkWidget* dlg = gtk_file_chooser_dialog_new(
        "打开文档", parent, GTK_FILE_CHOOSER_ACTION_OPEN,
        "取消", GTK_RESPONSE_CANCEL, "打开", GTK_RESPONSE_ACCEPT, nullptr);
    GtkFileFilter* filter = gtk_file_filter_new();
    gtk_file_filter_set_name(filter, "所有支持的文档、工作簿、演示文稿和 PDF");
    for (const char* pat : {
            "*.docx", "*.xlsx", "*.pptx", "*.pdf", "*.csv", "*.tsv", "*.rtf", "*.html",
            "*.htm", "*.md", "*.markdown", "*.txt", "*.docm", "*.dotx", "*.dotm", "*.xlsm",
            "*.xltx", "*.xltm", "*.pptm", "*.potx", "*.potm", "*.ppsx", "*.ppsm", "*.doc",
            "*.dot", "*.odt", "*.ott", "*.fodt", "*.wps", "*.wpd", "*.sxw", "*.abw",
            "*.xls", "*.xlsb", "*.xlt", "*.ods", "*.ots", "*.fods", "*.et", "*.dbf",
            "*.dif", "*.slk", "*.sxc", "*.ppt", "*.pot", "*.pps", "*.odp", "*.otp",
            "*.fodp", "*.dps", "*.sxi"}) {
        std::string pattern;
        for (const char *p = pat; *p; ++p) {
            if (g_ascii_islower(*p)) {
                pattern += '[';
                pattern += *p;
                pattern += g_ascii_toupper(*p);
                pattern += ']';
            } else pattern += *p;
        }
        gtk_file_filter_add_pattern(filter, pattern.c_str());
    }
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dlg), filter);
    std::string chosen;
    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
        char* fname = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dlg));
        if (fname) { chosen = fname; g_free(fname); }
    }
    gtk_widget_destroy(dlg);
    return chosen;
}

std::string choose_save_file(GtkWindow* parent, const std::string& suggested_name) {
    GtkWidget* dlg = gtk_file_chooser_dialog_new(
        "保存文档", parent, GTK_FILE_CHOOSER_ACTION_SAVE,
        "取消", GTK_RESPONSE_CANCEL, "保存", GTK_RESPONSE_ACCEPT, nullptr);
    gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(dlg), TRUE);
    const std::string ext = std::filesystem::path(suggested_name).extension().string();
    gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(dlg), suggested_name.c_str());
    std::string chosen;
    while (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
        char* fname = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dlg));
        if (!fname) break;
        std::string filename = fname;
        g_free(fname);
        if (g_ascii_strcasecmp(std::filesystem::path(filename).extension().c_str(), ext.c_str()) == 0) {
            chosen = filename;
            break;
        }
        auto* warning = gtk_message_dialog_new(GTK_WINDOW(dlg), GTK_DIALOG_MODAL,
            GTK_MESSAGE_WARNING, GTK_BUTTONS_OK, "请选择扩展名为 %s 的文件。", ext.c_str());
        gtk_dialog_run(GTK_DIALOG(warning));
        gtk_widget_destroy(warning);
    }
    gtk_widget_destroy(dlg);
    return chosen;
}

void on_script_message(WebKitUserContentManager*, WebKitJavascriptResult* res, gpointer user_data) {
    auto* st = static_cast<LinuxAppState*>(user_data);
    JSCValue* val = webkit_javascript_result_get_js_value(res);
    if (!jsc_value_is_string(val)) return;
    char* raw = jsc_value_to_string(val);
    if (!raw) return;
    std::string msg = raw;
    g_free(raw);

    auto data = oaiof::Json::parse(msg);
    if (!data) return;
    const auto action = data->get_string("action");
    const auto req_id = data->get_string("reqId");

    if (action == "closeWindow") {
        st->ready = false;
        gtk_window_close(GTK_WINDOW(st->window));
        return;
    }

    if (action == "ready") {
        st->ready = true;
        run_js(st, "window.oaiofHost.setPlatformLabel('Ubuntu Linux (WebKitGTK)');");
        for (const auto& f : st->pending_files) {
            open_file_in_ui(st, f);
        }
        st->pending_files.clear();
        return;
    }

    if (action == "openDialog") {
        std::string path = choose_open_file(GTK_WINDOW(st->window));
        if (!path.empty()) open_file_in_ui(st, path);
        return;
    }

    if (action == "saveFile") {
        const auto source = data->get_string("path");
        const auto title = data->get_string("title", "document");
        const auto html = data->get_string("html");
        const auto forced_ext = data->get_string("forcedExt");
        std::string path = source;
        if (source.empty() || data->get_bool("isSaveAs")) {
            std::string sug = std::filesystem::path(title).stem().string();
            sug += forced_ext.empty() ? ".docx" : forced_ext;
            path = choose_save_file(GTK_WINDOW(st->window), sug);
            if (path.empty()) {
                run_js(st, "window.oaiofHost.onSaveCancelled(" + oaiof::Json(req_id).dump() + ");");
                return;
            }
        }
        std::error_code ec;
        if (data->get_bool("exportCopy") && !source.empty() && std::filesystem::equivalent(source, path, ec)) {
            run_js(st, "window.oaiofHost.onFileSaved(" + oaiof::Json(req_id).dump() + ",'','',false,'请选择其他文件导出副本');");
            return;
        }
        char* err = nullptr;
        int rc = oaiof_save_edited_html(html.c_str(), source.c_str(), path.c_str(), &err);
        std::string new_title = std::filesystem::path(path).filename().string();
        std::string js = "window.oaiofHost.onFileSaved(\"" + json_escape(req_id) + "\", \"" +
                         json_escape(path) + "\", \"" + json_escape(new_title) + "\", " +
                         (rc == 0 ? "true" : "false") + ", \"" + json_escape(err ? err : "") + "\");";
        oaiof_free_string(err);
        run_js(st, js);
        return;
    }

    if (action == "exportPdf") {
        const auto source = data->get_string("path");
        const auto title = data->get_string("title");
        const auto html = data->get_string("html");
        std::string sug = std::filesystem::path(title.empty() ? "document" : title).stem().string() + ".pdf";
        std::string dst = choose_save_file(GTK_WINDOW(st->window), sug);
        if (dst.empty()) return;
        char* err = nullptr;
        int rc = oaiof_save_edited_html(html.c_str(), source.c_str(), dst.c_str(), &err);
        std::string js = "window.oaiofHost.onExportDone(\"" + json_escape(req_id) + "\", " +
                         (rc == 0 ? "true" : "false") + ", \"" +
                         json_escape(rc == 0 ? dst : (err ? err : "导出失败")) + "\");";
        oaiof_free_string(err);
        run_js(st, js);
        return;
    }

    if (action == "convertDialog") {
        std::string target_ext = data->get_string("targetExt");
        if (target_ext.empty()) target_ext = ".pdf";
        std::string src = choose_open_file(GTK_WINDOW(st->window));
        if (src.empty()) return;
        std::string sug = std::filesystem::path(src).stem().string() + target_ext;
        std::string dst = choose_save_file(GTK_WINDOW(st->window), sug);
        if (dst.empty()) return;
        char* err = nullptr;
        int rc = oaiof_convert_file(src.c_str(), dst.c_str(), &err);
        std::string js = "window.oaiofHost.onExportDone(\"" + json_escape(req_id) + "\", " +
                         (rc == 0 ? "true" : "false") + ", \"" +
                         json_escape(rc == 0 ? dst : (err ? err : "转换失败")) + "\");";
        oaiof_free_string(err);
        run_js(st, js);
    }
}

gboolean on_window_close(GtkWidget*, GdkEvent*, gpointer user_data) {
    auto* st = static_cast<LinuxAppState*>(user_data);
    if (!st->ready) return FALSE;
    run_js(st, "window.oaiofHost.requestClose();");
    return TRUE;
}

} // namespace

int main(int argc, char** argv) {
    std::vector<std::string> files;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--mcp") == 0) {
            return oaiof::run_mcp_stdio_server();
        }
        if (std::strcmp(argv[i], "--convert") == 0 && i + 2 < argc) {
            char* err = nullptr;
            int rc = oaiof_convert_file(argv[i + 1], argv[i + 2], &err);
            if (rc == 0) {
                std::cout << "[oaiof] converted successfully: " << argv[i + 2] << "\n";
                return 0;
            }
            std::cerr << "[oaiof] convert failed: " << (err ? err : "unknown error") << "\n";
            oaiof_free_string(err);
            return 2;
        }
        files.emplace_back(argv[i]);
    }

    gtk_init(&argc, &argv);

    LinuxAppState st;
    st.pending_files = std::move(files);
    st.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(st.window), "oaiof - Open AI Office");
    gtk_window_set_default_size(GTK_WINDOW(st.window), 1220, 820);
    {
        std::error_code ec;
        auto exe_dir = std::filesystem::canonical("/proc/self/exe", ec).parent_path();
        const std::vector<std::filesystem::path> icon_candidates = {
            exe_dir / "res/metaray.svg",
            exe_dir / "res/oaiof.png",
            exe_dir.parent_path() / "res/metaray.svg",
            exe_dir.parent_path() / "res/oaiof.png",
            "res/metaray.svg",
            "res/oaiof.png",
        };
        for (const auto& p : icon_candidates) {
            if (!p.empty() && std::filesystem::exists(p, ec)) {
                if (gtk_window_set_icon_from_file(GTK_WINDOW(st.window), p.c_str(), nullptr)) {
                    break;
                }
            }
        }
    }
    g_signal_connect(st.window, "delete-event", G_CALLBACK(on_window_close), &st);
    g_signal_connect(st.window, "destroy", G_CALLBACK(gtk_main_quit), nullptr);

    WebKitUserContentManager* ucm = webkit_user_content_manager_new();
    webkit_user_content_manager_register_script_message_handler(ucm, "oaiof");
    g_signal_connect(ucm, "script-message-received::oaiof", G_CALLBACK(on_script_message), &st);

    st.webview = WEBKIT_WEB_VIEW(webkit_web_view_new_with_user_content_manager(ucm));
    gtk_container_add(GTK_CONTAINER(st.window), GTK_WIDGET(st.webview));
    webkit_web_view_load_html(st.webview, oaiof::embedded_ui_html_cstr(), "file:///oaiof/");

    gtk_widget_show_all(st.window);
    gtk_main();
    return 0;
}
