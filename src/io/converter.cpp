#include "io/converter.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <vector>

#include "io/zip_io.hpp"
#include "io/media.hpp"

namespace oaiof {

namespace fs = std::filesystem;

struct DocxSource {
    ZipReader archive;
};

namespace {

PdfRenderHook g_pdf_hook = nullptr;

fs::path path_from_utf8(const std::string& path_utf8) {
    return fs::path(std::u8string(path_utf8.begin(), path_utf8.end()));
}

bool read_file_bytes_utf8(const std::string& path_utf8, std::string& out, std::string* error) {
    fs::path p = path_from_utf8(path_utf8);
    std::error_code ec;
    if (!fs::exists(p, ec)) {
        if (error) *error = "文件不存在";
        return false;
    }
    std::ifstream ifs(p, std::ios::binary | std::ios::ate);
    if (!ifs) {
        if (error) *error = "无法打开源文件";
        return false;
    }
    auto sz = ifs.tellg();
    if (sz < 0 || sz > 128LL * 1024 * 1024) {
        if (error) *error = "文件大小超出限制";
        return false;
    }
    out.resize(static_cast<size_t>(sz));
    if (sz > 0) {
        ifs.seekg(0, std::ios::beg);
        ifs.read(out.data(), sz);
        if (!ifs) {
            if (error) *error = "读取文件失败";
            return false;
        }
    }
    return true;
}

bool write_file_bytes_utf8(const std::string& path_utf8, const std::string& bytes, std::string* error) {
    fs::path p = path_from_utf8(path_utf8);
    std::error_code ec;
    if (p.has_parent_path()) {
        fs::create_directories(p.parent_path(), ec);
    }
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        if (error) *error = "无法创建输出文件";
        return false;
    }
    if (!bytes.empty()) {
        ofs.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
    if (!ofs) {
        if (error) *error = "写入文件失败";
        return false;
    }
    return true;
}

std::string to_lower_ascii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::string trim_ascii(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::wstring trim_wide(const std::wstring& s) {
    size_t a = 0;
    while (a < s.size() && std::iswspace(s[a])) ++a;
    size_t b = s.size();
    while (b > a && std::iswspace(s[b - 1])) --b;
    return s.substr(a, b - a);
}

std::string xml_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (char c : s) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        case '\'': out += "&apos;"; break;
        default: out.push_back(c); break;
        }
    }
    return out;
}

void append_utf8_codepoint(std::string& out, uint32_t cp) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        out.push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

std::string decode_entities_utf8(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '&') {
            size_t semi = s.find(';', i + 1);
            if (semi != std::string::npos && semi - i <= 12) {
                std::string ent = s.substr(i + 1, semi - i - 1);
                if (ent == "amp") { out.push_back('&'); i = semi; continue; }
                if (ent == "lt") { out.push_back('<'); i = semi; continue; }
                if (ent == "gt") { out.push_back('>'); i = semi; continue; }
                if (ent == "quot") { out.push_back('"'); i = semi; continue; }
                if (ent == "apos") { out.push_back('\''); i = semi; continue; }
                if (ent == "nbsp") { out += " "; i = semi; continue; }
                if (!ent.empty() && ent[0] == '#') {
                    uint32_t cp = 0;
                    bool ok = false;
                    if (ent.size() > 2 && (ent[1] == 'x' || ent[1] == 'X')) {
                        try { cp = static_cast<uint32_t>(std::stoul(ent.substr(2), nullptr, 16)); ok = true; } catch (...) {}
                    } else if (ent.size() > 1) {
                        try { cp = static_cast<uint32_t>(std::stoul(ent.substr(1), nullptr, 10)); ok = true; } catch (...) {}
                    }
                    if (ok && cp > 0) {
                        append_utf8_codepoint(out, cp);
                        i = semi;
                        continue;
                    }
                }
            }
        }
        out.push_back(s[i]);
    }
    return out;
}

std::string base64_encode(const std::vector<uint8_t>& data) {
    static const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((data.size() + 2) / 3) * 4);
    for (size_t i = 0; i < data.size(); i += 3) {
        uint32_t n = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < data.size()) n |= static_cast<uint32_t>(data[i + 1]) << 8;
        if (i + 2 < data.size()) n |= static_cast<uint32_t>(data[i + 2]);
        out.push_back(kB64[(n >> 18) & 0x3F]);
        out.push_back(kB64[(n >> 12) & 0x3F]);
        out.push_back(i + 1 < data.size() ? kB64[(n >> 6) & 0x3F] : '=');
        out.push_back(i + 2 < data.size() ? kB64[n & 0x3F] : '=');
    }
    return out;
}

std::vector<uint8_t> base64_decode(const std::string& input) {
    static const std::array<int, 256> kDec = []() {
        std::array<int, 256> t{};
        t.fill(-1);
        const char* chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (int i = 0; i < 64; ++i) {
            t[static_cast<uint8_t>(chars[i])] = i;
        }
        return t;
    }();

    std::vector<uint8_t> out;
    out.reserve((input.size() * 3) / 4);
    uint32_t val = 0;
    int valb = -8;
    for (unsigned char c : input) {
        if (c == '=') break;
        int d = kDec[c];
        if (d == -1) continue;
        val = (val << 6) + static_cast<uint32_t>(d);
        valb += 6;
        if (valb >= 0) {
            out.push_back(static_cast<uint8_t>((val >> valb) & 0xFFu));
            valb -= 8;
        }
    }
    return out;
}

std::string color_to_hex(Color c) {
    char buf[8]{};
    std::snprintf(buf, sizeof(buf), "%02X%02X%02X",
                  static_cast<unsigned>(c.r),
                  static_cast<unsigned>(c.g),
                  static_cast<unsigned>(c.b));
    return std::string(buf);
}

bool parse_color_css_or_hex(const std::string& raw, Color& out_color) {
    std::string s = to_lower_ascii(trim_ascii(raw));
    if (s.rfind("rgb(", 0) == 0 && s.back() == ')') {
        std::string inner = s.substr(4, s.size() - 5);
        int vals[3]{};
        int idx = 0;
        size_t pos = 0;
        while (pos < inner.size() && idx < 3) {
            size_t comma = inner.find(',', pos);
            std::string part = trim_ascii(comma == std::string::npos ? inner.substr(pos) : inner.substr(pos, comma - pos));
            try { vals[idx++] = std::clamp(std::stoi(part), 0, 255); } catch (...) { return false; }
            if (comma == std::string::npos) break;
            pos = comma + 1;
        }
        if (idx == 3) {
            out_color = make_color(static_cast<uint8_t>(vals[0]), static_cast<uint8_t>(vals[1]), static_cast<uint8_t>(vals[2]));
            return true;
        }
        return false;
    }
    if (!s.empty() && s[0] == '#') s = s.substr(1);
    if (s.size() == 3) {
        std::string exp;
        for (char c : s) { exp.push_back(c); exp.push_back(c); }
        s = exp;
    }
    if (s.size() != 6) return false;
    try {
        unsigned r = std::stoul(s.substr(0, 2), nullptr, 16);
        unsigned g = std::stoul(s.substr(2, 2), nullptr, 16);
        unsigned b = std::stoul(s.substr(4, 2), nullptr, 16);
        out_color = make_color(static_cast<uint8_t>(r), static_cast<uint8_t>(g), static_cast<uint8_t>(b));
        return true;
    } catch (...) {
        return false;
    }
}

std::string get_xml_attr_raw(const std::string& attrs, const std::string& key) {
    std::string needle = key + "=";
    size_t pos = 0;
    while ((pos = attrs.find(needle, pos)) != std::string::npos) {
        if (pos > 0 && !std::isspace(static_cast<unsigned char>(attrs[pos - 1]))) {
            pos += needle.size();
            continue;
        }
        size_t q_start = pos + needle.size();
        while (q_start < attrs.size() && std::isspace(static_cast<unsigned char>(attrs[q_start]))) ++q_start;
        if (q_start >= attrs.size()) break;
        char quote = attrs[q_start];
        if (quote != '"' && quote != '\'') {
            pos += needle.size();
            continue;
        }
        size_t q_end = attrs.find(quote, q_start + 1);
        if (q_end == std::string::npos) break;
        return decode_entities_utf8(attrs.substr(q_start + 1, q_end - q_start - 1));
    }
    return {};
}

// ---------------------------------------------------------------------------
// Lightweight XML Tree Parser for OOXML (.docx)
// ---------------------------------------------------------------------------
struct XmlNode {
    // Byte ranges allow lossless edits of individual nodes in the original XML.
    size_t begin = 0, open_end = 0, close_begin = 0, end = 0;
    std::string local_name;
    std::vector<std::pair<std::string, std::string>> attrs;
    std::string text;
    std::vector<XmlNode> children;

    std::string attr(const std::string& local_key) const {
        for (const auto& kv : attrs) {
            if (kv.first == local_key) return kv.second;
            size_t c = kv.first.find(':');
            if (c != std::string::npos && kv.first.substr(c + 1) == local_key) {
                return kv.second;
            }
        }
        return {};
    }

    const XmlNode* child(const std::string& name) const {
        for (const auto& ch : children) {
            if (ch.local_name == name) return &ch;
        }
        return nullptr;
    }

    const XmlNode* find_descendant(const std::string& name) const {
        for (const auto& ch : children) {
            if (ch.local_name == name) return &ch;
            if (const XmlNode* found = ch.find_descendant(name)) return found;
        }
        return nullptr;
    }
};

void parse_xml_attributes(const std::string& raw, std::vector<std::pair<std::string, std::string>>& out) {
    size_t i = 0;
    const size_t n = raw.size();
    while (i < n) {
        while (i < n && std::isspace(static_cast<unsigned char>(raw[i]))) ++i;
        if (i >= n) break;
        size_t k_start = i;
        while (i < n && raw[i] != '=' && !std::isspace(static_cast<unsigned char>(raw[i]))) ++i;
        std::string key = raw.substr(k_start, i - k_start);
        while (i < n && std::isspace(static_cast<unsigned char>(raw[i]))) ++i;
        if (i >= n || raw[i] != '=') continue;
        ++i;
        while (i < n && std::isspace(static_cast<unsigned char>(raw[i]))) ++i;
        if (i >= n) break;
        char quote = raw[i];
        if (quote != '"' && quote != '\'') {
            size_t v_start = i;
            while (i < n && !std::isspace(static_cast<unsigned char>(raw[i]))) ++i;
            out.emplace_back(std::move(key), decode_entities_utf8(raw.substr(v_start, i - v_start)));
        } else {
            ++i;
            size_t v_start = i;
            while (i < n && raw[i] != quote) ++i;
            std::string val = decode_entities_utf8(raw.substr(v_start, i - v_start));
            if (i < n) ++i;
            out.emplace_back(std::move(key), std::move(val));
        }
    }
}

bool parse_xml_tree(const std::string& xml, XmlNode& root_out) {
    XmlNode dummy_root;
    dummy_root.local_name = "__root__";
    std::vector<XmlNode*> stack;
    stack.push_back(&dummy_root);

    size_t pos = 0;
    while (pos < xml.size()) {
        size_t lt = xml.find('<', pos);
        if (lt == std::string::npos) {
            if (!stack.empty()) stack.back()->text += decode_entities_utf8(xml.substr(pos));
            break;
        }
        if (lt > pos && !stack.empty()) {
            stack.back()->text += decode_entities_utf8(xml.substr(pos, lt - pos));
        }
        if (xml.compare(lt, 4, "<!--") == 0) {
            size_t end_c = xml.find("-->", lt + 4);
            pos = (end_c == std::string::npos) ? xml.size() : end_c + 3;
            continue;
        }
        if (xml.compare(lt, 2, "<?") == 0) {
            size_t end_pi = xml.find("?>", lt + 2);
            pos = (end_pi == std::string::npos) ? xml.size() : end_pi + 2;
            continue;
        }
        if (xml.compare(lt, 9, "<![CDATA[") == 0) {
            size_t end_cd = xml.find("]]>", lt + 9);
            if (end_cd == std::string::npos) {
                if (!stack.empty()) stack.back()->text += xml.substr(lt + 9);
                break;
            }
            if (!stack.empty()) stack.back()->text += xml.substr(lt + 9, end_cd - (lt + 9));
            pos = end_cd + 3;
            continue;
        }
        if (xml.compare(lt, 2, "<!") == 0) {
            size_t gt = xml.find('>', lt + 2);
            pos = (gt == std::string::npos) ? xml.size() : gt + 1;
            continue;
        }

        size_t gt = lt + 1;
        char quote = 0;
        for (; gt < xml.size(); ++gt) {
            if (quote) { if (xml[gt] == quote) quote = 0; }
            else if (xml[gt] == '\'' || xml[gt] == '"') quote = xml[gt];
            else if (xml[gt] == '>') break;
        }
        if (gt == xml.size()) return false;

        std::string raw_tag = xml.substr(lt + 1, gt - lt - 1);
        pos = gt + 1;
        if (raw_tag.empty()) continue;

        bool is_closing = (raw_tag[0] == '/');
        bool self_closing = (!is_closing && raw_tag.back() == '/');
        if (is_closing) raw_tag = raw_tag.substr(1);
        if (self_closing && !raw_tag.empty()) raw_tag.pop_back();

        size_t sp = 0;
        while (sp < raw_tag.size() && !std::isspace(static_cast<unsigned char>(raw_tag[sp]))) ++sp;
        std::string full_name = raw_tag.substr(0, sp);
        size_t colon = full_name.find(':');
        std::string local = (colon == std::string::npos) ? full_name : full_name.substr(colon + 1);

        if (!is_closing) {
            XmlNode node;
            node.begin = lt;
            node.open_end = node.end = node.close_begin = gt + 1;
            node.local_name = std::move(local);
            if (sp < raw_tag.size()) {
                parse_xml_attributes(raw_tag.substr(sp), node.attrs);
            }
            stack.back()->children.push_back(std::move(node));
            if (!self_closing) {
                stack.push_back(&stack.back()->children.back());
            }
        } else {
            if (stack.size() < 2 || stack.back()->local_name != local) return false;
            stack.back()->close_begin = lt;
            stack.back()->end = gt + 1;
            stack.pop_back();
        }
    }

    if (stack.size() != 1 || dummy_root.children.size() != 1) return false;
    root_out = std::move(dummy_root.children.front());
    return true;
}

// ---------------------------------------------------------------------------
// DOCX Theme + Style Inheritance + Rich Parsing
// ---------------------------------------------------------------------------
struct ThemeFonts {
    std::wstring major_latin = L"Microsoft YaHei";
    std::wstring major_ea = L"Microsoft YaHei";
    std::wstring minor_latin = L"Microsoft YaHei";
    std::wstring minor_ea = L"Microsoft YaHei";
};

struct StyleDelta {
    std::string style_id;
    std::string name_lower;
    std::string based_on;

    bool has_align = false;
    int align = 0;
    bool has_heading = false;
    int heading_level = 0;
    bool has_sb = false;
    int space_before_twips = 0;
    bool has_sa = false;
    int space_after_twips = 0;
    bool has_sl = false;
    int line_spacing_twips = 0;
    bool line_rule_auto = true;
    bool has_ind_l = false;
    int indent_left_twips = 0;
    bool has_ind_r = false;
    int indent_right_twips = 0;
    bool has_ind_f = false;
    int first_line_twips = 0;
    bool has_page_break = false;
    bool page_break_before = false;

    bool has_font = false;
    std::wstring font_family;
    bool has_size = false;
    float font_size_pt = 12.0f;
    bool has_bold = false;
    bool bold = false;
    bool has_italic = false;
    bool italic = false;
    bool has_underline = false;
    bool underline = false;
    bool has_strike = false;
    bool strike = false;
    bool has_color = false;
    Color color = make_color(0x1E, 0x29, 0x3B);
    bool has_bg = false;
    Color bg_color = make_color(0xFE, 0xF0, 0x8A);
};

int parse_int_safe(const std::string& s, int fallback = 0) {
    if (s.empty()) return fallback;
    try { return std::stoi(s); } catch (...) { return fallback; }
}

