#pragma once

#include <windows.h>
#include <string>

#include "core/document_model.hpp"

namespace oaiof {

// Ensure Msftedit.dll (RICHEDIT50W) and OLE are initialized
HMODULE ensure_richedit_loaded();

// Attach IRichEditOleCallback so RICHEDIT50W can render embedded \pngblip / \jpegblip images
void attach_richedit_ole_callback(HWND hwnd);

// Create an off-screen RICHEDIT50W control for headless conversion / RTF parsing
HWND create_hidden_richedit();

// Load a DocumentModel or raw RTF bytes into a RICHEDIT50W window
bool load_model_into_richedit(HWND hwnd, const DocumentModel& model);
bool load_rtf_into_richedit(HWND hwnd, const std::string& rtf_bytes);
bool stream_out_rtf_from_richedit(HWND hwnd, std::string& out_rtf);

// Extract DocumentModel (blocks/paragraphs, alignment, lists, runs, fonts, colors) from RICHEDIT50W
DocumentModel extract_model_from_richedit(HWND hwnd);

// Render RICHEDIT50W via Microsoft Print to PDF (returns false if unavailable or failed)
bool export_richedit_to_pdf_printer(HWND hwnd, const std::wstring& pdf_path, std::string* error = nullptr);

} // namespace oaiof
