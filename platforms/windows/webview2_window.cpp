#include "webview2_window.hpp"

#include <commdlg.h>
#include <shlobj.h>
#include <filesystem>
#include <string>
#include <vector>

#include "core/document_model.hpp"
#include "mcp/json_lite.hpp"
#include "oaiof_c_api.h"
#include "oaiof_ui_html.hpp"
#include "ui/resource_ids.hpp"

#ifdef OAIOF_HAS_WEBVIEW2
#include <shlwapi.h>
#include <wrl.h>
#include <WebView2.h>
#endif

namespace oaiof {

#ifdef OAIOF_HAS_WEBVIEW2

namespace {

constexpr wchar_t kWv2Class[] = L"OaiofWebView2WindowClass";
constexpr wchar_t kEditorUrl[] = L"https://oaiof.invalid/index.html";

// A stable origin lets the editor opt in to local draft recovery.
// Serve the embedded resource directly, without opening a web server.
void load_editor(ICoreWebView2* view, ICoreWebView2Environment* env) {
    using Microsoft::WRL::Callback;
    using Microsoft::WRL::ComPtr;
    auto serve = Callback<ICoreWebView2WebResourceRequestedEventHandler>(
        [environment = ComPtr<ICoreWebView2Environment>(env)](
            ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) -> HRESULT {
            ComPtr<IStream> stream;
            stream.Attach(SHCreateMemStream(kEmbeddedUiHtmlBytes,
                static_cast<UINT>(sizeof(kEmbeddedUiHtmlBytes) - 1)));
            if (!stream) return E_OUTOFMEMORY;
            ComPtr<ICoreWebView2WebResourceResponse> response;
            auto hr = environment->CreateWebResourceResponse(stream.Get(), 200, L"OK",
                L"Content-Type: text/html; charset=utf-8\r\nCache-Control: no-store", &response);
            return FAILED(hr) ? hr : args->put_Response(response.Get());
        });
    EventRegistrationToken token{};
    if (serve && SUCCEEDED(view->AddWebResourceRequestedFilter(kEditorUrl, COREWEBVIEW2_WEB_RESOURCE_CONTEXT_DOCUMENT)) &&
        SUCCEEDED(view->add_WebResourceRequested(serve.Get(), &token)) &&
        SUCCEEDED(view->Navigate(kEditorUrl))) return;
    view->NavigateToString(utf8_to_wide(embedded_ui_html_cstr()).c_str());
}

std::string json_escape_u8(const std::string& s) {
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

std::wstring get_webview2_user_data_dir() {
    wchar_t* appdata = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &appdata)) && appdata) {
        dir = std::wstring(appdata) + L"\\oaiof\\WebView2";
        CoTaskMemFree(appdata);
    } else {
        dir = L"oaiof_webview2_cache";
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir;
}

template <typename T> struct ComCallbackArg;
template <> struct ComCallbackArg<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler> {
    using Type = ICoreWebView2Environment*;
};
template <> struct ComCallbackArg<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler> {
    using Type = ICoreWebView2Controller*;
};
template <> struct ComCallbackArg<ICoreWebView2PrintToPdfCompletedHandler> {
    using Type = BOOL;
};

template <typename Interface, typename Fn>
class ComCallback final : public Interface {
public:
    explicit ComCallback(Fn fn) : ref_(1), fn_(std::move(fn)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, __uuidof(Interface))) {
            *ppv = static_cast<Interface*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&ref_)); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG next = InterlockedDecrement(&ref_);
        if (next <= 0) {
            delete this;
            return 0;
        }
        return static_cast<ULONG>(next);
    }

    HRESULT STDMETHODCALLTYPE Invoke(HRESULT hr, typename ComCallbackArg<Interface>::Type arg) override {
        return fn_(hr, arg);
    }

private:
    LONG ref_;
    Fn fn_;
};

template <typename Interface, typename Fn>
ComCallback<Interface, Fn>* make_com_callback(Fn fn) {
    return new ComCallback<Interface, Fn>(std::move(fn));
}

template <typename Fn>
class WebMsgCallback final : public ICoreWebView2WebMessageReceivedEventHandler {
public:
    explicit WebMsgCallback(Fn fn) : ref_(1), fn_(std::move(fn)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ICoreWebView2WebMessageReceivedEventHandler)) {
            *ppv = static_cast<ICoreWebView2WebMessageReceivedEventHandler*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&ref_)); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG next = InterlockedDecrement(&ref_);
        if (next <= 0) {
            delete this;
            return 0;
        }
        return static_cast<ULONG>(next);
    }
    HRESULT STDMETHODCALLTYPE Invoke(
        ICoreWebView2* sender, ICoreWebView2WebMessageReceivedEventArgs* args) override {
        return fn_(sender, args);
    }

private:
    LONG ref_;
    Fn fn_;
};

