#include "ui/richedit_bridge.hpp"

#include <ole2.h>
#include <richedit.h>
#include <richole.h>
#include <winspool.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace oaiof {

namespace {

class SimpleRichEditOleCallback final : public IRichEditOleCallback {
public:
    SimpleRichEditOleCallback() : ref_count_(1) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IRichEditOleCallback)) {
            *ppv = static_cast<IRichEditOleCallback*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&ref_count_));
    }

    ULONG STDMETHODCALLTYPE Release() override {
        LONG next = InterlockedDecrement(&ref_count_);
        if (next <= 0) {
            delete this;
            return 0;
        }
        return static_cast<ULONG>(next);
    }

    HRESULT STDMETHODCALLTYPE GetNewStorage(LPSTORAGE* lplpstg) override {
        if (!lplpstg) return E_POINTER;
        *lplpstg = nullptr;
        ILockBytes* lock_bytes = nullptr;
        HRESULT hr = CreateILockBytesOnHGlobal(nullptr, TRUE, &lock_bytes);
        if (FAILED(hr) || !lock_bytes) {
            return hr;
        }
        hr = StgCreateDocfileOnILockBytes(
            lock_bytes,
            STGM_SHARE_EXCLUSIVE | STGM_CREATE | STGM_READWRITE,
            0,
            lplpstg);
        lock_bytes->Release();
        return hr;
    }

    HRESULT STDMETHODCALLTYPE GetInPlaceContext(
        LPOLEINPLACEFRAME*, LPOLEINPLACEUIWINDOW*, LPOLEINPLACEFRAMEINFO) override {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE ShowContainerUI(BOOL) override { return E_NOTIMPL; }

    HRESULT STDMETHODCALLTYPE QueryInsertObject(LPCLSID, LPSTORAGE, LONG) override {
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DeleteObject(LPOLEOBJECT) override { return S_OK; }

    HRESULT STDMETHODCALLTYPE QueryAcceptData(
        LPDATAOBJECT, CLIPFORMAT*, DWORD, BOOL, HGLOBAL) override {
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE ContextSensitiveHelp(BOOL) override { return E_NOTIMPL; }

    HRESULT STDMETHODCALLTYPE GetClipboardData(CHARRANGE*, DWORD, LPDATAOBJECT*) override {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetDragDropEffect(BOOL, DWORD, LPDWORD) override {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetContextMenu(WORD, LPOLEOBJECT, CHARRANGE*, HMENU*) override {
        return E_NOTIMPL;
    }

private:
    LONG ref_count_;
};

struct RtfStreamState {
    const std::string* data = nullptr;
    size_t offset = 0;
};

DWORD CALLBACK stream_in_callback(DWORD_PTR dwCookie, LPBYTE pbBuff, LONG cb, LONG* pcb) {
    auto* state = reinterpret_cast<RtfStreamState*>(dwCookie);
    if (!state || !state->data || state->offset >= state->data->size()) {
        *pcb = 0;
        return 0;
    }
    size_t remain = state->data->size() - state->offset;
    size_t chunk = std::min(remain, static_cast<size_t>(cb));
    std::memcpy(pbBuff, state->data->data() + state->offset, chunk);
    state->offset += chunk;
    *pcb = static_cast<LONG>(chunk);
    return 0;
}

DWORD CALLBACK stream_out_callback(DWORD_PTR dwCookie, LPBYTE pbBuff, LONG cb, LONG* pcb) {
    auto* out = reinterpret_cast<std::string*>(dwCookie);
    if (!out || cb < 0) {
        *pcb = 0;
        return 0;
    }
    out->append(reinterpret_cast<const char*>(pbBuff), static_cast<size_t>(cb));
    *pcb = cb;
    return 0;
}

} // namespace

HMODULE ensure_richedit_loaded() {
    static bool ole_inited = []() {
        OleInitialize(nullptr);
        return true;
    }();
    (void)ole_inited;
    static HMODULE mod = LoadLibraryW(L"Msftedit.dll");
    return mod;
}

void attach_richedit_ole_callback(HWND hwnd) {
    if (!hwnd) return;
    auto* cb = new SimpleRichEditOleCallback();
    SendMessageW(hwnd, EM_SETOLECALLBACK, 0, reinterpret_cast<LPARAM>(cb));
    cb->Release();
}

HWND create_hidden_richedit() {
    ensure_richedit_loaded();
    HWND hwnd = CreateWindowExW(
        0,
        MSFTEDIT_CLASS,
        L"",
        ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN,
        0, 0, 800, 1000,
        HWND_MESSAGE,
        nullptr,
        GetModuleHandleW(nullptr),
        nullptr);
    attach_richedit_ole_callback(hwnd);
    return hwnd;
}

bool load_rtf_into_richedit(HWND hwnd, const std::string& rtf_bytes) {
    if (!hwnd) {
        return false;
    }
    attach_richedit_ole_callback(hwnd);
    RtfStreamState state{&rtf_bytes, 0};
    EDITSTREAM es{};
    es.dwCookie = reinterpret_cast<DWORD_PTR>(&state);
    es.pfnCallback = stream_in_callback;
    SendMessageW(hwnd, EM_STREAMIN, SF_RTF, reinterpret_cast<LPARAM>(&es));
    if (es.dwError == 0) {
        CHARRANGE top{0, 0};
        SendMessageW(hwnd, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&top));
        SendMessageW(hwnd, EM_SCROLLCARET, 0, 0);
        SendMessageW(hwnd, WM_VSCROLL, SB_TOP, 0);
        return true;
    }
    return false;
}

bool stream_out_rtf_from_richedit(HWND hwnd, std::string& out_rtf) {
    if (!hwnd) return false;
    out_rtf.clear();
    EDITSTREAM es{};
    es.dwCookie = reinterpret_cast<DWORD_PTR>(&out_rtf);
    es.pfnCallback = stream_out_callback;
    SendMessageW(hwnd, EM_STREAMOUT, SF_RTF, reinterpret_cast<LPARAM>(&es));
    return es.dwError == 0 && !out_rtf.empty();
}

bool load_model_into_richedit(HWND hwnd, const DocumentModel& model) {
    if (!hwnd) {
        return false;
    }
    std::string rtf = model_to_rtf(model);
    if (load_rtf_into_richedit(hwnd, rtf)) {
        return true;
    }
    SetWindowTextW(hwnd, model.plain_text().c_str());
    CHARRANGE top{0, 0};
    SendMessageW(hwnd, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&top));
    return true;
}

static TextRun charformat_to_run(const CHARFORMAT2W& cf, const std::wstring& text) {
    TextRun run;
    run.text = text;
    if ((cf.dwMask & CFM_FACE) && cf.szFaceName[0] != L'\0') {
        run.font_family = cf.szFaceName;
    }
    if ((cf.dwMask & CFM_SIZE) && cf.yHeight > 0) {
        run.font_size_pt = static_cast<float>(cf.yHeight) / 20.0f;
    }
    if (cf.dwMask & CFM_BOLD) {
        run.bold = (cf.dwEffects & CFE_BOLD) != 0;
    }
    if (cf.dwMask & CFM_ITALIC) {
        run.italic = (cf.dwEffects & CFE_ITALIC) != 0;
    }
    if (cf.dwMask & CFM_UNDERLINE) {
        run.underline = (cf.dwEffects & CFE_UNDERLINE) != 0;
    }
    if (cf.dwMask & CFM_STRIKEOUT) {
        run.strike = (cf.dwEffects & CFE_STRIKEOUT) != 0;
    }
    if ((cf.dwMask & CFM_COLOR) && !(cf.dwEffects & CFE_AUTOCOLOR)) {
        run.has_color = true;
        run.color = make_color(GetRValue(cf.crTextColor), GetGValue(cf.crTextColor), GetBValue(cf.crTextColor));
    }
    if ((cf.dwMask & CFM_BACKCOLOR) && !(cf.dwEffects & CFE_AUTOBACKCOLOR)) {
        run.has_bg = true;
        run.bg_color = make_color(GetRValue(cf.crBackColor), GetGValue(cf.crBackColor), GetBValue(cf.crBackColor));
    }
    return run;
}

static bool same_run_style(const TextRun& a, const TextRun& b) {
    return a.font_family == b.font_family &&
           std::abs(a.font_size_pt - b.font_size_pt) < 0.05f &&
           a.bold == b.bold &&
           a.italic == b.italic &&
           a.underline == b.underline &&
           a.strike == b.strike &&
           a.has_color == b.has_color &&
           (!a.has_color || a.color == b.color) &&
           a.has_bg == b.has_bg &&
           (!a.has_bg || a.bg_color == b.bg_color);
}

static constexpr DWORD TRACKED_CFM =
    CFM_FACE | CFM_SIZE | CFM_BOLD | CFM_ITALIC | CFM_UNDERLINE | CFM_STRIKEOUT | CFM_COLOR | CFM_BACKCOLOR;

static bool query_uniform_charformat(HWND hwnd, LONG cp_min, LONG cp_max, CHARFORMAT2W& out_cf) {
    CHARRANGE cr{cp_min, cp_max};
    SendMessageW(hwnd, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&cr));
    std::memset(&out_cf, 0, sizeof(out_cf));
    out_cf.cbSize = sizeof(out_cf);
    SendMessageW(hwnd, EM_GETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&out_cf));
    return (out_cf.dwMask & TRACKED_CFM) == TRACKED_CFM;
}

