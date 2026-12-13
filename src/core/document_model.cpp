#include "core/document_model.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cwctype>
#include <map>
#include <sstream>
#include <unordered_set>

namespace oaiof {

namespace {

std::wstring to_lower_wide(std::wstring s) {
    for (wchar_t& ch : s) {
        ch = static_cast<wchar_t>(std::towlower(ch));
    }
    return s;
}

#ifdef _WIN32
int CALLBACK collect_font_proc(const LOGFONTW* lf, const TEXTMETRICW*, DWORD, LPARAM lp) {
    auto* set = reinterpret_cast<std::unordered_set<std::wstring>*>(lp);
    if (lf && lf->lfFaceName[0] != L'\0' && lf->lfFaceName[0] != L'@') {
        set->insert(to_lower_wide(lf->lfFaceName));
    }
    return 1;
}

const std::unordered_set<std::wstring>& installed_fonts() {
    static std::unordered_set<std::wstring> fonts = []() {
        std::unordered_set<std::wstring> s;
        HDC hdc = GetDC(nullptr);
        if (hdc) {
            LOGFONTW lf{};
            lf.lfCharSet = DEFAULT_CHARSET;
            EnumFontFamiliesExW(hdc, &lf, collect_font_proc, reinterpret_cast<LPARAM>(&s), 0);
            ReleaseDC(nullptr, hdc);
        }
        return s;
    }();
    return fonts;
}
#endif

bool contains_ci(const std::wstring& hay_lower, const wchar_t* needle_lower) {
    return hay_lower.find(needle_lower) != std::wstring::npos;
}

void append_codepoint_to_wide(std::wstring& out, uint32_t cp) {
    if constexpr (sizeof(wchar_t) == 2) {
        if (cp <= 0xFFFFu) {
            out.push_back(static_cast<wchar_t>(cp));
        } else if (cp <= 0x10FFFFu) {
            uint32_t v = cp - 0x10000u;
            out.push_back(static_cast<wchar_t>(0xD800u + (v >> 10)));
            out.push_back(static_cast<wchar_t>(0xDC00u + (v & 0x3FFu)));
        }
    } else {
        out.push_back(static_cast<wchar_t>(cp));
    }
}

void append_codepoint_to_utf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | ((cp >> 6) & 0x1Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | ((cp >> 12) & 0x0Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | ((cp >> 18) & 0x07u)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

bool decode_utf8_strict(const char* src, size_t len, std::wstring& out) {
    out.clear();
    out.reserve(len);
    size_t i = 0;
    while (i < len) {
        uint8_t b0 = static_cast<uint8_t>(src[i]);
        if (b0 < 0x80u) {
            out.push_back(static_cast<wchar_t>(b0));
            ++i;
        } else if ((b0 & 0xE0u) == 0xC0u) {
            if (i + 1 >= len) return false;
            uint8_t b1 = static_cast<uint8_t>(src[i + 1]);
            if ((b1 & 0xC0u) != 0x80u) return false;
            uint32_t cp = ((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu);
            if (cp < 0x80u) return false;
            append_codepoint_to_wide(out, cp);
            i += 2;
        } else if ((b0 & 0xF0u) == 0xE0u) {
            if (i + 2 >= len) return false;
            uint8_t b1 = static_cast<uint8_t>(src[i + 1]);
            uint8_t b2 = static_cast<uint8_t>(src[i + 2]);
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) return false;
            uint32_t cp = ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
            if (cp < 0x800u) return false;
            append_codepoint_to_wide(out, cp);
            i += 3;
        } else if ((b0 & 0xF8u) == 0xF0u) {
            if (i + 3 >= len) return false;
            uint8_t b1 = static_cast<uint8_t>(src[i + 1]);
            uint8_t b2 = static_cast<uint8_t>(src[i + 2]);
            uint8_t b3 = static_cast<uint8_t>(src[i + 3]);
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) return false;
            uint32_t cp = ((b0 & 0x07u) << 18) | ((b1 & 0x3Fu) << 12) | ((b2 & 0x3Fu) << 6) | (b3 & 0x3Fu);
            if (cp < 0x10000u || cp > 0x10FFFFu) return false;
            append_codepoint_to_wide(out, cp);
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}

void append_rtf_escaped_text(std::ostringstream& oss, const std::wstring& text) {
    for (wchar_t ch : text) {
        if (ch == L'\r') {
            continue;
        }
        if (ch == L'\n') {
            oss << "\\line ";
        } else if (ch == L'\t') {
            oss << "\\tab ";
        } else if (ch == L'\\' || ch == L'{' || ch == L'}') {
            oss << '\\' << static_cast<char>(ch);
        } else if (ch >= 0x20 && ch < 0x80) {
            oss << static_cast<char>(ch);
        } else {
            uint32_t cp = static_cast<uint32_t>(ch);
            if (cp <= 0xFFFFu) {
                int16_t signed_u = static_cast<int16_t>(static_cast<uint16_t>(cp));
                oss << "\\u" << static_cast<int>(signed_u) << "?";
            } else {
                uint32_t v = cp - 0x10000u;
                int16_t hi = static_cast<int16_t>(static_cast<uint16_t>(0xD800u + (v >> 10)));
                int16_t lo = static_cast<int16_t>(static_cast<uint16_t>(0xDC00u + (v & 0x3FFu)));
                oss << "\\u" << static_cast<int>(hi) << "?\\u" << static_cast<int>(lo) << "?";
            }
        }
    }
}

void append_hex(std::ostringstream& oss, const std::vector<uint8_t>& data) {
    static const char kHex[] = "0123456789abcdef";
    std::string hex;
    hex.resize(data.size() * 2);
    for (size_t i = 0; i < data.size(); ++i) {
        uint8_t b = data[i];
        hex[i * 2] = kHex[(b >> 4) & 0x0F];
        hex[i * 2 + 1] = kHex[b & 0x0F];
    }
    oss << hex;
}

} // namespace

std::wstring resolve_display_font(const std::wstring& requested_font) {
    if (requested_font.empty()) {
        return L"Microsoft YaHei";
    }
    std::wstring low = to_lower_wide(requested_font);
#ifdef _WIN32
    const auto& avail = installed_fonts();
    if (avail.find(low) != avail.end()) {
        return requested_font;
    }
#endif
    if (contains_ci(low, L"mono") || contains_ci(low, L"courier") ||
        contains_ci(low, L"fira") || contains_ci(low, L"jetbrains") ||
        contains_ci(low, L"menlo") || contains_ci(low, L"consolas")) {
        return L"Consolas";
    }
    if (contains_ci(low, L"serif") || contains_ci(low, L"song") ||
        contains_ci(low, L"simsun") || contains_ci(low, L"times") ||
        contains_ci(low, L"georgia") || contains_ci(low, L"cambria")) {
        return L"SimSun";
    }
    if (contains_ci(low, L"kaiti") || contains_ci(low, L"kai")) {
        return L"KaiTi";
    }
    if (contains_ci(low, L"fangsong")) {
        return L"FangSong";
    }
#ifdef _WIN32
    return L"Microsoft YaHei";
#else
    return requested_font;
#endif
}

std::wstring utf8_to_wide(const std::string& bytes) {
    if (bytes.empty()) {
        return {};
    }

    size_t offset = 0;
    if (bytes.size() >= 3 &&
        static_cast<uint8_t>(bytes[0]) == 0xEF &&
        static_cast<uint8_t>(bytes[1]) == 0xBB &&
        static_cast<uint8_t>(bytes[2]) == 0xBF) {
        offset = 3;
    }
    if (offset == bytes.size()) {
        return {};
    }

    std::wstring out;
    if (decode_utf8_strict(bytes.data() + offset, bytes.size() - offset, out)) {
        return out;
    }

#ifdef _WIN32
    const char* src = bytes.data() + offset;
    const int src_len = static_cast<int>(bytes.size() - offset);
    int needed = MultiByteToWideChar(CP_ACP, 0, src, src_len, nullptr, 0);
    if (needed > 0) {
        out.assign(static_cast<size_t>(needed), L'\0');
        MultiByteToWideChar(CP_ACP, 0, src, src_len, out.data(), needed);
        return out;
    }
#endif

    // Lossy fallback keeping ASCII and replacing invalid bytes
    out.clear();
    out.reserve(bytes.size() - offset);
    for (size_t i = offset; i < bytes.size(); ++i) {
        uint8_t b = static_cast<uint8_t>(bytes[i]);
        out.push_back(b < 0x80u ? static_cast<wchar_t>(b) : L'\uFFFD');
    }
    return out;
}

std::string wide_to_utf8(const std::wstring& wide) {
    if (wide.empty()) {
        return {};
    }
    std::string out;
    out.reserve(wide.size() * 2);
    for (size_t i = 0; i < wide.size(); ++i) {
        uint32_t cp = static_cast<uint32_t>(wide[i]);
        if constexpr (sizeof(wchar_t) == 2) {
            if (cp >= 0xD800u && cp <= 0xDBFFu && i + 1 < wide.size()) {
                uint32_t lo = static_cast<uint32_t>(wide[i + 1]);
                if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                    cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                    ++i;
                }
            }
        }
        append_codepoint_to_utf8(out, cp);
    }
    return out;
}

static void append_para_text(const Paragraph& p, std::wstring& out) {
    for (const auto& r : p.runs) {
        if (!r.is_image && !r.is_page_break) {
            out += r.text;
        }
    }
}

std::wstring DocumentModel::plain_text() const {
    std::wstring out;
    bool first_line = true;
    for (const auto& blk : blocks) {
        if (blk.kind == DocBlock::Kind::Paragraph) {
            if (!first_line) out.push_back(L'\n');
            append_para_text(blk.paragraph, out);
            first_line = false;
        } else {
            for (const auto& row : blk.table.rows) {
                if (!first_line) out.push_back(L'\n');
                first_line = false;
                for (size_t ci = 0; ci < row.cells.size(); ++ci) {
                    if (ci > 0) out.push_back(L'\t');
                    const auto& cell = row.cells[ci];
                    for (size_t pi = 0; pi < cell.paragraphs.size(); ++pi) {
                        if (pi > 0) out.push_back(L' ');
                        append_para_text(cell.paragraphs[pi], out);
                    }
                }
            }
        }
    }
    return out;
}

static bool is_cjk_char(wchar_t ch) {
    uint32_t c = static_cast<uint32_t>(ch);
    return (c >= 0x4E00u && c <= 0x9FFFu) ||
           (c >= 0x3400u && c <= 0x4DBFu) ||
           (c >= 0xF900u && c <= 0xFAFFu);
}

static bool is_ascii_or_wide_ws(wchar_t ch) {
    return ch == L' ' || ch == L'\t' || ch == L'\n' || ch == L'\r' ||
           ch == L'\v' || ch == L'\f' || std::iswspace(ch) != 0;
}

static bool is_word_char(wchar_t ch) {
    uint32_t c = static_cast<uint32_t>(ch);
    return (c >= L'A' && c <= L'Z') ||
           (c >= L'a' && c <= L'z') ||
           (c >= L'0' && c <= L'9') ||
           c == L'_' ||
           (c >= 0xC0u && !is_cjk_char(ch) && std::iswalnum(ch) != 0);
}

DocumentStats compute_stats_from_text(const std::wstring& text) {
    DocumentStats stats;
    if (text.empty()) {
        return stats;
    }

    bool in_latin_word = false;
    bool current_line_non_ws = false;
    size_t line_count = 1;

    for (size_t i = 0; i < text.size(); ++i) {
        wchar_t ch = text[i];
        if (ch == L'\r') {
            continue;
        }
        stats.total_chars++;

        if (ch == L'\n') {
            if (current_line_non_ws) {
                stats.paragraphs++;
            }
            current_line_non_ws = false;
            in_latin_word = false;
            line_count++;
            continue;
        }

        if (!is_ascii_or_wide_ws(ch)) {
            stats.non_space_chars++;
            current_line_non_ws = true;
        }

        if (is_cjk_char(ch)) {
            stats.words++;
            in_latin_word = false;
        } else if (is_word_char(ch)) {
            if (!in_latin_word) {
                stats.words++;
                in_latin_word = true;
            }
        } else if ((ch == L'\'' || ch == L'-' || ch == L'\u2019') && in_latin_word &&
                   i + 1 < text.size() && is_word_char(text[i + 1])) {
        } else {
            in_latin_word = false;
        }
    }

    if (current_line_non_ws) {
        stats.paragraphs++;
    }
    stats.lines = line_count;
    return stats;
}

DocumentStats DocumentModel::compute_stats() const {
    return compute_stats_from_text(plain_text());
}

size_t DocumentModel::paragraph_count() const {
    size_t count = 0;
    for (const auto& blk : blocks) {
        if (blk.kind == DocBlock::Kind::Paragraph) {
            ++count;
        } else {
            for (const auto& row : blk.table.rows) {
                for (const auto& cell : row.cells) {
                    count += cell.paragraphs.size();
                }
            }
        }
    }
    return count;
}

size_t DocumentModel::table_count() const {
    size_t count = 0;
    for (const auto& blk : blocks) {
        if (blk.kind == DocBlock::Kind::Table) ++count;
    }
    return count;
}

size_t DocumentModel::image_count() const {
    size_t count = 0;
    auto scan_para = [&](const Paragraph& p) {
        for (const auto& r : p.runs) {
            if (r.is_image && !r.image.data.empty()) ++count;
        }
    };
    for (const auto& blk : blocks) {
        if (blk.kind == DocBlock::Kind::Paragraph) {
            scan_para(blk.paragraph);
        } else {
            for (const auto& row : blk.table.rows) {
                for (const auto& cell : row.cells) {
                    for (const auto& p : cell.paragraphs) scan_para(p);
                }
            }
        }
    }
    return count;
}

static uint32_t color_key(Color c) {
    return (static_cast<uint32_t>(c.r) << 16) |
           (static_cast<uint32_t>(c.g) << 8) |
           static_cast<uint32_t>(c.b);
}

std::string model_to_rtf(const DocumentModel& model) {
    std::vector<std::wstring> fonts;
    std::map<std::wstring, int> font_map;
    auto get_font_idx = [&](const std::wstring& raw_name) -> int {
        std::wstring key = resolve_display_font(raw_name);
        auto it = font_map.find(key);
        if (it != font_map.end()) return it->second;
        int idx = static_cast<int>(fonts.size());
        fonts.push_back(key);
        font_map[key] = idx;
        return idx;
    };
    get_font_idx(L"Microsoft YaHei");

    std::vector<Color> colors;
    std::map<uint32_t, int> color_map;
    auto get_color_idx = [&](Color c) -> int {
        uint32_t k = color_key(c);
        auto it = color_map.find(k);
        if (it != color_map.end()) return it->second;
        int idx = static_cast<int>(colors.size()) + 1;
        colors.push_back(c);
        color_map[k] = idx;
        return idx;
    };
    get_color_idx(make_color(0x1E, 0x29, 0x3B));

    auto scan_para_meta = [&](const Paragraph& p) {
        if (p.has_shading) get_color_idx(p.shading_color);
        for (const auto& r : p.runs) {
            get_font_idx(r.font_family);
            if (r.has_color) get_color_idx(r.color);
            if (r.has_bg) get_color_idx(r.bg_color);
        }
    };

    for (const auto& blk : model.blocks) {
        if (blk.kind == DocBlock::Kind::Paragraph) {
            scan_para_meta(blk.paragraph);
        } else {
            for (const auto& row : blk.table.rows) {
                for (const auto& cell : row.cells) {
                    if (cell.has_bg) get_color_idx(cell.bg_color);
                    if (cell.top.present) get_color_idx(cell.top.color);
                    if (cell.bottom.present) get_color_idx(cell.bottom.color);
                    if (cell.left.present) get_color_idx(cell.left.color);
                    if (cell.right.present) get_color_idx(cell.right.color);
                    for (const auto& p : cell.paragraphs) scan_para_meta(p);
                }
            }
        }
    }

    std::ostringstream oss;
    oss << "{\\rtf1\\ansi\\ansicpg936\\deff0\\nouicompat\n";
    oss << "{\\fonttbl";
    for (size_t i = 0; i < fonts.size(); ++i) {
        oss << "{\\f" << i << "\\fnil\\fcharset134 ";
        append_rtf_escaped_text(oss, fonts[i]);
        oss << ";}";
    }
    oss << "}\n";

    oss << "{\\colortbl ;";
    for (Color c : colors) {
        oss << "\\red" << static_cast<int>(c.r)
            << "\\green" << static_cast<int>(c.g)
            << "\\blue" << static_cast<int>(c.b) << ";";
    }
    oss << "}\n";
    oss << "\\viewkind4\\uc1\n";

    auto emit_runs = [&](const Paragraph& p) {
        if (p.runs.empty()) {
            oss << "\\f0\\fs22 ";
            return;
        }
        for (const auto& r : p.runs) {
            if (r.is_page_break) {
                oss << "\\page ";
                continue;
            }
            if (r.is_image && !r.image.data.empty()) {
                int w = r.image.width_twips > 0 ? r.image.width_twips : 4320;
                int h = r.image.height_twips > 0 ? r.image.height_twips : 3240;
                constexpr int kMaxImgW = 8600;
                if (w > kMaxImgW) {
                    h = static_cast<int>(static_cast<int64_t>(h) * kMaxImgW / w);
                    w = kMaxImgW;
                }
                const char* blip = (r.image.format == "jpeg" || r.image.format == "jpg")
                    ? "\\jpegblip" : "\\pngblip";
                oss << "{\\pict" << blip << "\\picwgoal" << w << "\\pichgoal" << h << "\n";
                append_hex(oss, r.image.data);
                oss << "}\n";
                continue;
            }
            int f_idx = get_font_idx(r.font_family);
            int fs = static_cast<int>(std::lround((r.font_size_pt > 0 ? r.font_size_pt : 12.0f) * 2.0f));
            int cf = get_color_idx(r.has_color ? r.color : make_color(0x1E, 0x29, 0x3B));
            oss << "{\\f" << f_idx << "\\fs" << fs << "\\cf" << cf;
            if (r.bold) oss << "\\b";
            if (r.italic) oss << "\\i";
            if (r.underline) oss << "\\ul";
            if (r.strike) oss << "\\strike";
            if (r.has_bg) {
                int bg = get_color_idx(r.bg_color);
                oss << "\\highlight" << bg;
            }
            oss << " ";
            append_rtf_escaped_text(oss, r.text);
            oss << "}";
        }
    };

    auto emit_para_props = [&](const Paragraph& p, bool in_table) {
        oss << "\\pard";
        if (in_table) oss << "\\intbl";
        switch (p.align) {
        case 1: oss << "\\qc"; break;
        case 2: oss << "\\qr"; break;
        case 3: oss << "\\qj"; break;
        default: oss << "\\ql"; break;
        }
        if (p.space_before_twips > 0) oss << "\\sb" << p.space_before_twips;
        if (p.space_after_twips > 0) oss << "\\sa" << p.space_after_twips;
        if (p.line_spacing_twips > 0) {
            if (p.line_rule_auto) {
                oss << "\\sl" << p.line_spacing_twips << "\\slmult1";
            } else {
                oss << "\\sl-" << p.line_spacing_twips << "\\slmult0";
            }
        }
        if (p.list_type == 1) {
            oss << "{\\*\\pn\\pnlvlblt\\pnf0{\\pntxtb \\'B7}}\\fi-360\\li"
                << std::max(720, p.indent_left_twips + 720) << " ";
        } else if (p.list_type == 2) {
            oss << "{\\*\\pn\\pnlvlbody\\pndec{\\pntxta .}}\\fi-360\\li"
                << std::max(720, p.indent_left_twips + 720) << " ";
        } else {
            oss << "\\fi" << p.first_line_twips
                << "\\li" << p.indent_left_twips
                << "\\ri" << p.indent_right_twips << " ";
        }
    };

    auto emit_border = [&](const char* tag, const BorderSpec& b) {
        if (!b.present) return;
        int w_twips = std::max(10, static_cast<int>(std::lround(b.size_eighth_pt * 2.5)));
        int cf = get_color_idx(b.color);
        oss << tag << "\\brdrs\\brdrw" << w_twips << "\\brdrcf" << cf;
    };

    for (size_t bi = 0; bi < model.blocks.size(); ++bi) {
        const auto& blk = model.blocks[bi];
        if (blk.kind == DocBlock::Kind::Paragraph) {
            const auto& p = blk.paragraph;
            if (p.page_break_before && bi > 0) {
                oss << "\\page\n";
            }
            emit_para_props(p, false);
            emit_runs(p);
            if (bi + 1 < model.blocks.size()) {
                oss << "\\par\n";
            }
        } else {
            const auto& tbl = blk.table;
            for (const auto& row : tbl.rows) {
                if (row.cells.empty()) continue;

                std::vector<int> widths;
                widths.reserve(row.cells.size());
                int total_w = 0;
                for (size_t ci = 0; ci < row.cells.size(); ++ci) {
                    int w = row.cells[ci].width_twips;
                    if (w <= 0 && ci < tbl.col_widths_twips.size()) {
                        w = tbl.col_widths_twips[ci];
                    }
                    if (w <= 0) w = 2400;
                    widths.push_back(w);
                    total_w += w;
                }
                constexpr int kMaxTableW = 9200;
                if (total_w > kMaxTableW && total_w > 0) {
                    for (int& w : widths) {
                        w = std::max(600, static_cast<int>(static_cast<int64_t>(w) * kMaxTableW / total_w));
                    }
                }

                oss << "\\trowd\\trgaph108";
                if (row.is_header) oss << "\\trhdr";
                if (tbl.align == 1) oss << "\\trqc";
                else if (tbl.align == 2) oss << "\\trqr";
                else oss << "\\trql";

                int cum_x = 0;
                for (size_t ci = 0; ci < row.cells.size(); ++ci) {
                    const auto& cell = row.cells[ci];
                    cum_x += widths[ci];
                    if (cell.v_align == 1) oss << "\\clvertalc";
                    else if (cell.v_align == 2) oss << "\\clvertalb";
                    else oss << "\\clvertalt";

                    if (cell.has_bg) {
                        oss << "\\clcbpat" << get_color_idx(cell.bg_color);
                    }
                    emit_border("\\clbrdrt", cell.top);
                    emit_border("\\clbrdrl", cell.left);
                    emit_border("\\clbrdrb", cell.bottom);
                    emit_border("\\clbrdrr", cell.right);
                    oss << "\\clpadt" << cell.pad_top_twips << "\\clpadft3"
                        << "\\clpadl" << cell.pad_left_twips << "\\clpadfl3"
                        << "\\clpadb" << cell.pad_bottom_twips << "\\clpadfb3"
                        << "\\clpadr" << cell.pad_right_twips << "\\clpadfr3";
                    oss << "\\cellx" << cum_x;
                }
                oss << "\n";

                for (const auto& cell : row.cells) {
                    if (cell.paragraphs.empty()) {
                        oss << "\\pard\\intbl\\f0\\fs20 \\cell\n";
                    } else {
                        for (size_t pi = 0; pi < cell.paragraphs.size(); ++pi) {
                            emit_para_props(cell.paragraphs[pi], true);
                            emit_runs(cell.paragraphs[pi]);
                            if (pi + 1 < cell.paragraphs.size()) {
                                oss << "\\par\n";
                            }
                        }
                        oss << "\\cell\n";
                    }
                }
                oss << "\\row\n";
            }
            // The next paragraph starts with \pard. Emitting \par here would
            // introduce an extra blank paragraph after each table.
        }
    }
    oss << "}";
    return oss.str();
}

} // namespace oaiof