bool parse_ooxml_bool_node(const XmlNode& n) {
    std::string v = to_lower_ascii(n.attr("val"));
    if (v.empty()) return true;
    return v != "0" && v != "false" && v != "off" && v != "none";
}

Color parse_highlight_name(const std::string& raw) {
    std::string v = to_lower_ascii(raw);
    if (v == "yellow") return make_color(0xFF, 0xFF, 0x00);
    if (v == "green") return make_color(0x00, 0xFF, 0x00);
    if (v == "cyan") return make_color(0x00, 0xFF, 0xFF);
    if (v == "magenta") return make_color(0xFF, 0x00, 0xFF);
    if (v == "blue") return make_color(0x00, 0x00, 0xFF);
    if (v == "red") return make_color(0xFF, 0x00, 0x00);
    if (v == "lightgray") return make_color(0xD3, 0xD3, 0xD3);
    return make_color(0xFE, 0xF0, 0x8A);
}

void parse_pPr_into_delta(const XmlNode& pPr, StyleDelta& d) {
    for (const auto& ch : pPr.children) {
        if (ch.local_name == "jc") {
            std::string v = to_lower_ascii(ch.attr("val"));
            d.has_align = true;
            if (v == "center") d.align = 1;
            else if (v == "right" || v == "end") d.align = 2;
            else if (v == "both" || v == "distribute") d.align = 3;
            else d.align = 0;
        } else if (ch.local_name == "spacing") {
            std::string b = ch.attr("before");
            std::string a = ch.attr("after");
            std::string l = ch.attr("line");
            std::string lr = to_lower_ascii(ch.attr("lineRule"));
            if (!b.empty()) { d.has_sb = true; d.space_before_twips = parse_int_safe(b); }
            if (!a.empty()) { d.has_sa = true; d.space_after_twips = parse_int_safe(a); }
            if (!l.empty()) {
                d.has_sl = true;
                d.line_spacing_twips = parse_int_safe(l);
                d.line_rule_auto = (lr.empty() || lr == "auto");
            }
        } else if (ch.local_name == "ind") {
            std::string l = ch.attr("left");
            if (l.empty()) l = ch.attr("start");
            std::string r = ch.attr("right");
            if (r.empty()) r = ch.attr("end");
            std::string f = ch.attr("firstLine");
            std::string h = ch.attr("hanging");
            if (!l.empty()) { d.has_ind_l = true; d.indent_left_twips = parse_int_safe(l); }
            if (!r.empty()) { d.has_ind_r = true; d.indent_right_twips = parse_int_safe(r); }
            if (!f.empty()) { d.has_ind_f = true; d.first_line_twips = parse_int_safe(f); }
            else if (!h.empty()) { d.has_ind_f = true; d.first_line_twips = -parse_int_safe(h); }
        } else if (ch.local_name == "outlineLvl") {
            int lvl = parse_int_safe(ch.attr("val"), -1);
            if (lvl >= 0 && lvl <= 2) {
                d.has_heading = true;
                d.heading_level = lvl + 1;
            }
        } else if (ch.local_name == "pageBreakBefore") {
            d.has_page_break = true;
            d.page_break_before = parse_ooxml_bool_node(ch);
        }
    }
}

void parse_rPr_into_delta(const XmlNode& rPr, const ThemeFonts& theme, StyleDelta& d) {
    for (const auto& ch : rPr.children) {
        if (ch.local_name == "rFonts") {
            std::string fn = ch.attr("eastAsia");
            if (fn.empty()) fn = ch.attr("ascii");
            if (fn.empty()) fn = ch.attr("hAnsi");
            if (!fn.empty()) {
                d.has_font = true;
                d.font_family = utf8_to_wide(fn);
            } else {
                std::string eat = ch.attr("eastAsiaTheme");
                std::string ast = ch.attr("asciiTheme");
                if (!eat.empty()) {
                    d.has_font = true;
                    d.font_family = (eat.find("major") != std::string::npos) ? theme.major_ea : theme.minor_ea;
                } else if (!ast.empty()) {
                    d.has_font = true;
                    d.font_family = (ast.find("major") != std::string::npos) ? theme.major_latin : theme.minor_latin;
                }
            }
        } else if (ch.local_name == "sz") {
            std::string v = ch.attr("val");
            if (!v.empty()) {
                try {
                    float half_pt = std::stof(v);
                    if (half_pt > 0.0f) {
                        d.has_size = true;
                        d.font_size_pt = half_pt / 2.0f;
                    }
                } catch (...) {}
            }
        } else if (ch.local_name == "b") {
            d.has_bold = true;
            d.bold = parse_ooxml_bool_node(ch);
        } else if (ch.local_name == "i") {
            d.has_italic = true;
            d.italic = parse_ooxml_bool_node(ch);
        } else if (ch.local_name == "u") {
            std::string v = to_lower_ascii(ch.attr("val"));
            d.has_underline = true;
            d.underline = (v != "none" && v != "false" && v != "0");
        } else if (ch.local_name == "strike" || ch.local_name == "dstrike") {
            d.has_strike = true;
            d.strike = parse_ooxml_bool_node(ch);
        } else if (ch.local_name == "color") {
            std::string v = ch.attr("val");
            Color c{};
            if (to_lower_ascii(v) != "auto" && parse_color_css_or_hex(v, c)) {
                d.has_color = true;
                d.color = c;
            }
        } else if (ch.local_name == "shd") {
            Color fill;
            if (parse_color_css_or_hex(ch.attr("fill"), fill)) {
                d.has_bg = true;
                d.bg_color = fill;
            }
        } else if (ch.local_name == "highlight") {
            std::string v = ch.attr("val");
            if (!v.empty() && to_lower_ascii(v) != "none") {
                d.has_bg = true;
                d.bg_color = parse_highlight_name(v);
            }
        }
    }
}

void merge_delta(StyleDelta& base, const StyleDelta& over) {
    if (over.has_align) { base.has_align = true; base.align = over.align; }
    if (over.has_heading) { base.has_heading = true; base.heading_level = over.heading_level; }
    if (over.has_sb) { base.has_sb = true; base.space_before_twips = over.space_before_twips; }
    if (over.has_sa) { base.has_sa = true; base.space_after_twips = over.space_after_twips; }
    if (over.has_sl) {
        base.has_sl = true;
        base.line_spacing_twips = over.line_spacing_twips;
        base.line_rule_auto = over.line_rule_auto;
    }
    if (over.has_ind_l) { base.has_ind_l = true; base.indent_left_twips = over.indent_left_twips; }
    if (over.has_ind_r) { base.has_ind_r = true; base.indent_right_twips = over.indent_right_twips; }
    if (over.has_ind_f) { base.has_ind_f = true; base.first_line_twips = over.first_line_twips; }
    if (over.has_page_break) { base.has_page_break = true; base.page_break_before = over.page_break_before; }
    if (over.has_font) { base.has_font = true; base.font_family = over.font_family; }
    if (over.has_size) { base.has_size = true; base.font_size_pt = over.font_size_pt; }
    if (over.has_bold) { base.has_bold = true; base.bold = over.bold; }
    if (over.has_italic) { base.has_italic = true; base.italic = over.italic; }
    if (over.has_underline) { base.has_underline = true; base.underline = over.underline; }
    if (over.has_strike) { base.has_strike = true; base.strike = over.strike; }
    if (over.has_color) { base.has_color = true; base.color = over.color; }
    if (over.has_bg) { base.has_bg = true; base.bg_color = over.bg_color; }
}

ThemeFonts parse_theme_fonts(const ZipReader& zr) {
    ThemeFonts tf;
    std::string xml;
    if (!zr.read_entry("word/theme/theme1.xml", xml)) return tf;
    XmlNode root;
    if (!parse_xml_tree(xml, root)) return tf;

    auto extract_group = [](const XmlNode* grp, std::wstring& latin_out, std::wstring& ea_out) {
        if (!grp) return;
        for (const auto& ch : grp->children) {
            if (ch.local_name == "latin") {
                std::string t = ch.attr("typeface");
                if (!t.empty()) latin_out = utf8_to_wide(t);
            } else if (ch.local_name == "ea") {
                std::string t = ch.attr("typeface");
                if (!t.empty()) ea_out = utf8_to_wide(t);
            } else if (ch.local_name == "font" && ea_out.empty()) {
                std::string sc = ch.attr("script");
                if (sc == "Hans" || sc == "Hant") {
                    std::string t = ch.attr("typeface");
                    if (!t.empty()) ea_out = utf8_to_wide(t);
                }
            }
        }
    };

    if (const XmlNode* maj = root.find_descendant("majorFont")) extract_group(maj, tf.major_latin, tf.major_ea);
    if (const XmlNode* minf = root.find_descendant("minorFont")) extract_group(minf, tf.minor_latin, tf.minor_ea);
    return tf;
}

struct StyleSheet {
    StyleDelta doc_defaults;
    std::map<std::string, StyleDelta> para_styles;
    std::string default_para_style_id;

    StyleDelta resolve(const std::string& style_id) const {
        StyleDelta result = doc_defaults;
        std::vector<const StyleDelta*> chain;
        std::string cur_id = style_id.empty() ? default_para_style_id : style_id;
        for (int depth = 0; depth < 16 && !cur_id.empty(); ++depth) {
            auto it = para_styles.find(cur_id);
            if (it == para_styles.end()) break;
            chain.push_back(&it->second);
            cur_id = it->second.based_on;
        }
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
            merge_delta(result, **it);
        }
        return result;
    }
};

StyleSheet parse_styles_xml(const ZipReader& zr, const ThemeFonts& theme) {
    StyleSheet ss;
    std::string xml;
    if (!zr.read_entry("word/styles.xml", xml)) return ss;
    XmlNode root;
    if (!parse_xml_tree(xml, root)) return ss;

    if (const XmlNode* dd = root.child("docDefaults")) {
        if (const XmlNode* pdef = dd->child("pPrDefault")) {
            if (const XmlNode* pPr = pdef->child("pPr")) parse_pPr_into_delta(*pPr, ss.doc_defaults);
        }
        if (const XmlNode* rdef = dd->child("rPrDefault")) {
            if (const XmlNode* rPr = rdef->child("rPr")) parse_rPr_into_delta(*rPr, theme, ss.doc_defaults);
        }
    }

    for (const auto& st : root.children) {
        if (st.local_name != "style") continue;
        std::string type = to_lower_ascii(st.attr("type"));
        if (type != "paragraph" && !type.empty()) continue;

        StyleDelta d;
        d.style_id = st.attr("styleId");
        if (d.style_id.empty()) continue;
        if (st.attr("default") == "1") ss.default_para_style_id = d.style_id;

        if (const XmlNode* nm = st.child("name")) {
            d.name_lower = to_lower_ascii(nm->attr("val"));
            if (d.name_lower == "heading 1" || d.name_lower == "title") {
                d.has_heading = true; d.heading_level = 1;
            } else if (d.name_lower == "heading 2") {
                d.has_heading = true; d.heading_level = 2;
            } else if (d.name_lower == "heading 3") {
                d.has_heading = true; d.heading_level = 3;
            }
        }
        if (const XmlNode* bo = st.child("basedOn")) d.based_on = bo->attr("val");
        if (const XmlNode* pPr = st.child("pPr")) parse_pPr_into_delta(*pPr, d);
        if (const XmlNode* rPr = st.child("rPr")) parse_rPr_into_delta(*rPr, theme, d);
        ss.para_styles[d.style_id] = std::move(d);
    }
    return ss;
}

std::map<std::string, std::string> parse_document_rels(const ZipReader& zr) {
    std::map<std::string, std::string> rels;
    std::string xml;
    if (!zr.read_entry("word/_rels/document.xml.rels", xml)) return rels;
    XmlNode root;
    if (!parse_xml_tree(xml, root)) return rels;
    for (const auto& ch : root.children) {
        if (ch.local_name != "Relationship") continue;
        std::string id = ch.attr("Id");
        std::string target = ch.attr("Target");
        if (id.empty() || target.empty() || to_lower_ascii(ch.attr("TargetMode")) == "external" ||
            target.find(':') != std::string::npos) continue;
        while (!target.empty() && target[0] == '/') target.erase(target.begin());
        if (target.rfind("word/", 0) != 0 && target.rfind("../", 0) != 0) {
            target = "word/" + target;
        }
        rels[id] = target;
    }
    return rels;
}

using Numbering = std::map<int, std::map<int, int>>;

Numbering parse_numbering(const ZipReader& archive) {
    Numbering numbering;
    std::string xml;
    XmlNode root;
    if (!archive.read_entry("word/numbering.xml", xml) || !parse_xml_tree(xml, root)) return {};
    Numbering abstracts;
    for (const auto& def : root.children) {
        if (def.local_name != "abstractNum") continue;
        for (const auto& level : def.children) {
            if (level.local_name != "lvl") continue;
            auto fmt = level.child("numFmt");
            if (!fmt) continue;
            abstracts[parse_int_safe(def.attr("abstractNumId"))][parse_int_safe(level.attr("ilvl"))] =
                fmt->attr("val") == "bullet" ? 1 : (fmt->attr("val") == "none" ? 0 : 2);
        }
    }
    for (const auto& def : root.children) {
        if (auto ref = def.child("abstractNumId"); def.local_name == "num" && ref) {
            numbering[parse_int_safe(def.attr("numId"))] = abstracts[parse_int_safe(ref->attr("val"))];
        }
    }
    return numbering;
}

struct DocxParseContext {
    const ZipReader& zr;
    const ThemeFonts& theme;
    const StyleSheet& styles;
    const std::map<std::string, std::string>& rels;
    const Numbering& numbering;
};

BorderSpec parse_border_node(const XmlNode& bn) {
    BorderSpec spec;
    std::string val = to_lower_ascii(bn.attr("val"));
    if (val.empty() || val == "none" || val == "nil") return spec;
    spec.present = true;
    spec.size_eighth_pt = std::max(1, parse_int_safe(bn.attr("sz"), 4));
    Color c{};
    std::string col = bn.attr("color");
    if (to_lower_ascii(col) != "auto" && parse_color_css_or_hex(col, c)) {
        spec.color = c;
    } else {
        spec.color = make_color(0xBF, 0xC7, 0xD5);
    }
    return spec;
}

void apply_delta_to_run(const StyleDelta& d, TextRun& r) {
    if (d.has_font && !d.font_family.empty()) r.font_family = d.font_family;
    if (d.has_size && d.font_size_pt > 0.0f) r.font_size_pt = d.font_size_pt;
    if (d.has_bold) r.bold = d.bold;
    if (d.has_italic) r.italic = d.italic;
    if (d.has_underline) r.underline = d.underline;
    if (d.has_strike) r.strike = d.strike;
    if (d.has_color) { r.has_color = true; r.color = d.color; }
    if (d.has_bg) { r.has_bg = true; r.bg_color = d.bg_color; }
}