std::wstring open_file_dialog(HWND owner) {
    wchar_t buf[MAX_PATH]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter =
        L"所有支持的文档\0*.docx;*.xlsx;*.pptx;*.pdf;*.csv;*.tsv;*.rtf;*.html;*.htm;*.md;*.markdown;*.txt;*.docm;*.dotx;*.dotm;*.xlsm;*.xltx;*.xltm;*.pptm;*.potx;*.potm;*.ppsx;*.ppsm;*.doc;*.dot;*.odt;*.ott;*.fodt;*.wps;*.wpd;*.sxw;*.abw;*.xls;*.xlsb;*.xlt;*.ods;*.ots;*.fods;*.et;*.dbf;*.dif;*.slk;*.sxc;*.ppt;*.pot;*.pps;*.odp;*.otp;*.fodp;*.dps;*.sxi\0"
        L"Word 与文本\0*.docx;*.doc;*.docm;*.dot;*.dotm;*.dotx;*.odt;*.rtf;*.html;*.htm;*.md;*.markdown;*.txt\0"
        L"工作簿\0*.xlsx;*.xls;*.xlsb;*.xlsm;*.xlt;*.xltm;*.xltx;*.ods;*.csv;*.tsv\0"
        L"演示文稿\0*.pptx;*.ppt;*.pptm;*.pot;*.potx;*.potm;*.pps;*.ppsx;*.ppsm;*.odp\0"
        L"PDF\0*.pdf\0所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    return GetOpenFileNameW(&ofn) ? std::wstring(buf) : L"";
}

std::wstring save_file_dialog(HWND owner, const std::wstring& stem, const std::wstring& ext) {
    std::wstring filter = L"*" + ext;
    filter.push_back(L'\0');
    filter += L"*" + ext;
    filter.push_back(L'\0');
    wchar_t buf[MAX_PATH]{};
    wcsncpy_s(buf, (stem + ext).c_str(), _TRUNCATE);
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = filter.c_str();
    ofn.lpstrFile = buf;
    ofn.lpstrDefExt = ext.empty() ? nullptr : ext.c_str() + 1;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    while (GetSaveFileNameW(&ofn)) {
        if (_wcsicmp(std::filesystem::path(buf).extension().c_str(), ext.c_str()) == 0) return buf;
        MessageBoxW(owner, (L"请选择扩展名为 " + ext + L" 的文件。").c_str(), L"格式不匹配", MB_ICONWARNING);
    }
    return {};
}

} // namespace

struct WebView2Window::Impl {
    HWND hwnd = nullptr;
    ICoreWebView2Controller* controller = nullptr;
    ICoreWebView2* webview = nullptr;
    std::vector<std::wstring> pending_files;
    bool ready = false;

    void run_js(const std::string& js_u8) {
        if (!webview) return;
        std::wstring js_w = utf8_to_wide(js_u8);
        webview->ExecuteScript(js_w.c_str(), nullptr);
    }

    void open_file_in_ui(const std::wstring& path_w) {
        std::string path_u8 = wide_to_utf8(path_w);
        char* html = nullptr;
        char* err = nullptr;
        int rc = oaiof_load_file_to_html(path_u8.c_str(), &html, &err);
        if (rc == 0 && html) {
            std::string title_u8 = wide_to_utf8(std::filesystem::path(path_w).filename().wstring());
            std::string js = "window.oaiofHost.openDocument(\"" + json_escape_u8(path_u8) + "\", \"" +
                             json_escape_u8(title_u8) + "\", \"" + json_escape_u8(html) + "\");";
            run_js(js);
        } else if (err) {
            MessageBoxW(hwnd, utf8_to_wide(err).c_str(), L"打开失败", MB_ICONERROR);
        }
        oaiof_free_string(html);
        oaiof_free_string(err);
    }

