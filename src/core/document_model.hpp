#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace oaiof {

struct Color {
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
    bool operator==(const Color&) const = default;
};

inline constexpr Color make_color(uint8_t r, uint8_t g, uint8_t b) {
    return Color{r, g, b};
}

struct DocumentStats {
    size_t total_chars = 0;
    size_t non_space_chars = 0;
    size_t words = 0;
    size_t paragraphs = 0;
    size_t lines = 0;
};

struct EmbeddedImage {
    bool operator==(const EmbeddedImage&) const = default;
    std::vector<uint8_t> data;
    std::string format = "png"; // "png" or "jpeg"
    int width_twips = 0;
    int height_twips = 0;
    std::wstring alt_text;
};

// Preview-only attachments are kept separate from editable paragraph content.
struct EmbeddedMedia {
    std::string name, mime;
    std::vector<uint8_t> data;
    std::string note;
    std::shared_ptr<const EmbeddedMedia> poster;
};

struct TextRun {
    bool operator==(const TextRun&) const = default;
    std::wstring text;
    std::wstring font_family = L"Microsoft YaHei";
    float font_size_pt = 12.0f;
    bool bold = false;
    bool italic = false;
    bool underline = false;
    bool strike = false;
    Color color = make_color(0x1E, 0x29, 0x3B);
    bool has_color = false;
    Color bg_color = make_color(0xFE, 0xF0, 0x8A);
    bool has_bg = false;

    bool is_image = false;
    EmbeddedImage image;
    bool is_page_break = false;
};

struct Paragraph {
    bool operator==(const Paragraph&) const = default;
    int heading_level = 0; // 0 = normal, 1..3 = Heading 1..3
    int align = 0;         // 0 = left, 1 = center, 2 = right, 3 = justify
    int list_type = 0;     // 0 = none, 1 = bullet, 2 = numbered

    int space_before_twips = 0;
    int space_after_twips = 0;
    int line_spacing_twips = 0;
    bool line_rule_auto = true;
    int indent_left_twips = 0;
    int indent_right_twips = 0;
    int first_line_twips = 0;
    bool page_break_before = false;
    bool has_shading = false;
    Color shading_color = make_color(0xFF, 0xFF, 0xFF);

    std::vector<TextRun> runs;
};

struct BorderSpec {
    bool present = false;
    Color color = make_color(0xD9, 0xE1, 0xF2);
    int size_eighth_pt = 4;
};

struct TableCell {
    int width_twips = 0;
    int grid_span = 1;
    bool has_bg = false;
    Color bg_color = make_color(0xFF, 0xFF, 0xFF);
    int v_align = 0; // 0 = top, 1 = center, 2 = bottom

    BorderSpec top;
    BorderSpec bottom;
    BorderSpec left;
    BorderSpec right;

    int pad_top_twips = 90;
    int pad_bottom_twips = 90;
    int pad_left_twips = 100;
    int pad_right_twips = 100;

    std::vector<Paragraph> paragraphs;
};

struct TableRow {
    bool is_header = false;
    std::vector<TableCell> cells;
};

struct Table {
    int align = 0; // 0 = left, 1 = center, 2 = right
    std::vector<int> col_widths_twips;
    std::vector<TableRow> rows;
};

struct DocBlock {
    enum class Kind { Paragraph, Table };
    Kind kind = Kind::Paragraph;
    Paragraph paragraph;
    Table table;
    // One-based position in the source Word body, zero for new blocks.
    size_t source_block = 0;

    static DocBlock make_paragraph(Paragraph p = {}) {
        DocBlock b;
        b.kind = Kind::Paragraph;
        b.paragraph = std::move(p);
        return b;
    }
    static DocBlock make_table(Table t) {
        DocBlock b;
        b.kind = Kind::Table;
        b.table = std::move(t);
        return b;
    }
};

struct DocxSource;

struct DocumentModel {
    std::vector<DocBlock> blocks;
    std::shared_ptr<const DocxSource> docx_source;
    std::string source_path;
    std::vector<EmbeddedMedia> media;

    std::wstring plain_text() const;
    DocumentStats compute_stats() const;
    size_t paragraph_count() const;
    size_t table_count() const;
    size_t image_count() const;
};

// Cross-platform encoding, font fallback, and statistics helpers
std::wstring utf8_to_wide(const std::string& utf8);
std::string wide_to_utf8(const std::wstring& wide);
DocumentStats compute_stats_from_text(const std::wstring& text);
std::wstring resolve_display_font(const std::wstring& requested_font);

// Serialize DocumentModel into rich RTF
std::string model_to_rtf(const DocumentModel& model);

} // namespace oaiof