void parse_docx_run_into(const XmlNode& r_node, const StyleDelta& para_base, const DocxParseContext& ctx, Paragraph& para) {
    StyleDelta merged = para_base;
    if (const XmlNode* rPr = r_node.child("rPr")) {
        parse_rPr_into_delta(*rPr, ctx.theme, merged);
    }

    TextRun cur_text;
    apply_delta_to_run(merged, cur_text);
    auto flush_text = [&]() {
        if (!cur_text.text.empty()) {
            para.runs.push_back(cur_text);
            cur_text.text.clear();
        }
    };

    for (const auto& ch : r_node.children) {
        if (ch.local_name == "t") {
            cur_text.text += utf8_to_wide(ch.text);
        } else if (ch.local_name == "tab") {
            cur_text.text.push_back(L'\t');
        } else if (ch.local_name == "br" || ch.local_name == "cr") {
            std::string btype = to_lower_ascii(ch.attr("type"));
            if (btype == "page") {
                flush_text();
                TextRun pb;
                pb.is_page_break = true;
                para.runs.push_back(std::move(pb));
            } else {
                cur_text.text.push_back(L'\n');
            }
        } else if (ch.local_name == "drawing") {
            const XmlNode* blip = ch.find_descendant("blip");
            if (!blip) continue;
            std::string rid = blip->attr("embed");
            if (rid.empty()) rid = blip->attr("link");
            auto it = ctx.rels.find(rid);
            if (it == ctx.rels.end()) continue;

            std::string img_bytes;
            if (!ctx.zr.read_entry(it->second, img_bytes) || img_bytes.empty()) continue;

            flush_text();
            TextRun img_run;
            img_run.is_image = true;
            img_run.image.data.assign(
                reinterpret_cast<const uint8_t*>(img_bytes.data()),
                reinterpret_cast<const uint8_t*>(img_bytes.data() + img_bytes.size()));

            if (img_run.image.data.size() >= 4 &&
                img_run.image.data[0] == 0x89 && img_run.image.data[1] == 0x50) {
                img_run.image.format = "png";
            } else if (img_run.image.data.size() >= 2 &&
                       img_run.image.data[0] == 0xFF && img_run.image.data[1] == 0xD8) {
                img_run.image.format = "jpeg";
            } else {
                std::string low_path = to_lower_ascii(it->second);
                img_run.image.format = (low_path.find(".jpg") != std::string::npos ||
                                        low_path.find(".jpeg") != std::string::npos) ? "jpeg" : "png";
            }

            if (const XmlNode* ext = ch.find_descendant("extent")) {
                int64_t cx = 0, cy = 0;
                try { cx = std::stoll(ext->attr("cx")); } catch (...) {}
                try { cy = std::stoll(ext->attr("cy")); } catch (...) {}
                if (cx > 0) img_run.image.width_twips = static_cast<int>(cx / 635);
                if (cy > 0) img_run.image.height_twips = static_cast<int>(cy / 635);
            }
            if (const XmlNode* docPr = ch.find_descendant("docPr")) {
                std::string descr = docPr->attr("descr");
                if (descr.empty()) descr = docPr->attr("name");
                if (!descr.empty()) img_run.image.alt_text = utf8_to_wide(descr);
            }
            para.runs.push_back(std::move(img_run));
        }
    }
    flush_text();
}

Paragraph parse_docx_paragraph(const XmlNode& p_node, const DocxParseContext& ctx) {
    std::string style_id;
    const XmlNode* pPr = p_node.child("pPr");
    if (pPr) {
        if (const XmlNode* ps = pPr->child("pStyle")) style_id = ps->attr("val");
    }

    StyleDelta base = ctx.styles.resolve(style_id);
    if (pPr) {
        parse_pPr_into_delta(*pPr, base);
        if (const XmlNode* prPr = pPr->child("rPr")) parse_rPr_into_delta(*prPr, ctx.theme, base);
    }

    Paragraph para;
    if (base.has_heading) para.heading_level = base.heading_level;
    if (base.has_align) para.align = base.align;
    if (base.has_sb) para.space_before_twips = base.space_before_twips;
    if (base.has_sa) para.space_after_twips = base.space_after_twips;
    if (base.has_sl) {
        para.line_spacing_twips = base.line_spacing_twips;
        para.line_rule_auto = base.line_rule_auto;
    }
    if (base.has_ind_l) para.indent_left_twips = base.indent_left_twips;
    if (base.has_ind_r) para.indent_right_twips = base.indent_right_twips;
    if (base.has_ind_f) para.first_line_twips = base.first_line_twips;
    if (base.has_page_break) para.page_break_before = base.page_break_before;

    if (pPr) {
        if (auto num = pPr->child("numPr")) {
            const auto* id = num->child("numId");
            const auto* level = num->child("ilvl");
            int n = id ? parse_int_safe(id->attr("val")) : 0;
            int l = level ? parse_int_safe(level->attr("val")) : 0;
            if (n) para.list_type = 1;
            if (auto it = ctx.numbering.find(n); it != ctx.numbering.end()) {
                if (auto fmt = it->second.find(l); fmt != it->second.end()) para.list_type = fmt->second;
            }
        } else if (style_id == "ListNumber") para.list_type = 2;
        else if (style_id == "ListBullet") para.list_type = 1;
        if (const XmlNode* shd = pPr->child("shd")) {
            Color c{};
            std::string fill = shd->attr("fill");
            if (to_lower_ascii(fill) != "auto" && parse_color_css_or_hex(fill, c)) {
                para.has_shading = true;
                para.shading_color = c;
            }
        }
    }

    for (const auto& ch : p_node.children) {
        if (ch.local_name == "r") {
            parse_docx_run_into(ch, base, ctx, para);
        } else if (ch.local_name == "hyperlink" || ch.local_name == "smartTag" || ch.local_name == "sdt") {
            for (const auto& sub : ch.children) {
                if (sub.local_name == "r") {
                    parse_docx_run_into(sub, base, ctx, para);
                } else if (sub.local_name == "sdtContent") {
                    for (const auto& sub2 : sub.children) {
                        if (sub2.local_name == "r") parse_docx_run_into(sub2, base, ctx, para);
                    }
                }
            }
        }
    }
    return para;
}

Table parse_docx_table(const XmlNode& tbl_node, const DocxParseContext& ctx) {
    Table tbl;
    int default_pad_t = 60, default_pad_b = 60, default_pad_l = 100, default_pad_r = 100;
    BorderSpec default_t, default_b, default_l, default_r, default_h, default_v;

    if (const XmlNode* tblPr = tbl_node.child("tblPr")) {
        if (const XmlNode* jc = tblPr->child("jc")) {
            std::string v = to_lower_ascii(jc->attr("val"));
            if (v == "center") tbl.align = 1;
            else if (v == "right" || v == "end") tbl.align = 2;
        }
        if (const XmlNode* mar = tblPr->child("tblCellMar")) {
            if (const XmlNode* t = mar->child("top")) default_pad_t = parse_int_safe(t->attr("w"), default_pad_t);
            if (const XmlNode* b = mar->child("bottom")) default_pad_b = parse_int_safe(b->attr("w"), default_pad_b);
            if (const XmlNode* l = mar->child("left")) default_pad_l = parse_int_safe(l->attr("w"), default_pad_l);
            if (const XmlNode* r = mar->child("right")) default_pad_r = parse_int_safe(r->attr("w"), default_pad_r);
        }
        if (const XmlNode* bdr = tblPr->child("tblBorders")) {
            if (const XmlNode* n = bdr->child("top")) default_t = parse_border_node(*n);
            if (const XmlNode* n = bdr->child("bottom")) default_b = parse_border_node(*n);
            if (const XmlNode* n = bdr->child("left")) default_l = parse_border_node(*n);
            if (const XmlNode* n = bdr->child("right")) default_r = parse_border_node(*n);
            if (const XmlNode* n = bdr->child("insideH")) default_h = parse_border_node(*n);
            if (const XmlNode* n = bdr->child("insideV")) default_v = parse_border_node(*n);
        }
    }

    if (const XmlNode* grid = tbl_node.child("tblGrid")) {
        for (const auto& gc : grid->children) {
            if (gc.local_name == "gridCol") tbl.col_widths_twips.push_back(parse_int_safe(gc.attr("w"), 2400));
        }
    }

    std::vector<const XmlNode*> tr_nodes;
    for (const auto& ch : tbl_node.children) {
        if (ch.local_name == "tr") tr_nodes.push_back(&ch);
    }

    for (size_t ri = 0; ri < tr_nodes.size(); ++ri) {
        const XmlNode& tr_node = *tr_nodes[ri];
        TableRow row;
        if (const XmlNode* trPr = tr_node.child("trPr")) {
            if (trPr->child("tblHeader")) row.is_header = true;
            if (const XmlNode* jc = trPr->child("jc")) {
                if (to_lower_ascii(jc->attr("val")) == "center") tbl.align = 1;
            }
        }

        std::vector<const XmlNode*> tc_nodes;
        for (const auto& ch : tr_node.children) {
            if (ch.local_name == "tc") tc_nodes.push_back(&ch);
        }

        for (size_t ci = 0; ci < tc_nodes.size(); ++ci) {
            const XmlNode& tc_node = *tc_nodes[ci];
            TableCell cell;
            cell.pad_top_twips = default_pad_t;
            cell.pad_bottom_twips = default_pad_b;
            cell.pad_left_twips = default_pad_l;
            cell.pad_right_twips = default_pad_r;
            cell.top = (ri == 0) ? default_t : default_h;
            cell.bottom = (ri + 1 == tr_nodes.size()) ? default_b : default_h;
            cell.left = (ci == 0) ? default_l : default_v;
            cell.right = (ci + 1 == tc_nodes.size()) ? default_r : default_v;

            if (const XmlNode* tcPr = tc_node.child("tcPr")) {
                if (const XmlNode* tcw = tcPr->child("tcW")) cell.width_twips = parse_int_safe(tcw->attr("w"), 0);
                if (const XmlNode* gs = tcPr->child("gridSpan")) cell.grid_span = std::max(1, parse_int_safe(gs->attr("val"), 1));
                if (const XmlNode* shd = tcPr->child("shd")) {
                    std::string fill = shd->attr("fill");
                    Color bg{};
                    if (to_lower_ascii(fill) != "auto" && parse_color_css_or_hex(fill, bg)) {
                        cell.has_bg = true;
                        cell.bg_color = bg;
                    }
                }
                if (const XmlNode* va = tcPr->child("vAlign")) {
                    std::string v = to_lower_ascii(va->attr("val"));
                    if (v == "center") cell.v_align = 1;
                    else if (v == "bottom") cell.v_align = 2;
                }
                if (const XmlNode* bdr = tcPr->child("tcBorders")) {
                    if (const XmlNode* n = bdr->child("top")) cell.top = parse_border_node(*n);
                    if (const XmlNode* n = bdr->child("bottom")) cell.bottom = parse_border_node(*n);
                    if (const XmlNode* n = bdr->child("left")) cell.left = parse_border_node(*n);
                    if (const XmlNode* n = bdr->child("right")) cell.right = parse_border_node(*n);
                }
                if (const XmlNode* mar = tcPr->child("tcMar")) {
                    if (const XmlNode* n = mar->child("top")) cell.pad_top_twips = parse_int_safe(n->attr("w"), cell.pad_top_twips);
                    if (const XmlNode* n = mar->child("bottom")) cell.pad_bottom_twips = parse_int_safe(n->attr("w"), cell.pad_bottom_twips);
                    if (const XmlNode* n = mar->child("left")) cell.pad_left_twips = parse_int_safe(n->attr("w"), cell.pad_left_twips);
                    if (const XmlNode* n = mar->child("right")) cell.pad_right_twips = parse_int_safe(n->attr("w"), cell.pad_right_twips);
                }
            }
            if (cell.width_twips <= 0 && ci < tbl.col_widths_twips.size()) {
                cell.width_twips = tbl.col_widths_twips[ci];
            }

            for (const auto& ch : tc_node.children) {
                if (ch.local_name == "p") {
                    cell.paragraphs.push_back(parse_docx_paragraph(ch, ctx));
                }
            }
            if (cell.paragraphs.empty()) cell.paragraphs.push_back(Paragraph{});
            row.cells.push_back(std::move(cell));
        }
        if (!row.cells.empty()) tbl.rows.push_back(std::move(row));
    }
    return tbl;
}

bool parse_docx_model(const ZipReader& zr, std::string& xml, XmlNode& doc_root,
                      DocumentModel& out, std::string* error) {
    if (!zr.read_entry("word/document.xml", xml, error)) return false;
    if (!parse_xml_tree(xml, doc_root) || !doc_root.child("body")) {
        if (error) *error = "解析 word/document.xml 失败";
        return false;
    }

    ThemeFonts theme = parse_theme_fonts(zr);
    StyleSheet styles = parse_styles_xml(zr, theme);
    auto rels = parse_document_rels(zr);
    auto numbering = parse_numbering(zr);
    DocxParseContext ctx{zr, theme, styles, rels, numbering};
    for (const auto& ch : doc_root.child("body")->children) {
        if (ch.local_name == "p") {
            out.blocks.push_back(DocBlock::make_paragraph(parse_docx_paragraph(ch, ctx)));
        } else if (ch.local_name == "tbl") {
            out.blocks.push_back(DocBlock::make_table(parse_docx_table(ch, ctx)));
        } else {
            continue;
        }
        out.blocks.back().source_block = out.blocks.size();
    }
    return true;
}

bool load_docx_model_utf8(const std::string& path_utf8, DocumentModel& out, std::string* error) {
    auto source = std::make_shared<DocxSource>();
    if (!source->archive.open_file_utf8(path_utf8, error)) return false;
    std::string xml;
    XmlNode doc_root;
    if (!parse_docx_model(source->archive, xml, doc_root, out, error)) return false;
    // Only display referenced package parts. Word OLE objects are separate
    // from w:drawing images and must never be activated just to preview them.
    auto rels = parse_document_rels(source->archive);
    std::set<std::string> shown;
    size_t remaining = media_preview_budget;
    auto collect = [&](auto&& self, const XmlNode& node) -> void {
        if (shown.size() >= 256) return;
        std::string id;
        if (node.local_name == "object" && node.find_descendant("OLEObject"))
            id = node.find_descendant("OLEObject")->attr("id");
        else if (node.local_name == "OLEObject") id = node.attr("id");
        else if (node.local_name == "videoFile") id = node.attr("link");
        else if (node.local_name == "media") id = node.attr("embed");
        if (!id.empty()) {
            auto it = rels.find(id);
            if (it != rels.end() && shown.insert(it->second).second) {
                auto& item = out.media.emplace_back();
                read_package_media(source->archive, it->second, item, remaining);
                if (const auto* image = node.find_descendant("imagedata")) {
                    auto ref = rels.find(image->attr("id"));
                    if (ref != rels.end()) {
                        auto poster = std::make_shared<EmbeddedMedia>();
                        if (read_package_media(source->archive, ref->second, *poster, remaining) &&
                            poster->mime.starts_with("image/")) item.poster = std::move(poster);
                    }
                }
            }
        }
        for (const auto& child : node.children) self(self, child);
    };
    collect(collect, *doc_root.child("body"));
    if (out.blocks.empty()) out.blocks.push_back(DocBlock::make_paragraph());
    out.docx_source = std::move(source);
    return true;
}

std::string word_text(const std::wstring& text) {
    std::string xml;
    size_t first = 0;
    for (size_t i = 0; i <= text.size(); ++i) {
        if (i != text.size() && text[i] != L'\t' && text[i] != L'\n' && text[i] != L'\r') continue;
        if (i > first) xml += "<w:t xml:space=\"preserve\">" + xml_escape(wide_to_utf8(text.substr(first, i - first))) + "</w:t>";
        if (i != text.size() && text[i] != L'\r') xml += text[i] == L'\t' ? "<w:tab/>" : "<w:br/>";
        first = i + 1;
    }
    return xml;
}

// The writer assigns package-local IDs. Existing relationships and numbering definitions
// remain untouched. New media and list definitions use fresh identifiers.
struct WordParts {
    ZipWriter zip;
    std::string rels;
    std::string types;
    std::string numbers;
    std::string extra_rels;
    std::string extra_types;
    std::string extra_abstract;
    std::string extra_numbers;
    int next_number = 1;
    int next_abstract = 0;
    int list_id[3]{};
    unsigned next_id = 1;
    const ZipReader* source = nullptr;

