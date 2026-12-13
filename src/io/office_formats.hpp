#pragma once

#include <string>

namespace oaiof {

// Spreadsheets use one section[data-oaiof-sheet] per table. Presentations
// use section[data-oaiof-slide] and one data-oaiof-shape per text body.
// Linked package media are read-only figures inside their owning section.
// Their original bytes and relationships remain in the source package.
bool office_to_html(const std::string& path, std::string& html, std::string* error = nullptr);

// Pass the original path for edits so untouched OOXML parts can be retained.
// An empty source creates a new package. dst_path determines the output format.
bool office_from_html(const std::string& html, const std::string& source_path,
                      const std::string& dst_path, std::string* error = nullptr);

} // namespace oaiof
