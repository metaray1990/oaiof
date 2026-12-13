#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace oaiof {

struct PdfFontSubset {
    std::string ttf;
    // One entry per requested Unicode scalar, including repeated code points.
    std::vector<uint16_t> gids;
    std::vector<int> widths;
    int ascent = 0, descent = 0, x_min = 0, y_min = 0, x_max = 0, y_max = 0;
};

// For the bundled static TrueType font. PDF metrics use a 1000-unit em.
bool subset_pdf_font(std::string_view ttf, const std::vector<uint32_t>& unicode,
                     PdfFontSubset& out, std::string* err);

} // namespace oaiof