    std::string new_id() {
        std::string id;
        do { id = "oaiof" + std::to_string(next_id++); } while (rels.find(id) != std::string::npos);
        return id;
    }
    void ensure_extension(const std::string& ext, const std::string& type) {
        auto key = "Extension=\"" + ext + "\"";
        if (types.find(key) == std::string::npos && extra_types.find(key) == std::string::npos) {
            extra_types += "<Default " + key + " ContentType=\"" + type + "\"/>";
        }
    }
    std::string list_props(int kind) {
        if (kind != 1 && kind != 2) return {};
        if (!list_id[kind]) {
            if (numbers.empty()) {
                numbers = "<w:numbering xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"></w:numbering>";
                extra_rels += "<Relationship Id=\"" + new_id() + "\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/numbering\" Target=\"numbering.xml\"/>";
                extra_types += "<Override PartName=\"/word/numbering.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.numbering+xml\"/>";
            }
            const std::string abstract = std::to_string(next_abstract++);
            list_id[kind] = next_number++;
            extra_abstract += "<w:abstractNum w:abstractNumId=\"" + abstract + "\"><w:lvl w:ilvl=\"0\"><w:start w:val=\"1\"/>";
            extra_abstract += kind == 1 ? "<w:numFmt w:val=\"bullet\"/><w:lvlText w:val=\"•\"/>"
                                        : "<w:numFmt w:val=\"decimal\"/><w:lvlText w:val=\"%1.\"/>";
            extra_abstract += "<w:pPr><w:ind w:left=\"720\" w:hanging=\"360\"/></w:pPr></w:lvl></w:abstractNum>";
            extra_numbers += "<w:num w:numId=\"" + std::to_string(list_id[kind]) + "\"><w:abstractNumId w:val=\"" + abstract + "\"/></w:num>";
        }
        return "<w:numPr><w:ilvl w:val=\"0\"/><w:numId w:val=\"" + std::to_string(list_id[kind]) + "\"/></w:numPr>";
    }
};

void write_docx_paragraph_xml(
    std::ostringstream& doc,
    const Paragraph& p,
    WordParts& parts) {
    doc << "<w:p>";
    bool need_pPr = (p.heading_level >= 1 && p.heading_level <= 3) || p.align != 0 ||
                    p.list_type != 0 || p.space_before_twips > 0 || p.space_after_twips > 0 ||
                    p.line_spacing_twips > 0 || p.indent_left_twips != 0 || p.indent_right_twips != 0 ||
                    p.first_line_twips != 0 || p.page_break_before;
    if (need_pPr) {
        doc << "<w:pPr>";
        if (p.heading_level >= 1 && p.heading_level <= 3) {
            doc << "<w:pStyle w:val=\"Heading" << p.heading_level << "\"/>";
        } else if (p.list_type == 1) {
            doc << "<w:pStyle w:val=\"ListBullet\"/>";
        } else if (p.list_type == 2) {
            doc << "<w:pStyle w:val=\"ListNumber\"/>";
        }
        doc << parts.list_props(p.list_type);
        if (p.page_break_before) doc << "<w:pageBreakBefore/>";
        if (p.space_before_twips > 0 || p.space_after_twips > 0 || p.line_spacing_twips > 0) {
            doc << "<w:spacing";
            if (p.space_before_twips > 0) doc << " w:before=\"" << p.space_before_twips << "\"";
            if (p.space_after_twips > 0) doc << " w:after=\"" << p.space_after_twips << "\"";
            if (p.line_spacing_twips > 0) {
                doc << " w:line=\"" << p.line_spacing_twips << "\" w:lineRule=\""
                    << (p.line_rule_auto ? "auto" : "exact") << "\"";
            }
            doc << "/>";
        }
        if (p.indent_left_twips != 0 || p.indent_right_twips != 0 || p.first_line_twips != 0) {
            doc << "<w:ind";
            if (p.indent_left_twips != 0) doc << " w:left=\"" << p.indent_left_twips << "\"";
            if (p.indent_right_twips != 0) doc << " w:right=\"" << p.indent_right_twips << "\"";
            if (p.first_line_twips > 0) doc << " w:firstLine=\"" << p.first_line_twips << "\"";
            else if (p.first_line_twips < 0) doc << " w:hanging=\"" << (-p.first_line_twips) << "\"";
            doc << "/>";
        }
        if (p.align == 1) doc << "<w:jc w:val=\"center\"/>";
        else if (p.align == 2) doc << "<w:jc w:val=\"right\"/>";
        else if (p.align == 3) doc << "<w:jc w:val=\"both\"/>";
        doc << "</w:pPr>";
    }

    for (const auto& r : p.runs) {
        if (r.is_page_break) {
            doc << "<w:r><w:br w:type=\"page\"/></w:r>";
            continue;
        }
        if (r.is_image && !r.image.data.empty()) {
            std::string ext = (r.image.format == "jpeg" || r.image.format == "jpg") ? "jpg" : "png";
            parts.ensure_extension(ext, ext == "png" ? "image/png" : "image/jpeg");
            std::string rid, media_target;
            do {
                rid = parts.new_id();
                media_target = "media/" + rid + "." + ext;
            } while (parts.source && parts.source->has_entry("word/" + media_target));
            unsigned img_num = parts.next_id;
            parts.zip.add_entry("word/" + media_target, r.image.data);
            parts.extra_rels += "<Relationship Id=\"" + rid + "\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/image\" Target=\"" + media_target + "\"/>";
            int64_t cx = static_cast<int64_t>(r.image.width_twips > 0 ? r.image.width_twips : 4320) * 635;
            int64_t cy = static_cast<int64_t>(r.image.height_twips > 0 ? r.image.height_twips : 3240) * 635;
            doc << "<w:r><w:drawing xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\" "
                   "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">"
                   "<wp:inline distT=\"0\" distB=\"0\" distL=\"0\" distR=\"0\">"
                << "<wp:extent cx=\"" << cx << "\" cy=\"" << cy << "\"/>"
                << "<wp:docPr id=\"" << img_num << "\" name=\"Image " << img_num << "\" descr=\""
                << xml_escape(wide_to_utf8(r.image.alt_text)) << "\"/>"
                << "<a:graphic xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\">"
                << "<a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">"
                << "<pic:pic xmlns:pic=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">"
                << "<pic:nvPicPr><pic:cNvPr id=\"" << img_num << "\" name=\"Image " << img_num << "\"/><pic:cNvPicPr/></pic:nvPicPr>"
                << "<pic:blipFill><a:blip r:embed=\"" << rid << "\"/><a:stretch><a:fillRect/></a:stretch></pic:blipFill>"
                << "<pic:spPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"" << cx << "\" cy=\"" << cy << "\"/></a:xfrm>"
                << "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></pic:spPr>"
                << "</pic:pic></a:graphicData></a:graphic></wp:inline></w:drawing></w:r>";
            continue;
        }
        if (r.text.empty()) continue;
        doc << "<w:r><w:rPr>";
        std::string font_u8 = xml_escape(wide_to_utf8(r.font_family.empty() ? L"Microsoft YaHei" : r.font_family));
        doc << "<w:rFonts w:ascii=\"" << font_u8 << "\" w:hAnsi=\"" << font_u8
            << "\" w:eastAsia=\"" << font_u8 << "\" w:cs=\"" << font_u8 << "\"/>";
        if (r.bold) doc << "<w:b/>";
        if (r.italic) doc << "<w:i/>";
        if (r.underline) doc << "<w:u w:val=\"single\"/>";
        if (r.strike) doc << "<w:strike/>";
        if (r.has_bg) doc << "<w:shd w:val=\"clear\" w:fill=\"" << color_to_hex(r.bg_color) << "\"/>";
        if (r.has_color) doc << "<w:color w:val=\"" << color_to_hex(r.color) << "\"/>";
        int half_pt = static_cast<int>(std::lround((r.font_size_pt > 0.0f ? r.font_size_pt : 12.0f) * 2.0f));
        doc << "<w:sz w:val=\"" << half_pt << "\"/><w:szCs w:val=\"" << half_pt << "\"/>";
        doc << "</w:rPr>";
        doc << word_text(r.text);
        doc << "</w:r>";
    }
    doc << "</w:p>\n";
}

void write_word_block(std::ostringstream& doc, const DocBlock& blk, WordParts& parts) {
    auto write_border_xml = [&](const char* tag, const BorderSpec& b) {
        if (!b.present) return;
        doc << "<" << tag << " w:val=\"single\" w:sz=\"" << std::max(1, b.size_eighth_pt)
            << "\" w:space=\"0\" w:color=\"" << color_to_hex(b.color) << "\"/>";
    };

    if (blk.kind == DocBlock::Kind::Paragraph) {
        write_docx_paragraph_xml(doc, blk.paragraph, parts);
    } else {
        const auto& tbl = blk.table;
        doc << "<w:tbl><w:tblPr><w:tblW w:w=\"0\" w:type=\"auto\"/>";
        if (tbl.align == 1) doc << "<w:jc w:val=\"center\"/>";
        else if (tbl.align == 2) doc << "<w:jc w:val=\"right\"/>";
        doc << "</w:tblPr>";
        if (!tbl.col_widths_twips.empty()) {
            doc << "<w:tblGrid>";
            for (int w : tbl.col_widths_twips) doc << "<w:gridCol w:w=\"" << w << "\"/>";
            doc << "</w:tblGrid>";
        }
        for (const auto& row : tbl.rows) {
            doc << "<w:tr>";
            if (row.is_header) doc << "<w:trPr><w:tblHeader/></w:trPr>";
            for (const auto& cell : row.cells) {
                doc << "<w:tc><w:tcPr>";
                if (cell.width_twips > 0) doc << "<w:tcW w:w=\"" << cell.width_twips << "\" w:type=\"dxa\"/>";
                if (cell.grid_span > 1) doc << "<w:gridSpan w:val=\"" << cell.grid_span << "\"/>";
                if (cell.top.present || cell.bottom.present || cell.left.present || cell.right.present) {
                    doc << "<w:tcBorders>";
                    write_border_xml("w:top", cell.top);
                    write_border_xml("w:left", cell.left);
                    write_border_xml("w:bottom", cell.bottom);
                    write_border_xml("w:right", cell.right);
                    doc << "</w:tcBorders>";
                }
                if (cell.has_bg) {
                    doc << "<w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"" << color_to_hex(cell.bg_color) << "\"/>";
                }
                doc << "<w:tcMar>"
                    << "<w:top w:w=\"" << cell.pad_top_twips << "\" w:type=\"dxa\"/>"
                    << "<w:left w:w=\"" << cell.pad_left_twips << "\" w:type=\"dxa\"/>"
                    << "<w:bottom w:w=\"" << cell.pad_bottom_twips << "\" w:type=\"dxa\"/>"
                    << "<w:right w:w=\"" << cell.pad_right_twips << "\" w:type=\"dxa\"/>"
                    << "</w:tcMar>";
                if (cell.v_align == 1) doc << "<w:vAlign w:val=\"center\"/>";
                else if (cell.v_align == 2) doc << "<w:vAlign w:val=\"bottom\"/>";
                doc << "</w:tcPr>";
                if (cell.paragraphs.empty()) {
                    doc << "<w:p/>";
                } else {
                    for (const auto& cp : cell.paragraphs) {
                        write_docx_paragraph_xml(doc, cp, parts);
                    }
                }
                doc << "</w:tc>";
            }
            doc << "</w:tr>\n";
        }
        doc << "</w:tbl>\n";
    }
}

// A patch only touches the XML records the editor can represent. Keep the raw
// document for unsupported features such as fields, bookmarks and section breaks.
struct WordEdits {
    const std::string& xml;
    struct Change { size_t begin, end; std::string replacement; };
    std::vector<Change> changes;

    void replace(const XmlNode& node, std::string value) {
        changes.push_back({node.begin, node.end, std::move(value)});
    }

    void properties(const XmlNode& parent, const std::string& name,
                    const std::map<std::string, std::string>& values) {
        if (values.empty()) return;
        const XmlNode* pr = parent.child(name);
        std::string insert;
        for (const auto& [key, value] : values) {
            if (const auto old = pr ? pr->child(key) : nullptr) replace(*old, value);
            else insert += value;
        }
        if (insert.empty()) return;
        if (pr && pr->open_end != pr->end) {
            changes.push_back({pr->close_begin, pr->close_begin, insert});
        } else {
            std::string props = "<w:" + name + ">" + insert + "</w:" + name + ">";
            if (pr) replace(*pr, props);
            else changes.push_back({parent.open_end, parent.open_end, props});
        }
    }
    bool apply(std::string& out) {
        std::stable_sort(changes.begin(), changes.end(), [](const Change& a, const Change& b) {
            return a.begin != b.begin ? a.begin < b.begin : a.end < b.end;
        });
        size_t pos = 0;
        for (const auto& edit : changes) {
            if (edit.begin < pos || edit.end > xml.size()) return false;
            out.append(xml, pos, edit.begin - pos);
            out += edit.replacement;
            pos = edit.end;
        }
        out.append(xml, pos);
        return true;
    }

    bool update_run(const XmlNode& node, const TextRun& old, const TextRun& run) {
        if (old == run) return true;
        if (old.is_image && run.is_image && old.image.data == run.image.data) return true;
        if (old.is_image || old.is_page_break || run.is_image || run.is_page_break) return false;
        if (old.text != run.text) {
            bool first = true;
            for (const auto& ch : node.children) {
                if (ch.local_name == "t" || ch.local_name == "br" || ch.local_name == "cr" || ch.local_name == "tab") {
                    replace(ch, first ? word_text(run.text) : "");
                    first = false;
                }
            }
            if (first) return false;
        }
        std::map<std::string, std::string> props;
        auto value = [&](const std::string& key, const std::string& val) {
            props[key] = "<w:" + key + " w:val=\"" + val + "\"/>";
        };
        if (old.bold != run.bold) value("b", run.bold ? "1" : "0");
        if (old.italic != run.italic) value("i", run.italic ? "1" : "0");
        if (old.underline != run.underline) value("u", run.underline ? "single" : "none");
        if (old.strike != run.strike) value("strike", run.strike ? "1" : "0");
        if (old.font_family != run.font_family) {
            auto font = xml_escape(wide_to_utf8(run.font_family));
            props["rFonts"] = "<w:rFonts w:ascii=\"" + font + "\" w:hAnsi=\"" + font + "\" w:eastAsia=\"" + font + "\" w:cs=\"" + font + "\"/>";
        }
        if (old.font_size_pt != run.font_size_pt) {
            auto size = std::to_string(std::lround(run.font_size_pt * 2));
            value("sz", size);
            value("szCs", size);
        }
        if (old.has_color != run.has_color || (run.has_color && old.color != run.color))
            value("color", run.has_color ? color_to_hex(run.color) : "auto");
        if (old.has_bg != run.has_bg || (run.has_bg && old.bg_color != run.bg_color)) {
            props["highlight"] = "";
            props["shd"] = run.has_bg ? "<w:shd w:val=\"clear\" w:fill=\"" + color_to_hex(run.bg_color) + "\"/>" : "";
        }
        properties(node, "rPr", props);
        return true;
    }

    bool paragraph(const XmlNode& node, const Paragraph& old, const Paragraph& p, WordParts& parts) {
        if (old == p) return true;
        std::map<std::string, std::string> props;
        if (old.align != p.align) {
            std::string align = p.align == 1 ? "center" : p.align == 2 ? "right" : p.align == 3 ? "both" : "left";
            props["jc"] = "<w:jc w:val=\"" + align + "\"/>";
        }
        if (old.heading_level != p.heading_level || old.list_type != p.list_type) {
            std::string style = p.heading_level ? "Heading" + std::to_string(p.heading_level) : "Normal";
            props["pStyle"] = "<w:pStyle w:val=\"" + style + "\"/>";
            props["numPr"] = parts.list_props(p.list_type);
        }
        if (node.open_end == node.end) {
            if (p.runs.empty() && props.empty()) return true;
            std::ostringstream fresh;
            write_docx_paragraph_xml(fresh, p, parts);
            const auto raw = fresh.str();
            replace(node, xml.substr(node.begin, node.end - node.begin - 2) + ">" + raw.substr(5));
            return true;
        }
        properties(node, "pPr", props);
        if (old.runs == p.runs) return true;
        std::vector<const XmlNode*> runs;
        auto collect = [&](auto&& self, const XmlNode& container) -> void {
            for (const auto& child : container.children) {
                if (child.local_name == "r") {
                    if (child.child("t") || child.child("drawing") || child.child("br") || child.child("tab") || child.child("cr"))
                        runs.push_back(&child);
                } else if (child.local_name == "hyperlink" || child.local_name == "smartTag" ||
                           child.local_name == "sdt" || child.local_name == "sdtContent") self(self, child);
            }
        };
        collect(collect, node);
        if (runs.size() == old.runs.size() && old.runs.size() == p.runs.size()) {
            for (size_t i = 0; i < runs.size(); ++i)
                if (!update_run(*runs[i], old.runs[i], p.runs[i])) return false;
            return true;
        }

        // Splits/joins in the browser can be rebuilt only for plain paragraphs.
        // Rich or annotated structures require a precise mapping.
        for (const auto& child : node.children) {
            if (child.local_name == "pPr") continue;
            if (child.local_name != "r") return false;
            for (const auto& r : child.children) {
                if (r.local_name != "t" && r.local_name != "tab" && r.local_name != "br" && r.local_name != "rPr") return false;
                if (r.local_name == "rPr") {
                    for (const auto& prop : r.children) {
                        static const std::set<std::string> supported{"b", "i", "u", "strike", "sz", "szCs", "rFonts", "shd", "highlight", "color"};
                        if (!supported.count(prop.local_name)) return false;
                    }
                }
            }
            replace(child, "");
        }
        Paragraph text;
        text.runs = p.runs;
        std::ostringstream fresh;
        write_docx_paragraph_xml(fresh, text, parts);
        auto raw = fresh.str();
        changes.push_back({node.close_begin, node.close_begin, raw.substr(5, raw.rfind("</w:p>") - 5)});
        return true;
    }

