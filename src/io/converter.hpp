#pragma once

#include <string>

#include "core/document_model.hpp"

namespace oaiof {

using PdfRenderHook = bool (*)(const DocumentModel& model, const std::string& pdf_path_utf8, void* native_handle);
void set_platform_pdf_hook(PdfRenderHook hook);

std::wstring lowercase_ext(const std::wstring& path);
std::string lowercase_ext_utf8(const std::string& path_utf8);
bool is_readable_extension(const std::wstring& ext);
bool is_writable_extension(const std::wstring& ext);

// HTML fragment / model bidirectional conversion (for WebView UI & HTML I/O)
std::string model_to_html_body(const DocumentModel& model);
std::string model_to_full_html(const DocumentModel& model);
bool parse_html_string_to_model(const std::string& html_utf8, DocumentModel& out_model);
bool parse_markdown_string_to_model(const std::string&, DocumentModel&, std::string*);
bool attach_docx_source(const std::string& source_path, DocumentModel& edited, std::string* error);
bool load_text_document_utf8(const std::string&, DocumentModel&, std::string*);
bool save_text_document_utf8(const DocumentModel&, const std::string&, void*, std::string*);
bool write_portable_pdf(const DocumentModel&, const std::string&, std::string*);
bool read_pdf(const std::string&, DocumentModel&, std::string*);
bool load_editable_html(const std::string& path, std::string& html, std::string* error);
bool save_edited_html(const std::string& html, const std::string& source_path,
                      const std::string& dst_path, std::string* error);
bool write_bytes_atomically(const std::string& dst_path, const std::string& data, std::string* error);
bool is_office_grid_or_deck(const std::string& path);

// Wide-path file operations (convenient on Windows & C++ tests)
bool load_file_to_model(const std::wstring& path, DocumentModel& out_model, std::string* error = nullptr);
bool save_model_to_file(
    const DocumentModel& model,
    const std::wstring& path,
    void* native_editor_handle = nullptr,
    std::string* error = nullptr);
bool convert_file(const std::wstring& src_path, const std::wstring& dst_path, std::string* error = nullptr);

// UTF-8 path file operations (for C ABI / Linux / Android / iOS)
bool load_file_to_model_utf8(const std::string& path_utf8, DocumentModel& out_model, std::string* error = nullptr);
bool save_model_to_file_utf8(
    const DocumentModel& model,
    const std::string& path_utf8,
    void* native_editor_handle = nullptr,
    std::string* error = nullptr);
bool convert_file_utf8(const std::string& src_utf8, const std::string& dst_utf8, std::string* error = nullptr);

} // namespace oaiof
