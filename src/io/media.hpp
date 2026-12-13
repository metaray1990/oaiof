#pragma once

#include "core/document_model.hpp"
#include "io/zip_io.hpp"
#include <string_view>

namespace oaiof {

inline constexpr size_t media_preview_budget = 32u * 1024 * 1024;
std::string media_type(std::string_view data);

// Only return bytes for recognized, passive media. Never activate an OLE server.
bool read_package_media(const ZipReader& zip, const std::string& part,
                        EmbeddedMedia& out, size_t& remaining);
bool read_legacy_video(const std::string& path, EmbeddedMedia& out);
std::string media_to_html(const EmbeddedMedia& media, const EmbeddedMedia* poster = nullptr,
                          int width_twips = 0, int height_twips = 0);

} // namespace oaiof