    bool block(const XmlNode& node, const DocBlock& old, const DocBlock& edited, WordParts& parts) {
        if (old.kind != edited.kind) return false;
        if (old.kind == DocBlock::Kind::Paragraph) return paragraph(node, old.paragraph, edited.paragraph, parts);
        const auto& rows = edited.table.rows;
        if (rows.size() != old.table.rows.size()) return false;
        size_t i = 0;
        for (auto& tr : node.children) {
            if (tr.local_name != "tr") continue;
            if (i >= rows.size() || rows[i].cells.size() != old.table.rows[i].cells.size()) return false;
            size_t j = 0;
            for (auto& tc : tr.children) {
                if (tc.local_name != "tc") continue;
                if (j >= rows[i].cells.size()) return false;
                const auto& a = old.table.rows[i].cells[j].paragraphs;
                const auto& b = rows[i].cells[j].paragraphs;
                if (a.size() != b.size()) return false;
                size_t k = 0;
                for (auto& p : tc.children) {
                    if (p.local_name != "p") continue;
                    if (k >= a.size() || !paragraph(p, a[k], b[k], parts)) return false;
                    ++k;
                }
                ++j;
            }
            ++i;
        }
        return true;
    }
};

bool edit_existing_word(const DocumentModel& model, WordParts& parts, std::string& document, std::string* error) {
    const ZipReader& archive = model.docx_source->archive;
    parts.source = &archive;
    std::string xml;
    XmlNode root;
    DocumentModel original;
    if (!parse_docx_model(archive, xml, root, original, error)) return false;
    // New WordprocessingML elements use the w prefix. With a different
    // vocabulary, reject the edit instead of emitting unbound XML names.
    if (root.attr("xmlns:w") != "http://schemas.openxmlformats.org/wordprocessingml/2006/main") return false;
    auto collect_image_ids = [&](auto&& self, const XmlNode& node) -> void {
        if (node.local_name == "docPr") {
            unsigned id = static_cast<unsigned>(std::max(0, parse_int_safe(node.attr("id"))));
            parts.next_id = std::max(parts.next_id, id + 1);
        }
        for (const auto& child : node.children) self(self, child);
    };
    collect_image_ids(collect_image_ids, root);
    if (!archive.read_entry("[Content_Types].xml", parts.types, error)) return false;
    if (archive.has_entry("word/_rels/document.xml.rels") &&
        !archive.read_entry("word/_rels/document.xml.rels", parts.rels, error)) return false;
    if (archive.has_entry("word/numbering.xml")) {
        XmlNode numbers;
        if (!archive.read_entry("word/numbering.xml", parts.numbers, error) || !parse_xml_tree(parts.numbers, numbers)) return false;
        for (const auto& child : numbers.children) {
            if (child.local_name == "num" || child.local_name == "abstractNum") {
                int id = parse_int_safe(child.attr(child.local_name + "Id"));
                if (id > 2147483640) return false;
                int& next = child.local_name == "num" ? parts.next_number : parts.next_abstract;
                next = std::max(next, id + 1);
            }
        }
    }
    const auto& body = *root.child("body");
    if (body.open_end == body.end) return false;
    size_t last = body.child("sectPr") ? body.child("sectPr")->begin : body.close_begin;
    std::vector<const XmlNode*> nodes;
    for (auto& node : body.children) {
        if (node.local_name == "p" || node.local_name == "tbl") nodes.push_back(&node);
    }
    WordEdits edits{xml, {}};
    size_t previous = 0;
    auto remove_before = [&](size_t end) {
        while (previous < end) {
            const auto& node = *nodes[previous++];
            if (node.find_descendant("sectPr") || node.find_descendant("OLEObject") ||
                node.find_descendant("videoFile") || node.find_descendant("media")) return false;
            edits.replace(node, "");
        }
        return true;
    };
    std::ostringstream pending;
    for (const auto& block : model.blocks) {
        if (!block.source_block) {
            write_word_block(pending, block, parts);
            continue;
        }
        if (block.source_block <= previous || block.source_block > nodes.size() || !remove_before(block.source_block - 1)) return false;
        const auto& node = *nodes[previous];
        if (pending.tellp() > 0) {
            edits.changes.push_back({node.begin, node.begin, pending.str()});
            pending.str("");
        }
        if (!edits.block(node, original.blocks[previous], block, parts)) return false;
        ++previous;
    }
    if (!remove_before(nodes.size())) return false;
    if (pending.tellp() > 0) edits.changes.push_back({last, last, pending.str()});
    if (!edits.apply(document)) return false;
    for (const auto& name : archive.entry_names()) {
        if (name == "word/document.xml" || name == "[Content_Types].xml" ||
            name == "word/numbering.xml" || name == "word/_rels/document.xml.rels") continue;
        if (name.rfind("_xmlsignatures/", 0) == 0) return false;
        std::string bytes;
        if (!archive.read_entry(name, bytes, error)) return false;
        parts.zip.add_entry(name, bytes);
    }
    return true;
}

bool append_elements(std::string& original, const std::string& extra, bool before_nums = false) {
    if (extra.empty()) return true;
    XmlNode root;
    if (!parse_xml_tree(original, root)) return false;
    size_t offset = root.close_begin;
    if (root.open_end == root.end) {
        const auto end_name = original.find_first_of(" \t\r\n/>", root.begin + 1);
        const auto qname = original.substr(root.begin + 1, end_name - root.begin - 1);
        original.replace(root.end - 2, 2, ">" + extra + "</" + qname + ">");
    } else {
        if (before_nums && root.child("num")) offset = root.child("num")->begin;
        original.insert(offset, extra);
    }
    return true;
}

bool save_docx_model_utf8(const DocumentModel& model, const std::string& path_utf8, std::string* error) {
    static const char* kRootRels =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"word/document.xml\"/>"
        "</Relationships>";

    static const char* kStylesXml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<w:styles xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
        "<w:style w:type=\"paragraph\" w:default=\"1\" w:styleId=\"Normal\"><w:name w:val=\"Normal\"/></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Heading1\"><w:name w:val=\"heading 1\"/><w:basedOn w:val=\"Normal\"/>"
        "<w:rPr><w:b/><w:sz w:val=\"34\"/><w:szCs w:val=\"34\"/></w:rPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Heading2\"><w:name w:val=\"heading 2\"/><w:basedOn w:val=\"Normal\"/>"
        "<w:rPr><w:b/><w:sz w:val=\"26\"/><w:szCs w:val=\"26\"/></w:rPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Heading3\"><w:name w:val=\"heading 3\"/><w:basedOn w:val=\"Normal\"/>"
        "<w:rPr><w:b/><w:sz w:val=\"24\"/><w:szCs w:val=\"24\"/></w:rPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"ListBullet\"><w:name w:val=\"List Bullet\"/><w:basedOn w:val=\"Normal\"/></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"ListNumber\"><w:name w:val=\"List Number\"/><w:basedOn w:val=\"Normal\"/></w:style>"
        "</w:styles>";

    WordParts parts;
    std::string document;
    if (model.docx_source) {
        if (!edit_existing_word(model, parts, document, error)) {
            if (error) *error = "无法安全保留此 DOCX 的复杂结构。请保留原件，另存为其他格式。";
            return false;
        }
    } else {
        std::ostringstream doc;
        doc << "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n";
        doc << "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
            << "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" "
            << "xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\">\n";
        doc << "<w:body>\n";

        for (const auto& block : model.blocks) write_word_block(doc, block, parts);

        doc << "<w:sectPr><w:pgSz w:w=\"11906\" w:h=\"16838\"/>"
               "<w:pgMar w:top=\"1440\" w:right=\"1440\" w:bottom=\"1440\" w:left=\"1440\"/></w:sectPr>\n";
        doc << "</w:body></w:document>";

        std::ostringstream ct;
        ct << "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
           << "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
           << "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
           << "<Default Extension=\"xml\" ContentType=\"application/xml\"/>";
        ct << "<Override PartName=\"/word/document.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
           << "<Override PartName=\"/word/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml\"/>"
           << "</Types>";

        std::ostringstream rels;
        rels << "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
             << "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
             << "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" Target=\"styles.xml\"/>";
        rels << "</Relationships>";
        parts.rels = rels.str();
        parts.types = ct.str();
        parts.zip.add_entry("_rels/.rels", kRootRels);
        parts.zip.add_entry("word/styles.xml", kStylesXml);
        document = doc.str();
    }
    if (parts.rels.empty() && !parts.extra_rels.empty()) {
        parts.rels = "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"></Relationships>";
    }
    if (!append_elements(parts.numbers, parts.extra_abstract, true) ||
        !append_elements(parts.numbers, parts.extra_numbers) ||
        !append_elements(parts.rels, parts.extra_rels) ||
        !append_elements(parts.types, parts.extra_types)) {
        if (error) *error = "无法合并 DOCX 的关系或编号定义";
        return false;
    }
    if (!parts.numbers.empty()) parts.zip.add_entry("word/numbering.xml", parts.numbers);
    if (!parts.rels.empty()) parts.zip.add_entry("word/_rels/document.xml.rels", parts.rels);
    parts.zip.add_entry("[Content_Types].xml", parts.types);
    parts.zip.add_entry("word/document.xml", document);
    return parts.zip.write_file_utf8(path_utf8, error);
}

// ---------------------------------------------------------------------------
// HTML Parser & Serializer (with Table & Base64 Image Support)
// ---------------------------------------------------------------------------
void parse_css_style(const std::string& style, TextRun& run, int* align_out, TableCell* cell = nullptr) {
    size_t pos = 0;
    while (pos < style.size()) {
        size_t semi = style.find(';', pos);
        std::string decl = (semi == std::string::npos) ? style.substr(pos) : style.substr(pos, semi - pos);
        pos = (semi == std::string::npos) ? style.size() : semi + 1;

        size_t colon = decl.find(':');
        if (colon == std::string::npos) continue;
        std::string key = to_lower_ascii(trim_ascii(decl.substr(0, colon)));
        std::string val = trim_ascii(decl.substr(colon + 1));
        std::string val_low = to_lower_ascii(val);

        if (cell && key == "width" && (val_low.ends_with("pt") || val_low.ends_with("px"))) {
            try {
                double value = std::stod(val_low) * (val_low.ends_with("pt") ? 20 : 15);
                if (value > 0 && value < 1000000) cell->width_twips = static_cast<int>(std::lround(value));
            } catch (...) {}
        } else if (cell && key == "vertical-align") {
            cell->v_align = val_low == "middle" ? 1 : val_low == "bottom" ? 2 : 0;
        } else if (key == "font-family") {
            size_t comma = val.find(',');
            std::string first = trim_ascii(comma == std::string::npos ? val : val.substr(0, comma));
            if (first.size() >= 2 && ((first.front() == '\'' && first.back() == '\'') ||
                                      (first.front() == '"' && first.back() == '"'))) {
                first = first.substr(1, first.size() - 2);
            }
            if (!first.empty()) run.font_family = utf8_to_wide(first);
        } else if (key == "font-size") {
            try {
                float num = std::stof(val_low);
                if (val_low.find("px") != std::string::npos) num *= 0.75f;
                if (num > 0.0f) run.font_size_pt = num;
            } catch (...) {}
        } else if (key == "font-weight") {
            run.bold = (val_low.find("bold") != std::string::npos || val_low == "700" || val_low == "800");
        } else if (key == "font-style") {
            run.italic = (val_low.find("italic") != std::string::npos);
        } else if (key == "text-decoration" || key == "text-decoration-line") {
            if (val_low.find("underline") != std::string::npos) run.underline = true;
            if (val_low.find("line-through") != std::string::npos) run.strike = true;
        } else if (key == "color") {
            Color c{};
            if (parse_color_css_or_hex(val, c)) { run.has_color = true; run.color = c; }
        } else if (key == "background-color") {
            Color c{};
            if (parse_color_css_or_hex(val, c)) { run.has_bg = true; run.bg_color = c; }
        } else if (key == "text-align" && align_out != nullptr) {
            if (val_low == "center") *align_out = 1;
            else if (val_low == "right") *align_out = 2;
            else if (val_low == "justify") *align_out = 3;
            else *align_out = 0;
        }
    }
}

void emit_html_paragraph(std::ostringstream& oss, const Paragraph& p, bool compact_in_table, size_t source = 0) {
    std::string tag = "p";
    if (p.heading_level == 1) tag = "h1";
    else if (p.heading_level == 2) tag = "h2";
    else if (p.heading_level == 3) tag = "h3";

    if (p.list_type && !compact_in_table) tag = "li";
    const char* align = "left";
    if (p.align == 1) align = "center";
    else if (p.align == 2) align = "right";
    else if (p.align == 3) align = "justify";

    int mt = compact_in_table ? 2 : std::max(4, p.space_before_twips / 20);
    int mb = compact_in_table ? 2 : std::max(4, p.space_after_twips / 20);
    oss << "<" << tag;
    if (source) oss << " data-oaiof-block=\"" << source << "\"";
    if (tag == "li" && p.heading_level) oss << " data-oaiof-heading=\"" << p.heading_level << "\"";
    oss << " data-oaiof-spacing=\"" << p.space_before_twips << " " << p.space_after_twips << " "
        << p.line_spacing_twips << " " << p.line_rule_auto << " " << p.indent_left_twips << " "
        << p.indent_right_twips << " " << p.first_line_twips << " " << p.page_break_before << "\"";
    if (p.list_type && compact_in_table) oss << " data-oaiof-list=\"" << p.list_type << "\"";
    oss << " style=\"text-align:" << align << ";margin:" << mt << "pt " << p.indent_right_twips / 20.0
        << "pt " << mb << "pt " << p.indent_left_twips / 20.0 << "pt;white-space:pre-wrap;";
    if (p.first_line_twips) oss << "text-indent:" << p.first_line_twips / 20.0 << "pt;";
    if (p.line_spacing_twips) {
        if (p.line_rule_auto) oss << "line-height:" << p.line_spacing_twips / 240.0 << ";";
        else oss << "line-height:" << p.line_spacing_twips / 20.0 << "pt;";
    }
    if (p.page_break_before) oss << "break-before:page;";
    oss << "\">";
    if (p.runs.empty()) {
        oss << "<br/>";
    } else {
        for (const auto& r : p.runs) {
            if (r.is_page_break) {
                oss << "<br data-oaiof-page-break=\"1\" style=\"break-after:page;\"/>";
                continue;
            }
            if (r.is_image && !r.image.data.empty()) {
                const char* mime = (r.image.format == "jpeg" || r.image.format == "jpg") ? "image/jpeg" : "image/png";
                oss << "<img src=\"data:" << mime << ";base64," << base64_encode(r.image.data)
                    << "\" style=\"max-width:100%;height:auto;\"";
                if (r.image.width_twips > 0) {
                    oss << " data-w-twips=\"" << r.image.width_twips << "\"";
                }
                if (r.image.height_twips > 0) {
                    oss << " data-h-twips=\"" << r.image.height_twips << "\"";
                }
                oss << " alt=\"" << xml_escape(wide_to_utf8(r.image.alt_text)) << "\"/>";
                continue;
            }
            if (r.text.empty()) continue;
            oss << "<span style=\"";
            oss << "font-family:'" << xml_escape(wide_to_utf8(r.font_family)) << "','"
                << xml_escape(wide_to_utf8(resolve_display_font(r.font_family))) << "';";
            oss << "font-size:" << (r.font_size_pt > 0 ? r.font_size_pt : 12.0f) << "pt;";
            if (r.bold) oss << "font-weight:bold;";
            else if (p.heading_level) oss << "font-weight:normal;";
            if (r.italic) oss << "font-style:italic;";
            if (r.underline || r.strike) {
                oss << "text-decoration:";
                if (r.underline) oss << "underline";
                if (r.underline && r.strike) oss << " ";
                if (r.strike) oss << "line-through";
                oss << ";";
            }
            if (r.has_color) oss << "color:#" << color_to_hex(r.color) << ";";
            if (r.has_bg) oss << "background-color:#" << color_to_hex(r.bg_color) << ";";
            oss << "\">" << xml_escape(wide_to_utf8(r.text)) << "</span>";
        }
    }
    oss << "</" << tag << ">\n";
}