static void collect_runs_recursive(
    HWND hwnd,
    const std::wstring& full_text,
    LONG start,
    LONG end,
    std::vector<TextRun>& out_runs) {
    if (start >= end) {
        return;
    }
    CHARFORMAT2W cf{};
    if (query_uniform_charformat(hwnd, start, end, cf) || (end - start) == 1) {
        std::wstring slice = full_text.substr(static_cast<size_t>(start), static_cast<size_t>(end - start));
        // Strip OLE object placeholder characters if present
        slice.erase(std::remove(slice.begin(), slice.end(), L'\uFFFC'), slice.end());
        if (slice.empty()) return;

        TextRun run = charformat_to_run(cf, slice);
        if (!out_runs.empty() && same_run_style(out_runs.back(), run)) {
            out_runs.back().text += run.text;
        } else {
            out_runs.push_back(std::move(run));
        }
        return;
    }
    LONG mid = start + (end - start) / 2;
    collect_runs_recursive(hwnd, full_text, start, mid, out_runs);
    collect_runs_recursive(hwnd, full_text, mid, end, out_runs);
}

DocumentModel extract_model_from_richedit(HWND hwnd) {
    DocumentModel model;
    if (!hwnd) {
        return model;
    }

    CHARRANGE saved_sel{};
    SendMessageW(hwnd, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&saved_sel));
    SendMessageW(hwnd, WM_SETREDRAW, FALSE, 0);

    GETTEXTLENGTHEX gtl{};
    gtl.flags = GTL_DEFAULT | GTL_NUMCHARS;
    gtl.codepage = 1200; // UTF-16LE
    LONG total_chars = static_cast<LONG>(SendMessageW(hwnd, EM_GETTEXTLENGTHEX, reinterpret_cast<WPARAM>(&gtl), 0));

    std::wstring text;
    if (total_chars > 0) {
        text.resize(static_cast<size_t>(total_chars + 1), L'\0');
        GETTEXTEX gt{};
        gt.cb = static_cast<DWORD>(text.size() * sizeof(wchar_t));
        gt.flags = GT_DEFAULT;
        gt.codepage = 1200;
        LRESULT copied = SendMessageW(hwnd, EM_GETTEXTEX, reinterpret_cast<WPARAM>(&gt), reinterpret_cast<LPARAM>(text.data()));
        if (copied >= 0) {
            text.resize(static_cast<size_t>(copied));
        } else {
            text.clear();
        }
    }

    const LONG n = static_cast<LONG>(text.size());
    LONG p_start = 0;
    while (p_start <= n) {
        LONG p_end = p_start;
        while (p_end < n && text[static_cast<size_t>(p_end)] != L'\r' && text[static_cast<size_t>(p_end)] != L'\n') {
            ++p_end;
        }

        Paragraph para;
        CHARRANGE cr{p_start, p_start};
        SendMessageW(hwnd, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&cr));
        PARAFORMAT2 pf{};
        pf.cbSize = sizeof(pf);
        SendMessageW(hwnd, EM_GETPARAFORMAT, 0, reinterpret_cast<LPARAM>(&pf));
        if (pf.dwMask & PFM_ALIGNMENT) {
            switch (pf.wAlignment) {
            case PFA_CENTER: para.align = 1; break;
            case PFA_RIGHT: para.align = 2; break;
            case PFA_JUSTIFY: para.align = 3; break;
            default: para.align = 0; break;
            }
        }
        if (pf.dwMask & PFM_NUMBERING) {
            if (pf.wNumbering == PFN_BULLET) {
                para.list_type = 1;
            } else if (pf.wNumbering >= PFN_ARABIC) {
                para.list_type = 2;
            }
        }
        if (pf.dwMask & PFM_SPACEBEFORE) para.space_before_twips = pf.dySpaceBefore;
        if (pf.dwMask & PFM_SPACEAFTER) para.space_after_twips = pf.dySpaceAfter;

        if (p_end > p_start) {
            collect_runs_recursive(hwnd, text, p_start, p_end, para.runs);
            bool all_bold = !para.runs.empty();
            float max_pt = 0.0f;
            for (const auto& r : para.runs) {
                if (!r.bold) all_bold = false;
                if (r.font_size_pt > max_pt) max_pt = r.font_size_pt;
            }
            if (all_bold && max_pt >= 20.5f) {
                para.heading_level = 1;
            } else if (all_bold && max_pt >= 15.5f) {
                para.heading_level = 2;
            } else if (all_bold && max_pt >= 13.0f) {
                para.heading_level = 3;
            }
        }

        model.blocks.push_back(DocBlock::make_paragraph(std::move(para)));

        if (p_end >= n) {
            break;
        }
        if (text[static_cast<size_t>(p_end)] == L'\r' &&
            p_end + 1 < n &&
            text[static_cast<size_t>(p_end + 1)] == L'\n') {
            p_start = p_end + 2;
        } else {
            p_start = p_end + 1;
        }
    }

    SendMessageW(hwnd, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&saved_sel));
    SendMessageW(hwnd, WM_SETREDRAW, TRUE, 0);
    return model;
}

