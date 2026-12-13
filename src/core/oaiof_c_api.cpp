#include "oaiof_c_api.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "core/document_model.hpp"
#include "io/converter.hpp"

namespace {

char* alloc_c_str(const std::string& s) {
    char* p = static_cast<char*>(std::malloc(s.size() + 1));
    if (p) {
        std::memcpy(p, s.data(), s.size());
        p[s.size()] = '\0';
    }
    return p;
}

} // namespace

extern "C" {

int oaiof_load_file_to_html(const char* path_utf8, char** out_html, char** out_err) {
    if (out_html) *out_html = nullptr;
    if (out_err) *out_err = nullptr;
    if (!path_utf8 || !out_html) {
        if (out_err) *out_err = alloc_c_str("Invalid arguments");
        return -1;
    }

    std::string html;
    std::string err;
    if (!oaiof::load_editable_html(path_utf8, html, &err)) {
        if (out_err) *out_err = alloc_c_str(err);
        return -2;
    }

    *out_html = alloc_c_str(html);
    return *out_html ? 0 : -3;
}

int oaiof_save_html_to_file(const char* html_utf8, const char* dst_path_utf8, char** out_err) {
    return oaiof_save_edited_html(html_utf8, nullptr, dst_path_utf8, out_err);
}

int oaiof_save_edited_html(const char* html_utf8, const char* source_path_utf8,
                           const char* dst_path_utf8, char** out_err) {
    if (out_err) *out_err = nullptr;
    if (!html_utf8 || !dst_path_utf8) {
        if (out_err) *out_err = alloc_c_str("Invalid arguments");
        return -1;
    }

    std::string err;
    if (!oaiof::save_edited_html(html_utf8, source_path_utf8 ? source_path_utf8 : "", dst_path_utf8, &err)) {
        if (out_err) *out_err = alloc_c_str(err);
        return -3;
    }
    return 0;
}

int oaiof_convert_file(const char* src_path_utf8, const char* dst_path_utf8, char** out_err) {
    if (out_err) *out_err = nullptr;
    if (!src_path_utf8 || !dst_path_utf8) {
        if (out_err) *out_err = alloc_c_str("Invalid arguments");
        return -1;
    }

    std::string err;
    if (!oaiof::convert_file_utf8(src_path_utf8, dst_path_utf8, &err)) {
        if (out_err) *out_err = alloc_c_str(err);
        return -2;
    }
    return 0;
}

char* oaiof_compute_stats_json(const char* plain_text_utf8) {
    std::wstring w = oaiof::utf8_to_wide(plain_text_utf8 ? plain_text_utf8 : "");
    auto st = oaiof::compute_stats_from_text(w);
    char buf[256]{};
    std::snprintf(
        buf, sizeof(buf),
        "{\"words\":%zu,\"total_chars\":%zu,\"non_space_chars\":%zu,\"paragraphs\":%zu,\"lines\":%zu}",
        st.words, st.total_chars, st.non_space_chars, st.paragraphs, st.lines);
    return alloc_c_str(buf);
}

void oaiof_free_string(char* ptr) {
    std::free(ptr);
}

} // extern "C"