// ---------------------------------------------------------------------------
// Markdown Reader & Writer (with GFM Table support)
// ---------------------------------------------------------------------------
void parse_markdown_inline(const std::wstring& line, const TextRun& base, std::vector<TextRun>& runs) {
    size_t i = 0;
    std::wstring buf;
    auto flush_plain = [&]() {
        if (!buf.empty()) {
            TextRun r = base;
            r.text = buf;
            runs.push_back(std::move(r));
            buf.clear();
        }
    };

    while (i < line.size()) {
        if (i + 1 < line.size() && line[i] == L'*' && line[i + 1] == L'*') {
            size_t end = line.find(L"**", i + 2);
            if (end != std::wstring::npos && end > i + 2) {
                flush_plain();
                TextRun r = base;
                r.bold = true;
                r.text = line.substr(i + 2, end - (i + 2));
                runs.push_back(std::move(r));
                i = end + 2;
                continue;
            }
        }
        if (i + 1 < line.size() && line[i] == L'~' && line[i + 1] == L'~') {
            size_t end = line.find(L"~~", i + 2);
            if (end != std::wstring::npos && end > i + 2) {
                flush_plain();
                TextRun r = base;
                r.strike = true;
                r.text = line.substr(i + 2, end - (i + 2));
                runs.push_back(std::move(r));
                i = end + 2;
                continue;
            }
        }
        if (line[i] == L'*') {
            size_t end = line.find(L'*', i + 1);
            if (end != std::wstring::npos && end > i + 1) {
                flush_plain();
                TextRun r = base;
                r.italic = true;
                r.text = line.substr(i + 1, end - (i + 1));
                runs.push_back(std::move(r));
                i = end + 1;
                continue;
            }
        }
        buf.push_back(line[i]);
        ++i;
    }
    flush_plain();
}

std::vector<std::wstring> split_md_table_row(const std::wstring& line) {
    std::vector<std::wstring> cells;
    std::wstring s = trim_wide(line);
    if (!s.empty() && s.front() == L'|') s.erase(s.begin());
    if (!s.empty() && s.back() == L'|') s.pop_back();
    size_t start = 0;
    while (start <= s.size()) {
        size_t pipe = s.find(L'|', start);
        std::wstring part = (pipe == std::wstring::npos) ? s.substr(start) : s.substr(start, pipe - start);
        cells.push_back(trim_wide(part));
        if (pipe == std::wstring::npos) break;
        start = pipe + 1;
    }
    return cells;
}

bool is_md_separator_row(const std::vector<std::wstring>& cells) {
    if (cells.empty()) return false;
    for (const auto& c : cells) {
        if (c.empty()) return false;
        for (wchar_t ch : c) {
            if (ch != L'-' && ch != L':' && ch != L' ') return false;
        }
    }
    return true;
}

bool load_markdown_model_utf8(const std::string& path_utf8, DocumentModel& out, std::string* error) {
    std::string bytes;
    if (!read_file_bytes_utf8(path_utf8, bytes, error)) return false;
    return parse_markdown_string_to_model(bytes, out, error);
}

} // namespace

bool parse_markdown_string_to_model(const std::string& bytes, DocumentModel& out, std::string*) {
    std::wstring w = utf8_to_wide(bytes);
    out = {};

    std::vector<std::wstring> lines;
    size_t start = 0;
    while (start <= w.size()) {
        size_t end = w.find(L'\n', start);
        std::wstring line = (end == std::wstring::npos) ? w.substr(start) : w.substr(start, end - start);
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        lines.push_back(std::move(line));
        if (end == std::wstring::npos) break;
        start = end + 1;
    }

    for (size_t li = 0; li < lines.size(); ++li) {
        const std::wstring& line = lines[li];
        std::wstring trimmed = trim_wide(line);

        if (!trimmed.empty() && trimmed.front() == L'|' && li + 1 < lines.size()) {
            auto hdr = split_md_table_row(trimmed);
            auto sep = split_md_table_row(lines[li + 1]);
            if (!hdr.empty() && is_md_separator_row(sep)) {
                Table tbl;
                auto make_row = [&](const std::vector<std::wstring>& cells_txt, bool is_hdr) {
                    TableRow row;
                    row.is_header = is_hdr;
                    for (const auto& txt : cells_txt) {
                        TableCell cell;
                        cell.top.present = cell.bottom.present = cell.left.present = cell.right.present = true;
                        if (is_hdr) {
                            cell.has_bg = true;
                            cell.bg_color = make_color(0xEE, 0xF4, 0xF8);
                        }
                        Paragraph cp;
                        TextRun base;
                        base.bold = is_hdr;
                        if (!txt.empty()) parse_markdown_inline(txt, base, cp.runs);
                        cell.paragraphs.push_back(std::move(cp));
                        row.cells.push_back(std::move(cell));
                    }
                    return row;
                };
                tbl.rows.push_back(make_row(hdr, true));
                li += 2;
                while (li < lines.size()) {
                    std::wstring rt = trim_wide(lines[li]);
                    if (rt.empty() || rt.front() != L'|') { --li; break; }
                    tbl.rows.push_back(make_row(split_md_table_row(rt), false));
                    ++li;
                }
                out.blocks.push_back(DocBlock::make_table(std::move(tbl)));
                continue;
            }
        }

        Paragraph p;
        TextRun base;
        std::wstring content = line;

        if (line.rfind(L"### ", 0) == 0) {
            p.heading_level = 3; base.font_size_pt = 13.5f; base.bold = true; content = line.substr(4);
        } else if (line.rfind(L"## ", 0) == 0) {
            p.heading_level = 2; base.font_size_pt = 16.0f; base.bold = true; content = line.substr(3);
        } else if (line.rfind(L"# ", 0) == 0) {
            p.heading_level = 1; base.font_size_pt = 22.0f; base.bold = true; content = line.substr(2);
        } else if (line.rfind(L"- ", 0) == 0 || line.rfind(L"* ", 0) == 0) {
            p.list_type = 1; content = line.substr(2);
        } else {
            size_t dot = line.find(L". ");
            if (dot != std::wstring::npos && dot > 0 && dot <= 3) {
                bool all_digits = true;
                for (size_t k = 0; k < dot; ++k) {
                    if (!std::iswdigit(line[k])) { all_digits = false; break; }
                }
                if (all_digits) { p.list_type = 2; content = line.substr(dot + 2); }
            }
        }

        if (!content.empty()) parse_markdown_inline(content, base, p.runs);
        out.blocks.push_back(DocBlock::make_paragraph(std::move(p)));
    }

    if (out.blocks.empty()) out.blocks.push_back(DocBlock::make_paragraph());
    return true;
}