bool export_richedit_to_pdf_printer(HWND hwnd, const std::wstring& pdf_path, std::string* error) {
    if (!hwnd) {
        if (error) *error = "无效的编辑器窗口";
        return false;
    }

    HANDLE hPrinter = nullptr;
    if (!OpenPrinterW(const_cast<LPWSTR>(L"Microsoft Print to PDF"), &hPrinter, nullptr)) {
        if (error) *error = "系统未安装 Microsoft Print to PDF 打印机";
        return false;
    }
    ClosePrinter(hPrinter);

    HDC hdc = CreateDCW(L"WINSPOOL", L"Microsoft Print to PDF", nullptr, nullptr);
    if (!hdc) {
        if (error) *error = "创建 PDF 打印设备上下文失败";
        return false;
    }

    DOCINFOW di{};
    di.cbSize = sizeof(di);
    di.lpszDocName = L"oaiof Document";
    di.lpszOutput = pdf_path.c_str();

    if (StartDocW(hdc, &di) <= 0) {
        DeleteDC(hdc);
        if (error) *error = "StartDocW 启动 PDF 打印失败";
        return false;
    }

    const int dpi_x = GetDeviceCaps(hdc, LOGPIXELSX);
    const int dpi_y = GetDeviceCaps(hdc, LOGPIXELSY);
    const int phys_w = GetDeviceCaps(hdc, PHYSICALWIDTH);
    const int phys_h = GetDeviceCaps(hdc, PHYSICALHEIGHT);

    const int page_w_twips = MulDiv(phys_w, 1440, dpi_x);
    const int page_h_twips = MulDiv(phys_h, 1440, dpi_y);
    const int margin_twips = 1080;

    FORMATRANGE fr{};
    fr.hdc = hdc;
    fr.hdcTarget = hdc;
    fr.rcPage = {0, 0, page_w_twips, page_h_twips};
    fr.rc = {margin_twips, margin_twips, page_w_twips - margin_twips, page_h_twips - margin_twips};

    GETTEXTLENGTHEX gtl{};
    gtl.flags = GTL_DEFAULT | GTL_NUMCHARS;
    gtl.codepage = 1200;
    LONG text_len = static_cast<LONG>(SendMessageW(hwnd, EM_GETTEXTLENGTHEX, reinterpret_cast<WPARAM>(&gtl), 0));

    fr.chrg.cpMin = 0;
    fr.chrg.cpMax = -1;

    SendMessageW(hwnd, EM_FORMATRANGE, FALSE, 0);

    bool ok = true;
    int pages = 0;
    do {
        if (StartPage(hdc) <= 0) {
            ok = false;
            break;
        }
        LONG next_cp = static_cast<LONG>(SendMessageW(hwnd, EM_FORMATRANGE, TRUE, reinterpret_cast<LPARAM>(&fr)));
        EndPage(hdc);
        pages++;
        if (next_cp <= fr.chrg.cpMin || next_cp >= text_len || pages > 500) {
            break;
        }
        fr.chrg.cpMin = next_cp;
    } while (true);

    SendMessageW(hwnd, EM_FORMATRANGE, FALSE, 0);
    if (ok) {
        EndDoc(hdc);
    } else {
        AbortDoc(hdc);
    }
    DeleteDC(hdc);
    return ok;
}

} // namespace oaiof