    void handle_web_message(const std::string& msg) {
        auto data = Json::parse(msg);
        if (!data) return;
        std::string action = data->get_string("action");
        std::string req_id = data->get_string("reqId");

        if (action == "ready") {
            ready = true;
            run_js("window.oaiofHost.setPlatformLabel('Windows 11 (WebView2)');");
            for (const auto& f : pending_files) open_file_in_ui(f);
            pending_files.clear();
            return;
        }
        if (action == "closeWindow") {
            ready = false;
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            return;
        }

        if (action == "openDialog") {
            std::wstring chosen = open_file_dialog(hwnd);
            if (!chosen.empty()) open_file_in_ui(chosen);
            return;
        }

        if (action == "saveFile") {
            const auto path_u8 = data->get_string("path");
            const auto title_u8 = data->get_string("title", "document");
            const auto html_u8 = data->get_string("html");
            const auto source = utf8_to_wide(path_u8);
            std::wstring target_w = source;
            if (source.empty() || data->get_bool("isSaveAs")) {
                const auto stem = std::filesystem::path(utf8_to_wide(title_u8)).stem().wstring();
                const auto ext = data->get_string("forcedExt");
                target_w = save_file_dialog(hwnd, stem, ext.empty() ? L".docx" : utf8_to_wide(ext));
                if (target_w.empty()) {
                    run_js("window.oaiofHost.onSaveCancelled(" + Json(req_id).dump() + ");");
                    return;
                }
            }

            std::error_code ec;
            if (data->get_bool("exportCopy") && !source.empty() && std::filesystem::equivalent(source, target_w, ec)) {
                run_js("window.oaiofHost.onFileSaved(" + Json(req_id).dump() + ",'','',false,'请选择其他文件导出副本');");
                return;
            }
            std::string dst_u8 = wide_to_utf8(target_w);
            char* err = nullptr;
            int rc = oaiof_save_edited_html(html_u8.c_str(), path_u8.c_str(), dst_u8.c_str(), &err);
            std::string new_title = wide_to_utf8(std::filesystem::path(target_w).filename().wstring());
            std::string js = "window.oaiofHost.onFileSaved(\"" + json_escape_u8(req_id) + "\", \"" +
                             json_escape_u8(dst_u8) + "\", \"" + json_escape_u8(new_title) + "\", " +
                             (rc == 0 ? "true" : "false") + ", \"" + json_escape_u8(err ? err : "") + "\");";
            oaiof_free_string(err);
            run_js(js);
            return;
        }

        if (action == "exportPdf") {
            const auto title_u8 = data->get_string("title");
            const auto html_u8 = data->get_string("html");
            const auto source = data->get_string("path");
            std::wstring stem = std::filesystem::path(utf8_to_wide(title_u8.empty() ? "document" : title_u8)).stem().wstring();
            std::wstring pdf_w = save_file_dialog(hwnd, stem, L".pdf");
            if (pdf_w.empty()) return;
            std::error_code ec;
            if (!source.empty() && std::filesystem::equivalent(utf8_to_wide(source), pdf_w, ec)) {
                run_js("window.oaiofHost.onExportDone(" + Json(req_id).dump() + ",false,'请选择其他文件导出 PDF');");
                return;
            }

            ICoreWebView2_7* wv7 = nullptr;
            // Browser printing cannot include the original embedded files.
            if (!data->get_bool("hasMedia") && webview && SUCCEEDED(webview->QueryInterface(IID_PPV_ARGS(&wv7))) && wv7) {
                std::string pdf_u8 = wide_to_utf8(pdf_w);
                auto* pdf_cb = make_com_callback<ICoreWebView2PrintToPdfCompletedHandler>(
                    [this, req_id, pdf_u8](HRESULT hr, BOOL is_ok) -> HRESULT {
                        bool ok = SUCCEEDED(hr) && is_ok;
                        std::string js = "window.oaiofHost.onExportDone(\"" + json_escape_u8(req_id) + "\", " +
                                         (ok ? "true" : "false") + ", \"" +
                                         json_escape_u8(ok ? pdf_u8 : "WebView2 PrintToPdf 失败") + "\");";
                        run_js(js);
                        return S_OK;
                    });
                HRESULT phr = wv7->PrintToPdf(pdf_w.c_str(), nullptr, pdf_cb);
                pdf_cb->Release();
                wv7->Release();
                if (SUCCEEDED(phr)) return;
            }

            char* err = nullptr;
            std::string pdf_u8 = wide_to_utf8(pdf_w);
            int rc = oaiof_save_edited_html(html_u8.c_str(), source.c_str(), pdf_u8.c_str(), &err);
            std::string js = "window.oaiofHost.onExportDone(\"" + json_escape_u8(req_id) + "\", " +
                             (rc == 0 ? "true" : "false") + ", \"" +
                             json_escape_u8(rc == 0 ? pdf_u8 : (err ? err : "导出失败")) + "\");";
            oaiof_free_string(err);
            run_js(js);
            return;
        }

        if (action == "convertDialog") {
            std::string target_ext = data->get_string("targetExt");
            if (target_ext.empty()) target_ext = ".pdf";
            std::wstring src_w = open_file_dialog(hwnd);
            if (src_w.empty()) return;
            std::wstring ext_w = utf8_to_wide(target_ext);
            std::wstring stem = std::filesystem::path(src_w).stem().wstring();
            std::wstring dst_w = save_file_dialog(hwnd, stem, ext_w);
            if (dst_w.empty()) return;

            char* err = nullptr;
            std::string dst_u8 = wide_to_utf8(dst_w);
            int rc = oaiof_convert_file(wide_to_utf8(src_w).c_str(), dst_u8.c_str(), &err);
            std::string js = "window.oaiofHost.onExportDone(\"" + json_escape_u8(req_id) + "\", " +
                             (rc == 0 ? "true" : "false") + ", \"" +
                             json_escape_u8(rc == 0 ? dst_u8 : (err ? err : "转换失败")) + "\");";
            oaiof_free_string(err);
            run_js(js);
        }
    }

    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        Impl* self = nullptr;
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            self = reinterpret_cast<Impl*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            self->hwnd = hwnd;
        } else {
            self = reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        if (self) {
            switch (msg) {
            case WM_CLOSE:
                if (self->ready && self->webview) {
                    self->run_js("window.oaiofHost.requestClose();");
                    return 0;
                }
                break;
            case WM_SIZE:
                if (self->controller) {
                    RECT rc{};
                    GetClientRect(hwnd, &rc);
                    self->controller->put_Bounds(rc);
                }
                return 0;
            case WM_DESTROY:
                if (self->webview) { self->webview->Release(); self->webview = nullptr; }
                if (self->controller) { self->controller->Close(); self->controller->Release(); self->controller = nullptr; }
                self->hwnd = nullptr;
                PostQuitMessage(0);
                return 0;
            }
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
};

WebView2Window::WebView2Window() : impl_(new Impl()) {}
WebView2Window::~WebView2Window() {
    if (impl_ && impl_->hwnd) {
        DestroyWindow(impl_->hwnd);
    }
    delete impl_;
}

bool WebView2Window::create(int nCmdShow, const std::vector<std::wstring>& initial_files) {
    LPWSTR ver = nullptr;
    if (FAILED(GetAvailableCoreWebView2BrowserVersionString(nullptr, &ver)) || !ver) {
        return false;
    }
    CoTaskMemFree(ver);

    HINSTANCE hi = GetModuleHandleW(nullptr);
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = Impl::wnd_proc;
        wc.hInstance = hi;
        wc.hIcon = static_cast<HICON>(LoadImageW(
            hi, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
            GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
        if (!wc.hIcon) {
            wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        }
        wc.hIconSm = static_cast<HICON>(LoadImageW(
            hi, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
            GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
        if (!wc.hIconSm) {
            wc.hIconSm = wc.hIcon;
        }
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        wc.lpszClassName = kWv2Class;
        if (!RegisterClassExW(&wc)) return false;
        registered = true;
    }

    impl_->pending_files = initial_files;
    hwnd_ = CreateWindowExW(
        0,
        kWv2Class,
        L"oaiof - Open AI Office",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 1240, 840,
        nullptr,
        nullptr,
        hi,
        impl_);
    if (!hwnd_) return false;

    std::wstring user_data = get_webview2_user_data_dir();
    auto* env_cb = make_com_callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
        [this](HRESULT hr, ICoreWebView2Environment* env) -> HRESULT {
            if (FAILED(hr) || !env || !IsWindow(hwnd_)) return hr;
            auto* ctrl_cb = make_com_callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                [this, environment = Microsoft::WRL::ComPtr<ICoreWebView2Environment>(env)](HRESULT hr2, ICoreWebView2Controller* ctrl) -> HRESULT {
                    if (FAILED(hr2) || !ctrl || !IsWindow(hwnd_)) return hr2;
                    impl_->controller = ctrl;
                    impl_->controller->AddRef();
                    impl_->controller->get_CoreWebView2(&impl_->webview);

                    RECT rc{};
                    GetClientRect(hwnd_, &rc);
                    impl_->controller->put_Bounds(rc);

                    if (impl_->webview) {
                        EventRegistrationToken tok{};
                        auto* msg_cb = new WebMsgCallback(
                            [this](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                                LPWSTR raw = nullptr;
                                if (SUCCEEDED(args->TryGetWebMessageAsString(&raw)) && raw) {
                                    std::string msg_u8 = wide_to_utf8(raw);
                                    CoTaskMemFree(raw);
                                    impl_->handle_web_message(msg_u8);
                                }
                                return S_OK;
                            });
                        impl_->webview->add_WebMessageReceived(msg_cb, &tok);
                        msg_cb->Release();

                        load_editor(impl_->webview, environment.Get());
                    }
                    return S_OK;
                });
            env->CreateCoreWebView2Controller(hwnd_, ctrl_cb);
            ctrl_cb->Release();
            return S_OK;
        });

    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(nullptr, user_data.c_str(), nullptr, env_cb);
    env_cb->Release();
    if (FAILED(hr)) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
        return false;
    }

    ShowWindow(hwnd_, nCmdShow);
    UpdateWindow(hwnd_);
    return true;
}

#else

struct WebView2Window::Impl {};
WebView2Window::WebView2Window() = default;
WebView2Window::~WebView2Window() = default;
bool WebView2Window::create(int, const std::vector<std::wstring>&) { return false; }

#endif

} // namespace oaiof
