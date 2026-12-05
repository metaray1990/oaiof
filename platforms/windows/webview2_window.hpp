#pragma once

#include <windows.h>
#include <string>
#include <vector>

namespace oaiof {

class WebView2Window {
public:
    WebView2Window();
    ~WebView2Window();

    // Returns false if WebView2 Runtime or SDK is unavailable (caller can fall back to Win32 RichEdit UI)
    bool create(int nCmdShow, const std::vector<std::wstring>& initial_files = {});
    HWND hwnd() const { return hwnd_; }

private:
    struct Impl;
    Impl* impl_ = nullptr;
    HWND hwnd_ = nullptr;
};

} // namespace oaiof