namespace {

bool save_markdown_model_utf8(const DocumentModel& model, const std::string& path_utf8, std::string* error) {
    std::ostringstream oss;
    int num_idx = 0;
    for (size_t bi = 0; bi < model.blocks.size(); ++bi) {
        const auto& blk = model.blocks[bi];
        if (blk.kind == DocBlock::Kind::Paragraph) {
            const auto& p = blk.paragraph;
            if (p.heading_level == 1) { oss << "# "; num_idx = 0; }
            else if (p.heading_level == 2) { oss << "## "; num_idx = 0; }
            else if (p.heading_level == 3) { oss << "### "; num_idx = 0; }
            else if (p.list_type == 1) { oss << "- "; num_idx = 0; }
            else if (p.list_type == 2) { oss << (++num_idx) << ". "; }
            else { num_idx = 0; }

            for (const auto& r : p.runs) {
                if (r.is_page_break) { oss << "\n---\n"; continue; }
                if (r.is_image) { oss << "![image]()"; continue; }
                std::string txt = wide_to_utf8(r.text);
                if (txt.empty()) continue;
                bool is_heading = (p.heading_level > 0);
                if (!is_heading && r.bold) oss << "**";
                if (r.italic) oss << "*";
                if (r.strike) oss << "~~";
                oss << txt;
                if (r.strike) oss << "~~";
                if (r.italic) oss << "*";
                if (!is_heading && r.bold) oss << "**";
            }
        } else {
            num_idx = 0;
            const auto& tbl = blk.table;
            for (size_t ri = 0; ri < tbl.rows.size(); ++ri) {
                const auto& row = tbl.rows[ri];
                oss << "|";
                for (const auto& cell : row.cells) {
                    std::wstring cell_txt;
                    for (size_t pi = 0; pi < cell.paragraphs.size(); ++pi) {
                        if (pi > 0) cell_txt += L" ";
                        for (const auto& r : cell.paragraphs[pi].runs) {
                            if (!r.is_image && !r.is_page_break) cell_txt += r.text;
                        }
                    }
                    oss << " " << wide_to_utf8(cell_txt) << " |";
                }
                oss << "\n";
                if (ri == 0) {
                    oss << "|";
                    for (size_t ci = 0; ci < row.cells.size(); ++ci) oss << " --- |";
                    oss << "\n";
                }
            }
        }
        if (bi + 1 < model.blocks.size()) oss << "\n";
    }
    return write_file_bytes_utf8(path_utf8, oss.str(), error);
}

// ---------------------------------------------------------------------------
// TXT & Portable RTF Readers/Writers
// ---------------------------------------------------------------------------
bool load_txt_model_utf8(const std::string& path_utf8, DocumentModel& out, std::string* error) {
    std::string bytes;
    if (!read_file_bytes_utf8(path_utf8, bytes, error)) return false;
    std::wstring w = utf8_to_wide(bytes);
    out.blocks.clear();
    size_t start = 0;
    while (start <= w.size()) {
        size_t end = w.find(L'\n', start);
        std::wstring line = (end == std::wstring::npos) ? w.substr(start) : w.substr(start, end - start);
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        Paragraph p;
        if (!line.empty()) {
            TextRun r;
            r.text = std::move(line);
            p.runs.push_back(std::move(r));
        }
        out.blocks.push_back(DocBlock::make_paragraph(std::move(p)));
        if (end == std::wstring::npos) break;
        start = end + 1;
    }
    if (out.blocks.empty()) out.blocks.push_back(DocBlock::make_paragraph());
    return true;
}

bool save_txt_model_utf8(const DocumentModel& model, const std::string& path_utf8, std::string* error) {
    return write_file_bytes_utf8(path_utf8, wide_to_utf8(model.plain_text()), error);
}

// Portable pure C++ RTF parser (works on Windows, Linux, Android, iOS without Msftedit.dll)
bool parse_rtf_portable(const std::string& rtf, DocumentModel& out) {
    out.blocks.clear();
    struct RtfState {
        std::string destination;
        TextRun style;
        int align = 0;
        int uc_skip = 1;
        bool skip_group = false;
    };
    std::vector<RtfState> stack;
    stack.push_back(RtfState{});

    Paragraph cur_p;
    TextRun cur_r;
    auto flush_run = [&]() {
        if (!cur_r.text.empty()) {
            cur_p.runs.push_back(cur_r);
            cur_r.text.clear();
        }
    };
    auto sync_run_style = [&]() {
        flush_run();
        cur_r = stack.back().style;
    };

    std::map<int, std::wstring> fonts;
    std::vector<Color> colors;
    std::wstring font_name;
    int font_index = -1;
    Color color{};
    size_t picture_depth = 0;
    int upper_hex = -1;
    TextRun picture;
    bool in_row = false;
    TableRow row;
    TableCell props;
    int previous_right = 0;
    size_t cell_index = 0;
    int table_align = 0;
    BorderSpec* border = nullptr;
    auto finish_para = [&](bool allow_empty) {
        flush_run();
        cur_p.align = stack.back().align;
        if (in_row) {
            if (cell_index >= row.cells.size()) row.cells.resize(cell_index + 1);
            auto& paragraphs = row.cells[cell_index].paragraphs;
            if (allow_empty || !cur_p.runs.empty() || paragraphs.empty()) paragraphs.push_back(std::move(cur_p));
        } else if (allow_empty || !cur_p.runs.empty()) {
            out.blocks.push_back(DocBlock::make_paragraph(std::move(cur_p)));
        }
        cur_p = {};
    };
    auto finish_row = [&]() {
        if (!in_row) return;
        if (!cur_r.text.empty() || !cur_p.runs.empty()) finish_para(false);
        if (!row.cells.empty()) {
            if (out.blocks.empty() || out.blocks.back().kind != DocBlock::Kind::Table)
                out.blocks.push_back(DocBlock::make_table(Table{}));
            auto& table = out.blocks.back().table;
            table.align = table_align;
            if (table.rows.empty()) {
                for (const auto& cell : row.cells) table.col_widths_twips.push_back(cell.width_twips);
            }
            table.rows.push_back(std::move(row));
        }
        row = {};
        props = {};
        cell_index = 0;
        previous_right = 0;
        table_align = 0;
        in_row = false;
        border = nullptr;
    };
    auto push_u16 = [&](std::wstring& s, uint16_t u) {
        if constexpr (sizeof(wchar_t) > 2) {
            if (!s.empty() && u >= 0xdc00 && u <= 0xdfff && s.back() >= 0xd800 && s.back() <= 0xdbff) {
                s.back() = static_cast<wchar_t>(0x10000 + (s.back() - 0xd800) * 1024 + u - 0xdc00);
                return;
            }
        }
        s.push_back(static_cast<wchar_t>(u));
    };

    const size_t n = rtf.size();
    size_t i = 0;
    int skip_chars = 0;

    while (i < n) {
        char c = rtf[i];
        if (c == '{') {
            flush_run();
            RtfState next = stack.back();
            stack.push_back(next);
            if (i + 2 < n && rtf[i + 1] == '\\' && rtf[i + 2] == '*') {
                stack.back().skip_group = true;
            }
            ++i;
            continue;
        }
        if (c == '}') {
            flush_run();
            if (picture_depth == stack.size()) {
                if (!picture.image.format.empty() && !picture.image.data.empty())
                    cur_p.runs.push_back(std::move(picture));
                picture_depth = 0;
            }
            if (stack.size() <= 1) return false;
            stack.pop_back();
            cur_r = stack.back().style;
            ++i;
            continue;
        }
        if (c == '\r' || c == '\n') {
            ++i;
            continue;
        }
        if (c == '\\') {
            ++i;
            if (i >= n) break;
            char nc = rtf[i];
            if (nc == '\\' || nc == '{' || nc == '}') {
                if (!stack.back().skip_group) {
                    if (skip_chars > 0) --skip_chars;
                    else cur_r.text.push_back(static_cast<wchar_t>(nc));
                }
                ++i;
                continue;
            }
            if (nc == '\'') {
                if (i + 2 < n) {
                    unsigned byte_val = 0;
                    try { byte_val = std::stoul(rtf.substr(i + 1, 2), nullptr, 16); } catch (...) {}
                    if (!stack.back().skip_group && byte_val >= 0x20 && byte_val < 0x80) {
                        cur_r.text.push_back(static_cast<wchar_t>(byte_val));
                    }
                    i += 3;
                } else {
                    ++i;
                }
                continue;
            }
            if (!std::isalpha(static_cast<unsigned char>(nc))) {
                ++i;
                continue;
            }
            size_t cmd_start = i;
            while (i < n && std::isalpha(static_cast<unsigned char>(rtf[i]))) ++i;
            std::string cmd = rtf.substr(cmd_start, i - cmd_start);

            bool has_param = false;
            int param = 0;
            if (i < n && (rtf[i] == '-' || std::isdigit(static_cast<unsigned char>(rtf[i])))) {
                has_param = true;
                size_t p_start = i;
                if (rtf[i] == '-') ++i;
                while (i < n && std::isdigit(static_cast<unsigned char>(rtf[i]))) ++i;
                try { param = std::stoi(rtf.substr(p_start, i - p_start)); } catch (...) {}
            }
            if (i < n && rtf[i] == ' ') ++i;

            auto& state = stack.back();
            if (cmd == "bin" && param > 0) {
                if (static_cast<size_t>(param) > n - i) return false;
                if (picture_depth && !state.skip_group)
                    picture.image.data.insert(picture.image.data.end(), rtf.begin() + i, rtf.begin() + i + param);
                i += param;
                continue;
            }
            if (state.skip_group) {
                if (cmd == "pnlvlblt") cur_p.list_type = 1;
                if (cmd == "pndec") cur_p.list_type = 2;
                continue;
            }
            if (cmd == "fonttbl") state.destination = "fonts";
            if (cmd == "colortbl") state.destination = "colors";
            if (cmd == "pict" && !picture_depth) {
                picture_depth = stack.size();
                picture = {};
                picture.is_image = true;
                picture.image.format.clear();
                upper_hex = -1;
            }
            if (picture_depth) {
                if (cmd == "pngblip") picture.image.format = "png";
                if (cmd == "jpegblip") picture.image.format = "jpeg";
                if (cmd == "picwgoal") picture.image.width_twips = param;
                if (cmd == "pichgoal") picture.image.height_twips = param;
                continue;
            }
            if (state.destination == "colors") {
                if (cmd == "red") color.r = static_cast<uint8_t>(param);
                if (cmd == "green") color.g = static_cast<uint8_t>(param);
                if (cmd == "blue") color.b = static_cast<uint8_t>(param);
                continue;
            }
            if (state.destination == "fonts") {
                if (cmd == "f") { font_index = param; font_name.clear(); }
                if (cmd == "u") { push_u16(font_name, static_cast<uint16_t>(param)); skip_chars = state.uc_skip; }
                continue;
            }
            if (cmd == "stylesheet" || cmd == "info" || cmd == "object" || cmd == "header" || cmd == "footer" ||
                cmd == "listtext" || cmd == "pntext") {
                state.skip_group = true;
                continue;
            }
            auto valid_color = [&]() { return param > 0 && static_cast<size_t>(param) < colors.size(); };
            if (cmd == "trowd") {
                finish_row();
                finish_para(false);
                in_row = true;
            } else if (cmd == "cell") {
                finish_para(false);
                ++cell_index;
            } else if (cmd == "row") {
                finish_row();
            } else if (cmd == "cellx") {
                props.width_twips = param - previous_right;
                previous_right = param;
                row.cells.push_back(std::move(props));
                props = {};
                border = nullptr;
            } else if (cmd == "trqc") table_align = 1;
            else if (cmd == "trqr") table_align = 2;
            else if (cmd == "trhdr") row.is_header = true;
            else if (cmd == "clvertalc") props.v_align = 1;
            else if (cmd == "clvertalb") props.v_align = 2;
            else if (cmd == "clbrdrt") border = &props.top;
            else if (cmd == "clbrdrl") border = &props.left;
            else if (cmd == "clbrdrr") border = &props.right;
            else if (cmd == "clbrdrb") border = &props.bottom;
            else if (cmd == "brdrs" && border) border->present = true;
            else if (cmd == "brdrw" && border) border->size_eighth_pt = static_cast<int>(std::lround(param / 2.5));
            else if (cmd == "brdrcf" && border && valid_color()) border->color = colors[param];
            else if (cmd == "clpadt") props.pad_top_twips = param;
            else if (cmd == "clpadb") props.pad_bottom_twips = param;
            else if (cmd == "clpadl") props.pad_left_twips = param;
            else if (cmd == "clpadr") props.pad_right_twips = param;
            else if (cmd == "sb") cur_p.space_before_twips = param;
            else if (cmd == "sa") cur_p.space_after_twips = param;
            else if (cmd == "li") cur_p.indent_left_twips = param;
            else if (cmd == "ri") cur_p.indent_right_twips = param;
            else if (cmd == "fi") cur_p.first_line_twips = param;
            else if (cmd == "sl") cur_p.line_spacing_twips = static_cast<int>(std::min<long long>(std::abs(static_cast<long long>(param)), 1000000));
            else if (cmd == "slmult") cur_p.line_rule_auto = param != 0;
            else if (cmd == "clcbpat" && valid_color()) {
                props.has_bg = true;
                props.bg_color = colors[param];
            } else if (cmd == "page") {
                flush_run();
                TextRun run;
                run.is_page_break = true;
                cur_p.runs.push_back(std::move(run));
            } else if (cmd == "plain") {
                state.style = {};
                sync_run_style();
            } else if (cmd == "f" && fonts.count(param)) {
                state.style.font_family = fonts[param];
                sync_run_style();
            } else if (cmd == "cf") {
                state.style.has_color = valid_color();
                if (state.style.has_color) state.style.color = colors[param];
                sync_run_style();
            } else if (cmd == "highlight") {
                state.style.has_bg = valid_color();
                if (state.style.has_bg) state.style.bg_color = colors[param];
                sync_run_style();
            } else if (cmd == "uc" && has_param) {
                state.uc_skip = std::max(0, param);
            } else if (cmd == "u" && has_param) {
                push_u16(cur_r.text, static_cast<uint16_t>(param));
                skip_chars = state.uc_skip;
            } else if (cmd == "par") {
                finish_para(true);
            } else if (cmd == "line") {
                cur_r.text.push_back(L'\n');
            } else if (cmd == "tab") {
                cur_r.text.push_back(L'\t');
            } else if (cmd == "pard") {
                stack.back().align = 0;
            } else if (cmd == "ql") {
                stack.back().align = 0;
            } else if (cmd == "qc") {
                stack.back().align = 1;
            } else if (cmd == "qr") {
                stack.back().align = 2;
            } else if (cmd == "qj") {
                stack.back().align = 3;
            } else if (cmd == "b") {
                stack.back().style.bold = (!has_param || param != 0);
                sync_run_style();
            } else if (cmd == "i") {
                stack.back().style.italic = (!has_param || param != 0);
                sync_run_style();
            } else if (cmd == "ul") {
                stack.back().style.underline = (!has_param || param != 0);
                sync_run_style();
            } else if (cmd == "ulnone") {
                stack.back().style.underline = false;
                sync_run_style();
            } else if (cmd == "strike") {
                stack.back().style.strike = (!has_param || param != 0);
                sync_run_style();
            } else if (cmd == "fs" && has_param && param > 0) {
                stack.back().style.font_size_pt = static_cast<float>(param) / 2.0f;
                sync_run_style();
            }
            continue;
        }

        if (!stack.back().skip_group) {
            if (picture_depth) {
                if (std::isxdigit(static_cast<unsigned char>(c))) {
                    int nibble = c >= '0' && c <= '9' ? c - '0' : (c | 32) - 'a' + 10;
                    if (upper_hex < 0) upper_hex = nibble;
                    else {
                        picture.image.data.push_back(static_cast<uint8_t>(16 * upper_hex + nibble));
                        upper_hex = -1;
                    }
                }
            } else if (skip_chars > 0) {
                --skip_chars;
            } else if (stack.back().destination == "colors") {
                if (c == ';') { colors.push_back(color); color = {}; }
            } else if (stack.back().destination == "fonts") {
                if (c == ';') { fonts[font_index] = trim_wide(font_name); font_name.clear(); }
                else font_name.push_back(static_cast<unsigned char>(c));
            } else {
                cur_r.text.push_back(static_cast<wchar_t>(static_cast<unsigned char>(c)));
            }
        }
        ++i;
    }

    if (stack.size() != 1 || picture_depth) return false;
    finish_row();
    finish_para(out.blocks.empty());
    return true;
}

bool load_rtf_model_utf8(const std::string& path_utf8, DocumentModel& out, std::string* error) {
    std::string bytes;
    if (!read_file_bytes_utf8(path_utf8, bytes, error)) return false;
    if (parse_rtf_portable(bytes, out)) return true;
    if (error) *error = "RTF 文档结构不完整";
    return false;
}

bool save_rtf_model_utf8(const DocumentModel& model, const std::string& path_utf8, std::string* error) {
    return write_file_bytes_utf8(path_utf8, model_to_rtf(model), error);
}

} // namespace

bool attach_docx_source(const std::string& path, DocumentModel& edited, std::string* error) {
    if (lowercase_ext_utf8(path) != ".docx") return true;
    DocumentModel original;
    if (!load_docx_model_utf8(path, original, error)) return false;
    auto has_mapping = std::any_of(edited.blocks.begin(), edited.blocks.end(), [](const DocBlock& b) { return b.source_block != 0; });
    if (!has_mapping) {
        if (edited.blocks.size() != original.blocks.size()) {
            if (error) *error = "无法识别原文档的段落。请保留原件并导出副本。";
            return false;
        }
        for (size_t i = 0; i < edited.blocks.size(); ++i) edited.blocks[i].source_block = original.blocks[i].source_block;
    }
    edited.docx_source = std::move(original.docx_source);
    return true;
}

void set_platform_pdf_hook(PdfRenderHook hook) {
    g_pdf_hook = hook;
}

std::string media_to_html(const EmbeddedMedia& media, const EmbeddedMedia* poster,
                          int width_twips, int height_twips) {
    if (!poster) poster=media.poster.get();
    auto image = [](const EmbeddedMedia& m) {
        return !m.data.empty() && (m.mime=="image/png" || m.mime=="image/jpeg" ||
                                   m.mime=="image/gif" || m.mime=="image/webp");
    };
    auto uri = [](const EmbeddedMedia& m) { return "data:" + m.mime + ";base64," + base64_encode(m.data); };
    const bool video = !media.data.empty() && (media.mime=="video/mp4" || media.mime=="video/webm");
    const auto name = xml_escape(media.name);
    std::ostringstream out;
    out << "<figure data-oaiof-media=\"" << (video ? "video" : image(media) ? "image" : "attachment")
        << "\" contenteditable=\"false\"";
    if (!video && !image(media)) out << " data-oaiof-name=\"" << name << "\"";
    out << ">";
    if (image(media) || video) {
        if (video) {
            out << "<video controls playsinline preload=\"metadata\" title=\"" << name << "\"";
            if (poster && image(*poster)) out << " poster=\"" << uri(*poster) << "\"";
        } else out << "<img alt=\"" << name << "\"";
        if (width_twips>0) out << " data-w-twips=\"" << width_twips << "\"";
        if (height_twips>0) out << " data-h-twips=\"" << height_twips << "\"";
        out << " style=\"max-width:100%;height:auto\" src=\"" << uri(media)
            << (video ? "\"></video>" : "\"/>");
    } else if (poster && image(*poster)) {
        out << "<img alt=\"" << name << "\" src=\"" << uri(*poster) << "\"/>";
    }
    out << "<figcaption data-oaiof-caption=\"1\">" << name;
    if (!media.note.empty()) out << " · " << xml_escape(media.note);
    out << "</figcaption></figure>";
    return out.str();
}

std::string model_to_html_body(const DocumentModel& model) {
    std::ostringstream oss;
    int list = 0;
    auto set_list = [&](int kind) {
        if (list == kind) return;
        if (list) oss << (list == 2 ? "</ol>\n" : "</ul>\n");
        list = kind;
        if (list) oss << (list == 2 ? "<ol>\n" : "<ul>\n");
    };
    for (const auto& blk : model.blocks) {
        set_list(blk.kind == DocBlock::Kind::Paragraph ? blk.paragraph.list_type : 0);
        if (blk.kind == DocBlock::Kind::Paragraph) {
            emit_html_paragraph(oss, blk.paragraph, false, blk.source_block);
        } else {
            const auto& tbl = blk.table;
            oss << "<table data-oaiof-block=\"" << blk.source_block << "\" data-oaiof-align=\"" << tbl.align << "\" data-oaiof-grid=\"";
            for (int width : tbl.col_widths_twips) oss << width << " ";
            oss << "\" style=\"border-collapse:collapse;width:100%;margin:10pt 0;\">\n";
            for (const auto& row : tbl.rows) {
                oss << (row.is_header ? "<tr data-oaiof-header=\"1\">" : "<tr>");
                for (const auto& cell : row.cells) {
                    oss << "<td data-oaiof-cell=\"" << cell.width_twips << " " << cell.v_align << " "
                        << cell.pad_top_twips << " " << cell.pad_right_twips << " " << cell.pad_bottom_twips << " " << cell.pad_left_twips;
                    for (const auto* border : {&cell.top, &cell.right, &cell.bottom, &cell.left})
                        oss << " " << (border->present ? border->size_eighth_pt : 0) << " " << color_to_hex(border->color);
                    oss << "\" style=\"";
                    if (cell.width_twips) oss << "width:" << cell.width_twips / 20.0 << "pt;";
                    if (cell.has_bg) oss << "background-color:#" << color_to_hex(cell.bg_color) << ";";
                    auto side = [&](const char* name, const BorderSpec& b) {
                        oss << "border-" << name << ":";
                        if (b.present) oss << b.size_eighth_pt / 8.0 << "pt solid #" << color_to_hex(b.color) << ";";
                        else oss << "none;";
                    };
                    side("top", cell.top);
                    side("right", cell.right);
                    side("bottom", cell.bottom);
                    side("left", cell.left);
                    oss << "padding:" << std::max(4, cell.pad_top_twips / 20) << "pt "
                        << std::max(6, cell.pad_left_twips / 20) << "pt;vertical-align:"
                        << (cell.v_align == 1 ? "middle" : (cell.v_align == 2 ? "bottom" : "top")) << ";\"";
                    if (cell.grid_span > 1) oss << " colspan=\"" << cell.grid_span << "\"";
                    oss << ">";
                    for (const auto& cp : cell.paragraphs) {
                        emit_html_paragraph(oss, cp, true);
                    }
                    oss << "</td>";
                }
                oss << "</tr>\n";
            }
            oss << "</table>\n";
        }
    }
    set_list(0);
    for (const auto& item : model.media) oss << media_to_html(item);
    return oss.str();
}

std::string model_to_full_html(const DocumentModel& model) {
    std::ostringstream oss;
    oss << "<!DOCTYPE html>\n<html><head><meta charset=\"utf-8\">\n"
        << "<title>oaiof Document</title></head>\n"
        << "<body style=\"max-width:820px;margin:24px auto;padding:0 24px;"
        << "font-family:'Microsoft YaHei',sans-serif;font-size:12pt;color:#1e293b;\">\n"
        << model_to_html_body(model)
        << "</body></html>\n";
    return oss.str();
}

