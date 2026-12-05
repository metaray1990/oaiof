#include <windows.h>
#include <ole2.h>
#include <shellapi.h>
#include <cstdio>
#include <string>
#include <vector>

#include "core/document_model.hpp"
#include "io/converter.hpp"
#include "ui/main_window.hpp"
#include "ui/richedit_bridge.hpp"
#include "webview2_window.hpp"

namespace {

bool win32_pdf_hook(const oaiof::DocumentModel& model, const std::string& pdf_path_utf8, void* native_handle) {
    HWND editor_hwnd = reinterpret_cast<HWND>(native_handle);
    std::wstring pdf_w = oaiof::utf8_to_wide(pdf_path_utf8);
    if (editor_hwnd) {
        return oaiof::export_richedit_to_pdf_printer(editor_hwnd, pdf_w, nullptr);
    }
    HWND hidden = oaiof::create_hidden_richedit();
    if (!hidden) return false;
    oaiof::load_model_into_richedit(hidden, model);
    bool ok = oaiof::export_richedit_to_pdf_printer(hidden, pdf_w, nullptr);
    DestroyWindow(hidden);
    return ok;
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int nCmdShow) {
    OleInitialize(nullptr);
    oaiof::set_platform_pdf_hook(win32_pdf_hook);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::wstring> files;

    bool is_convert = false;
    bool force_classic = false;
    std::wstring src_path;
    std::wstring dst_path;

    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg == L"--convert" && i + 2 < argc) {
            is_convert = true;
            src_path = argv[++i];
            dst_path = argv[++i];
            break;
        }
        if (arg == L"--classic") {
            force_classic = true;
            continue;
        }
        files.push_back(arg);
    }
    if (argv) LocalFree(argv);

    if (is_convert) {
        oaiof::ensure_richedit_loaded();
        std::string err;
        if (!oaiof::convert_file(src_path, dst_path, &err)) {
            if (AttachConsole(ATTACH_PARENT_PROCESS)) {
                FILE* fp = nullptr;
                freopen_s(&fp, "CONERR$", "w", stderr);
                std::fprintf(stderr, "[oaiof] convert failed: %s\n", err.c_str());
            }
            OleUninitialize();
            return 2;
        }
        if (AttachConsole(ATTACH_PARENT_PROCESS)) {
            FILE* fp = nullptr;
            freopen_s(&fp, "CONOUT$", "w", stdout);
            std::fprintf(stdout, "[oaiof] converted successfully.\n");
        }
        OleUninitialize();
        return 0;
    }

    if (!force_classic) {
        oaiof::WebView2Window wv2;
        if (wv2.create(nCmdShow, files)) {
            MSG msg{};
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            OleUninitialize();
            return static_cast<int>(msg.wParam);
        }
    }

    // Fallback to native Win32 RichEdit UI when WebView2 Runtime is unavailable or --classic is requested
    oaiof::MainWindow window;
    if (!window.create(nCmdShow, files)) {
        MessageBoxW(nullptr, L"无法初始化 oaiof 主窗口。", L"启动失败", MB_ICONERROR);
        OleUninitialize();
        return 1;
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        HWND find_hwnd = window.find_dialog_hwnd();
        if (find_hwnd && IsWindowVisible(find_hwnd) && IsDialogMessageW(find_hwnd, &msg)) {
            continue;
        }
        if (window.accel() && TranslateAcceleratorW(window.hwnd(), window.accel(), &msg)) {
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    OleUninitialize();
    return static_cast<int>(msg.wParam);
}