bool parse_html_string_to_model(const std::string& html_utf8, DocumentModel& out) {
    out = {};

    std::vector<TextRun> style_stack;
    style_stack.push_back(TextRun{});

    Paragraph cur_p;
    bool has_open_p = false;
    bool skip_content = false;
    bool preserve_space = false;
    size_t paragraph_id = 0, table_id = 0;
    size_t video_budget = media_preview_budget;
    std::vector<int> lists;

    bool in_table = false;
    Table cur_table;
    bool in_row = false;
    TableRow cur_row;
    bool in_cell = false;
    TableCell cur_cell;

    auto flush_para = [&]() {
        if (!has_open_p) return;
        if (in_cell) {
            cur_cell.paragraphs.push_back(std::move(cur_p));
        } else {
            out.blocks.push_back(DocBlock::make_paragraph(std::move(cur_p)));
            out.blocks.back().source_block = paragraph_id;
        }
        paragraph_id = 0;
        preserve_space = false;
        cur_p = Paragraph{};
        has_open_p = false;
    };

    auto append_text = [&](const std::string& raw) {
        if (skip_content) return;
        std::string decoded = decode_entities_utf8(raw);
        std::string collapsed;
        collapsed.reserve(decoded.size());
        bool prev_ws = false;
        for (char c : decoded) {
            if (c == '\r' || c == '\n' || c == '\t' || c == ' ') {
                if (!prev_ws) collapsed.push_back(' ');
                prev_ws = true;
            } else {
                collapsed.push_back(c);
                prev_ws = false;
            }
        }
        if (preserve_space) collapsed = std::move(decoded);
        if (trim_ascii(collapsed).empty() && !has_open_p) return;
        if (collapsed.empty()) return;
        if (!has_open_p) {
            cur_p = Paragraph{};
            has_open_p = true;
        }
        TextRun r = style_stack.back();
        r.text = utf8_to_wide(collapsed);
        if (!r.text.empty()) cur_p.runs.push_back(std::move(r));
    };

    size_t pos = 0;
    while (pos < html_utf8.size()) {
        size_t lt = html_utf8.find('<', pos);
        if (lt == std::string::npos) {
            append_text(html_utf8.substr(pos));
            break;
        }
        if (lt > pos) append_text(html_utf8.substr(pos, lt - pos));
        if (html_utf8.compare(lt, 4, "<!--") == 0) {
            size_t end_c = html_utf8.find("-->", lt + 4);
            pos = (end_c == std::string::npos) ? html_utf8.size() : end_c + 3;
            continue;
        }
        size_t gt = html_utf8.find('>', lt + 1);
        if (gt == std::string::npos) break;
        std::string raw_tag = trim_ascii(html_utf8.substr(lt + 1, gt - lt - 1));
        pos = gt + 1;
        if (raw_tag.empty() || raw_tag[0] == '!') continue;

        bool closing = (raw_tag[0] == '/');
        bool self_closing = (!closing && raw_tag.back() == '/');
        if (closing) raw_tag = raw_tag.substr(1);
        if (self_closing && !raw_tag.empty()) raw_tag.pop_back();

        size_t sp = 0;
        while (sp < raw_tag.size() && !std::isspace(static_cast<unsigned char>(raw_tag[sp]))) ++sp;
        std::string name = to_lower_ascii(raw_tag.substr(0, sp));
        std::string attrs = sp < raw_tag.size() ? raw_tag.substr(sp) : "";

        if (skip_content && !(closing && (name == "head" || name == "style" || name == "script"))) continue;
        if (!closing && name == "figure" && get_xml_attr_raw(attrs,"data-oaiof-media") == "attachment") {
            out.media.push_back({get_xml_attr_raw(attrs,"data-oaiof-name"),{},{},
                                 "未提取嵌入对象，请保留原文件。"});
            continue;
        }
        // A generated media caption must not turn into an editable paragraph.
        if (name == "figcaption" && !closing && get_xml_attr_raw(attrs,"data-oaiof-caption") == "1") {
            auto end = html_utf8.find("</figcaption>",pos);
            if (end!=std::string::npos) pos=end+13;
            continue;
        }
        if (name == "ol" || name == "ul") {
            flush_para();
            if (!closing) lists.push_back(name == "ol" ? 2 : 1);
            else if (!lists.empty()) lists.pop_back();
            continue;
        }
        if (!closing) {
            if (name == "head" || name == "style" || name == "script") {
                skip_content = true;
                continue;
            }
            if (name == "video") {
                const auto src = get_xml_attr_raw(attrs,"src");
                for (const auto mime : {"video/mp4","video/webm"}) {
                    std::string prefix = std::string("data:")+mime+";base64,";
                    if (!src.starts_with(prefix) || src.size()-prefix.size()>4*((video_budget+2)/3)) continue;
                    auto data = base64_decode(src.substr(prefix.size()));
                    if (!data.empty() && data.size()<=video_budget) {
                        video_budget-=data.size();
                        out.media.push_back({get_xml_attr_raw(attrs,"title"),mime,std::move(data),{}});
                    }
                }
                continue;
            }
            if (name == "img") {
                std::string src = get_xml_attr_raw(attrs, "src");
                size_t b64_pos = src.find(";base64,");
                if (src.rfind("data:image/", 0) == 0 && b64_pos != std::string::npos) {
                    if (!has_open_p) { cur_p = Paragraph{}; has_open_p = true; }
                    TextRun img_run;
                    img_run.is_image = true;
                    std::string mime = to_lower_ascii(src.substr(11, b64_pos - 11));
                    img_run.image.format = (mime.find("jpeg") != std::string::npos || mime.find("jpg") != std::string::npos)
                        ? "jpeg" : "png";
                    img_run.image.data = base64_decode(src.substr(b64_pos + 8));
                    std::string dw = get_xml_attr_raw(attrs, "data-w-twips");
                    std::string dh = get_xml_attr_raw(attrs, "data-h-twips");
                    img_run.image.width_twips = parse_int_safe(dw, 4320);
                    img_run.image.height_twips = parse_int_safe(dh, 3240);
                    img_run.image.alt_text = utf8_to_wide(get_xml_attr_raw(attrs, "alt"));
                    if (!img_run.image.data.empty()) {
                        cur_p.runs.push_back(std::move(img_run));
                    }
                }
                continue;
            }
            if (name == "hr" || (name == "br" && get_xml_attr_raw(attrs, "data-oaiof-page-break") == "1")) {
                if (!has_open_p) { cur_p = Paragraph{}; has_open_p = true; }
                TextRun pb;
                pb.is_page_break = true;
                cur_p.runs.push_back(std::move(pb));
                continue;
            }
            if (name == "table") {
                flush_para();
                in_table = true;
                cur_table = Table{};
                table_id = std::max(0, parse_int_safe(get_xml_attr_raw(attrs, "data-oaiof-block")));
                cur_table.align = parse_int_safe(get_xml_attr_raw(attrs, "data-oaiof-align"));
                std::istringstream grid(get_xml_attr_raw(attrs, "data-oaiof-grid"));
                for (int width; grid >> width;) cur_table.col_widths_twips.push_back(width);
                continue;
            }
            if (name == "tr" && in_table) {
                in_row = true;
                cur_row = TableRow{};
                cur_row.is_header = get_xml_attr_raw(attrs, "data-oaiof-header") == "1";
                continue;
            }
            if ((name == "td" || name == "th") && in_row) {
                in_cell = true;
                cur_cell = TableCell{};
                cur_cell.top.present = cur_cell.bottom.present = cur_cell.left.present = cur_cell.right.present = true;
                std::istringstream meta(get_xml_attr_raw(attrs, "data-oaiof-cell"));
                if (meta >> cur_cell.width_twips >> cur_cell.v_align >> cur_cell.pad_top_twips >> cur_cell.pad_right_twips
                         >> cur_cell.pad_bottom_twips >> cur_cell.pad_left_twips) {
                    for (auto* border : {&cur_cell.top, &cur_cell.right, &cur_cell.bottom, &cur_cell.left}) {
                        std::string color;
                        int width;
                        if (!(meta >> width >> color)) break;
                        border->present = width > 0;
                        if (width > 0) border->size_eighth_pt = width;
                        parse_color_css_or_hex(color, border->color);
                    }
                }
                std::string span = get_xml_attr_raw(attrs, "colspan");
                if (!span.empty()) cur_cell.grid_span = std::max(1, parse_int_safe(span, 1));
                if (name == "th") {
                    cur_cell.has_bg = true;
                    cur_cell.bg_color = make_color(0xEE, 0xF4, 0xF8);
                }
                TextRun cell_style = style_stack.back();
                if (name == "th") cell_style.bold = true;
                std::string st = get_xml_attr_raw(attrs, "style");
                if (!st.empty()) {
                    parse_css_style(st, cell_style, nullptr, &cur_cell);
                    if (cell_style.has_bg) {
                        cur_cell.has_bg = true;
                        cur_cell.bg_color = cell_style.bg_color;
                        cell_style.has_bg = false;
                    }
                }
                if (!self_closing) style_stack.push_back(cell_style);
                continue;
            }
            if (name == "br") {
                if (!has_open_p) {
                    has_open_p = true;
                    flush_para();
                } else if (!cur_p.runs.empty() || html_utf8.compare(pos, 2, "</") != 0) {
                    auto line = style_stack.back();
                    line.text = L"\n";
                    cur_p.runs.push_back(std::move(line));
                }
                continue;
            }
            if (name == "p" || name == "div" || name == "h1" || name == "h2" || name == "h3" || name == "li") {
                flush_para();
                cur_p = Paragraph{};
                has_open_p = true;
                TextRun block_style = style_stack.back();
                if (name == "h1") { cur_p.heading_level = 1; block_style.bold = true; block_style.font_size_pt = 22.0f; }
                else if (name == "h2") { cur_p.heading_level = 2; block_style.bold = true; block_style.font_size_pt = 16.0f; }
                else if (name == "h3") { cur_p.heading_level = 3; block_style.bold = true; block_style.font_size_pt = 13.5f; }
                else if (name == "li") {
                    cur_p.list_type = lists.empty() ? 1 : lists.back();
                    cur_p.heading_level = std::clamp(parse_int_safe(get_xml_attr_raw(attrs, "data-oaiof-heading")), 0, 3);
                }
                else cur_p.list_type = parse_int_safe(get_xml_attr_raw(attrs, "data-oaiof-list"));
                paragraph_id = std::max(0, parse_int_safe(get_xml_attr_raw(attrs, "data-oaiof-block")));
                std::istringstream spacing(get_xml_attr_raw(attrs, "data-oaiof-spacing"));
                if (spacing >> cur_p.space_before_twips >> cur_p.space_after_twips >> cur_p.line_spacing_twips
                            >> cur_p.line_rule_auto >> cur_p.indent_left_twips >> cur_p.indent_right_twips
                            >> cur_p.first_line_twips >> cur_p.page_break_before) preserve_space = true;
                std::string st = get_xml_attr_raw(attrs, "style");
                if (!st.empty()) parse_css_style(st, block_style, &cur_p.align);
                if (!self_closing) style_stack.push_back(block_style);
                continue;
            }
            if (!self_closing && (name == "b" || name == "strong" || name == "i" || name == "em" || name == "u" ||
                                  name == "s" || name == "del" || name == "strike" || name == "span" || name == "font" || name == "a")) {
                TextRun next_style = style_stack.back();
                if (name == "font") {
                    auto face = get_xml_attr_raw(attrs, "face");
                    if (!face.empty()) next_style.font_family = utf8_to_wide(face);
                    if (parse_color_css_or_hex(get_xml_attr_raw(attrs, "color"), next_style.color)) next_style.has_color = true;
                }
                if (name == "b" || name == "strong") next_style.bold = true;
                else if (name == "i" || name == "em") next_style.italic = true;
                else if (name == "u") next_style.underline = true;
                else if (name == "s" || name == "del" || name == "strike") next_style.strike = true;
                std::string st = get_xml_attr_raw(attrs, "style");
                if (!st.empty()) parse_css_style(st, next_style, nullptr);
                style_stack.push_back(next_style);
            }
        } else {
            if (name == "head" || name == "style" || name == "script") {
                skip_content = false;
                continue;
            }
            if ((name == "td" || name == "th") && in_cell) {
                flush_para();
                if (cur_cell.paragraphs.empty()) cur_cell.paragraphs.push_back(Paragraph{});
                cur_row.cells.push_back(std::move(cur_cell));
                in_cell = false;
                if (style_stack.size() > 1) style_stack.pop_back();
                continue;
            }
            if (name == "tr" && in_row) {
                if (!cur_row.cells.empty()) cur_table.rows.push_back(std::move(cur_row));
                in_row = false;
                continue;
            }
            if (name == "table" && in_table) {
                out.blocks.push_back(DocBlock::make_table(std::move(cur_table)));
                out.blocks.back().source_block = table_id;
                cur_table = Table{};
                in_table = false;
                continue;
            }
            if (name == "p" || name == "div" || name == "h1" || name == "h2" || name == "h3" || name == "li") {
                flush_para();
                if (style_stack.size() > 1) style_stack.pop_back();
                continue;
            }
            if (name == "b" || name == "strong" || name == "i" || name == "em" ||
                name == "u" || name == "s" || name == "del" || name == "strike" || name == "span" || name == "font" || name == "a") {
                if (style_stack.size() > 1) style_stack.pop_back();
            }
        }
    }
    flush_para();
    if (out.blocks.empty()) out.blocks.push_back(DocBlock::make_paragraph());
    return true;
}

std::wstring lowercase_ext(const std::wstring& path) {
    size_t slash = path.find_last_of(L"\\/");
    size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) {
        return {};
    }
    std::wstring ext = path.substr(dot);
    for (wchar_t& c : ext) {
        c = static_cast<wchar_t>(std::towlower(c));
    }
    return ext;
}

std::string lowercase_ext_utf8(const std::string& path_utf8) {
    size_t slash = path_utf8.find_last_of("\\/");
    size_t dot = path_utf8.find_last_of('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) {
        return {};
    }
    return to_lower_ascii(path_utf8.substr(dot));
}

bool load_text_document_utf8(const std::string& path_utf8, DocumentModel& out_model, std::string* error) {
    std::string ext = lowercase_ext_utf8(path_utf8);
    if (ext != ".docx" && ext != ".rtf" && ext != ".html" && ext != ".htm" &&
        ext != ".md" && ext != ".markdown" && ext != ".txt") {
        if (error) *error = "不支持读取该文件格式";
        return false;
    }

    out_model = {};
    if (ext == ".docx") return load_docx_model_utf8(path_utf8, out_model, error);
    if (ext == ".rtf") return load_rtf_model_utf8(path_utf8, out_model, error);
    if (ext == ".html" || ext == ".htm") {
        std::string bytes;
        if (!read_file_bytes_utf8(path_utf8, bytes, error)) return false;
        std::string normalized = wide_to_utf8(utf8_to_wide(bytes));
        return parse_html_string_to_model(normalized, out_model);
    }
    if (ext == ".md" || ext == ".markdown") return load_markdown_model_utf8(path_utf8, out_model, error);
    return load_txt_model_utf8(path_utf8, out_model, error);
}

bool save_text_document_utf8(
    const DocumentModel& model,
    const std::string& path_utf8,
    void* native_editor_handle,
    std::string* error) {
    std::string ext = lowercase_ext_utf8(path_utf8);
    if (ext != ".docx" && ext != ".rtf" && ext != ".html" && ext != ".htm" &&
        ext != ".md" && ext != ".markdown" && ext != ".txt" && ext != ".pdf") {
        if (error) *error = "不支持保存或导出该文件格式";
        return false;
    }

    if (ext == ".docx") return save_docx_model_utf8(model, path_utf8, error);
    if (ext == ".rtf") return save_rtf_model_utf8(model, path_utf8, error);
    if (ext == ".html" || ext == ".htm") return write_file_bytes_utf8(path_utf8, model_to_full_html(model), error);
    if (ext == ".md" || ext == ".markdown") return save_markdown_model_utf8(model, path_utf8, error);
    if (ext == ".pdf") {
        if (model.media.empty() && g_pdf_hook && g_pdf_hook(model, path_utf8, native_editor_handle)) {
            return true;
        }
        return write_portable_pdf(model, path_utf8, error);
    }
    return save_txt_model_utf8(model, path_utf8, error);
}

bool load_file_to_model(const std::wstring& path, DocumentModel& out_model, std::string* error) {
    return load_file_to_model_utf8(wide_to_utf8(path), out_model, error);
}

bool save_model_to_file(
    const DocumentModel& model,
    const std::wstring& path,
    void* native_editor_handle,
    std::string* error) {
    return save_model_to_file_utf8(model, wide_to_utf8(path), native_editor_handle, error);
}

bool convert_file(const std::wstring& src_path, const std::wstring& dst_path, std::string* error) {
    return convert_file_utf8(wide_to_utf8(src_path), wide_to_utf8(dst_path), error);
}

} // namespace oaiof
