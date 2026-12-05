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
#include <sstream>
#include <vector>

#include "io/zip_io.hpp"

namespace oaiof {

namespace fs = std::filesystem;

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

        size_t gt = xml.find('>', lt + 1);
        if (gt == std::string::npos) break;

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
            node.local_name = std::move(local);
            if (sp < raw_tag.size()) {
                parse_xml_attributes(raw_tag.substr(sp), node.attrs);
            }
            stack.back()->children.push_back(std::move(node));
            if (!self_closing) {
                stack.push_back(&stack.back()->children.back());
            }
        } else {
            for (int i = static_cast<int>(stack.size()) - 1; i >= 1; --i) {
                if (stack[static_cast<size_t>(i)]->local_name == local) {
                    stack.resize(static_cast<size_t>(i));
                    break;
                }
            }
        }
    }

    if (dummy_root.children.empty()) return false;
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
        if (id.empty() || target.empty()) continue;
        while (!target.empty() && target[0] == '/') target.erase(target.begin());
        if (target.rfind("word/", 0) != 0 && target.rfind("../", 0) != 0) {
            target = "word/" + target;
        }
        rels[id] = target;
    }
    return rels;
}

struct DocxParseContext {
    const ZipReader& zr;
    const ThemeFonts& theme;
    const StyleSheet& styles;
    const std::map<std::string, std::string>& rels;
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
                std::string descr = docPr->attr("name");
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
        if (pPr->child("numPr")) para.list_type = 1;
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

bool load_docx_model_utf8(const std::string& path_utf8, DocumentModel& out, std::string* error) {
    ZipReader zr;
    if (!zr.open_file_utf8(path_utf8, error)) return false;
    std::string xml;
    if (!zr.read_entry("word/document.xml", xml, error)) return false;

    XmlNode doc_root;
    if (!parse_xml_tree(xml, doc_root)) {
        if (error) *error = "解析 word/document.xml 失败";
        return false;
    }

    ThemeFonts theme = parse_theme_fonts(zr);
    StyleSheet styles = parse_styles_xml(zr, theme);
    auto rels = parse_document_rels(zr);
    DocxParseContext ctx{zr, theme, styles, rels};

    out.blocks.clear();
    const XmlNode* body = doc_root.child("body");
    if (!body) body = &doc_root;

    for (const auto& ch : body->children) {
        if (ch.local_name == "p") {
            out.blocks.push_back(DocBlock::make_paragraph(parse_docx_paragraph(ch, ctx)));
        } else if (ch.local_name == "tbl") {
            out.blocks.push_back(DocBlock::make_table(parse_docx_table(ch, ctx)));
        }
    }

    if (out.blocks.empty()) out.blocks.push_back(DocBlock::make_paragraph());
    return true;
}

void write_docx_paragraph_xml(
    std::ostringstream& doc,
    const Paragraph& p,
    ZipWriter& zw,
    std::vector<std::pair<std::string, std::string>>& media_rels,
    bool& has_png,
    bool& has_jpg) {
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
            size_t img_num = media_rels.size() + 1;
            std::string ext = (r.image.format == "jpeg" || r.image.format == "jpg") ? "jpg" : "png";
            if (ext == "png") has_png = true;
            else has_jpg = true;
            std::string media_target = "media/image" + std::to_string(img_num) + "." + ext;
            std::string rid = "rId" + std::to_string(img_num + 1);
            zw.add_entry("word/" + media_target, r.image.data);
            media_rels.emplace_back(rid, media_target);

            int64_t cx = static_cast<int64_t>(r.image.width_twips > 0 ? r.image.width_twips : 4320) * 635;
            int64_t cy = static_cast<int64_t>(r.image.height_twips > 0 ? r.image.height_twips : 3240) * 635;
            doc << "<w:r><w:drawing><wp:inline distT=\"0\" distB=\"0\" distL=\"0\" distR=\"0\">"
                << "<wp:extent cx=\"" << cx << "\" cy=\"" << cy << "\"/>"
                << "<wp:docPr id=\"" << img_num << "\" name=\"Image " << img_num << "\"/>"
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
        if (r.has_color) doc << "<w:color w:val=\"" << color_to_hex(r.color) << "\"/>";
        int half_pt = static_cast<int>(std::lround((r.font_size_pt > 0.0f ? r.font_size_pt : 12.0f) * 2.0f));
        doc << "<w:sz w:val=\"" << half_pt << "\"/><w:szCs w:val=\"" << half_pt << "\"/>";
        doc << "</w:rPr>";
        doc << "<w:t xml:space=\"preserve\">" << xml_escape(wide_to_utf8(r.text)) << "</w:t>";
        doc << "</w:r>";
    }
    doc << "</w:p>\n";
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

    ZipWriter zw;
    std::vector<std::pair<std::string, std::string>> media_rels;
    bool has_png = false;
    bool has_jpg = false;

    std::ostringstream doc;
    doc << "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n";
    doc << "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
        << "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" "
        << "xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\">\n";
    doc << "<w:body>\n";

    auto write_border_xml = [&](const char* tag, const BorderSpec& b) {
        if (!b.present) return;
        doc << "<" << tag << " w:val=\"single\" w:sz=\"" << std::max(1, b.size_eighth_pt)
            << "\" w:space=\"0\" w:color=\"" << color_to_hex(b.color) << "\"/>";
    };

    for (const auto& blk : model.blocks) {
        if (blk.kind == DocBlock::Kind::Paragraph) {
            write_docx_paragraph_xml(doc, blk.paragraph, zw, media_rels, has_png, has_jpg);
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
                            write_docx_paragraph_xml(doc, cp, zw, media_rels, has_png, has_jpg);
                        }
                    }
                    doc << "</w:tc>";
                }
                doc << "</w:tr>\n";
            }
            doc << "</w:tbl>\n";
        }
    }

    doc << "<w:sectPr><w:pgSz w:w=\"11906\" w:h=\"16838\"/>"
           "<w:pgMar w:top=\"1440\" w:right=\"1440\" w:bottom=\"1440\" w:left=\"1440\"/></w:sectPr>\n";
    doc << "</w:body></w:document>";

    std::ostringstream ct;
    ct << "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
       << "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
       << "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
       << "<Default Extension=\"xml\" ContentType=\"application/xml\"/>";
    if (has_png) ct << "<Default Extension=\"png\" ContentType=\"image/png\"/>";
    if (has_jpg) ct << "<Default Extension=\"jpg\" ContentType=\"image/jpeg\"/>";
    ct << "<Override PartName=\"/word/document.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
       << "<Override PartName=\"/word/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml\"/>"
       << "</Types>";

    std::ostringstream rels;
    rels << "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
         << "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
         << "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" Target=\"styles.xml\"/>";
    for (const auto& mr : media_rels) {
        rels << "<Relationship Id=\"" << mr.first << "\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/image\" Target=\"" << mr.second << "\"/>";
    }
    rels << "</Relationships>";

    zw.add_entry("[Content_Types].xml", ct.str());
    zw.add_entry("_rels/.rels", kRootRels);
    zw.add_entry("word/_rels/document.xml.rels", rels.str());
    zw.add_entry("word/styles.xml", kStylesXml);
    zw.add_entry("word/document.xml", doc.str());
    return zw.write_file_utf8(path_utf8, error);
}

// ---------------------------------------------------------------------------
// HTML Parser & Serializer (with Table & Base64 Image Support)
// ---------------------------------------------------------------------------
void parse_css_style(const std::string& style, TextRun& run, int* align_out) {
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

        if (key == "font-family") {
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

void emit_html_paragraph(std::ostringstream& oss, const Paragraph& p, bool compact_in_table) {
    std::string tag = "p";
    if (p.heading_level == 1) tag = "h1";
    else if (p.heading_level == 2) tag = "h2";
    else if (p.heading_level == 3) tag = "h3";

    const char* align = "left";
    if (p.align == 1) align = "center";
    else if (p.align == 2) align = "right";
    else if (p.align == 3) align = "justify";

    int mt = compact_in_table ? 2 : std::max(4, p.space_before_twips / 20);
    int mb = compact_in_table ? 2 : std::max(4, p.space_after_twips / 20);
    oss << "<" << tag << " style=\"text-align:" << align << ";margin:" << mt << "pt 0 " << mb << "pt 0;\">";
    if (p.list_type == 1) oss << "• ";
    if (p.runs.empty()) {
        oss << "<br/>";
    } else {
        for (const auto& r : p.runs) {
            if (r.is_page_break) {
                oss << "<hr style=\"border:none;border-top:1px dashed #cbd5e1;margin:18pt 0;\"/>";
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
            oss << "font-family:'" << xml_escape(wide_to_utf8(resolve_display_font(r.font_family))) << "';";
            oss << "font-size:" << (r.font_size_pt > 0 ? r.font_size_pt : 12.0f) << "pt;";
            if (r.bold) oss << "font-weight:bold;";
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
    std::wstring w = utf8_to_wide(bytes);
    out.blocks.clear();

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
            if (stack.size() > 1) stack.pop_back();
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

            if (cmd == "fonttbl" || cmd == "colortbl" || cmd == "stylesheet" ||
                cmd == "info" || cmd == "pict" || cmd == "object" || cmd == "header" || cmd == "footer") {
                stack.back().skip_group = true;
                continue;
            }
            if (stack.back().skip_group) continue;

            if (cmd == "uc" && has_param) {
                stack.back().uc_skip = std::max(0, param);
            } else if (cmd == "u" && has_param) {
                uint16_t u16 = static_cast<uint16_t>(static_cast<int16_t>(param));
                cur_r.text.push_back(static_cast<wchar_t>(u16));
                skip_chars = stack.back().uc_skip;
            } else if (cmd == "par" || cmd == "row") {
                flush_run();
                cur_p.align = stack.back().align;
                out.blocks.push_back(DocBlock::make_paragraph(std::move(cur_p)));
                cur_p = Paragraph{};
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
            if (skip_chars > 0) {
                --skip_chars;
            } else {
                cur_r.text.push_back(static_cast<wchar_t>(static_cast<unsigned char>(c)));
            }
        }
        ++i;
    }

    flush_run();
    if (!cur_p.runs.empty() || out.blocks.empty()) {
        cur_p.align = stack.back().align;
        out.blocks.push_back(DocBlock::make_paragraph(std::move(cur_p)));
    }
    return true;
}

bool load_rtf_model_utf8(const std::string& path_utf8, DocumentModel& out, std::string* error) {
    std::string bytes;
    if (!read_file_bytes_utf8(path_utf8, bytes, error)) return false;
    return parse_rtf_portable(bytes, out);
}

bool save_rtf_model_utf8(const DocumentModel& model, const std::string& path_utf8, std::string* error) {
    return write_file_bytes_utf8(path_utf8, model_to_rtf(model), error);
}

// ---------------------------------------------------------------------------
// Cross-platform Pure C++ PDF 1.4 Generator
// ---------------------------------------------------------------------------
std::string pdf_escape_ascii(const std::wstring& text) {
    std::string u8 = wide_to_utf8(text);
    std::string out;
    for (unsigned char c : u8) {
        if (c == '\\' || c == '(' || c == ')') {
            out.push_back('\\');
            out.push_back(static_cast<char>(c));
        } else if (c >= 0x20 && c < 0x7F) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back(' ');
        }
    }
    return out;
}

bool write_fallback_pdf_utf8(const DocumentModel& model, const std::string& path_utf8, std::string* error) {
    std::ostringstream stream;
    stream << "BT\n/F1 12 Tf\n54 780 Td\n16 TL\n";
    for (const auto& blk : model.blocks) {
        if (blk.kind == DocBlock::Kind::Paragraph) {
            std::wstring line;
            for (const auto& r : blk.paragraph.runs) {
                if (!r.is_image && !r.is_page_break) line += r.text;
            }
            stream << "(" << pdf_escape_ascii(line) << ") Tj T*\n";
        } else {
            for (const auto& row : blk.table.rows) {
                std::wstring line;
                for (size_t ci = 0; ci < row.cells.size(); ++ci) {
                    if (ci > 0) line += L" | ";
                    for (const auto& cp : row.cells[ci].paragraphs) {
                        for (const auto& r : cp.runs) {
                            if (!r.is_image && !r.is_page_break) line += r.text;
                        }
                    }
                }
                stream << "(" << pdf_escape_ascii(line) << ") Tj T*\n";
            }
        }
    }
    stream << "ET\n";
    std::string content = stream.str();

    std::vector<std::string> objs;
    objs.push_back("1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");
    objs.push_back("2 0 obj\n<< /Type /Pages /Kids [3 0 R] /Count 1 >>\nendobj\n");
    objs.push_back("3 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Contents 4 0 R /Resources << /Font << /F1 5 0 R >> >> >>\nendobj\n");
    {
        std::ostringstream o4;
        o4 << "4 0 obj\n<< /Length " << content.size() << " >>\nstream\n" << content << "endstream\nendobj\n";
        objs.push_back(o4.str());
    }
    objs.push_back("5 0 obj\n<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>\nendobj\n");

    std::ostringstream pdf;
    pdf << "%PDF-1.4\n";
    std::vector<size_t> offsets;
    for (const auto& obj : objs) {
        offsets.push_back(static_cast<size_t>(pdf.tellp()));
        pdf << obj;
    }
    size_t xref_offset = static_cast<size_t>(pdf.tellp());
    pdf << "xref\n0 " << (objs.size() + 1) << "\n0000000000 65535 f \n";
    for (size_t off : offsets) {
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "%010zu 00000 n \n", off);
        pdf << buf;
    }
    pdf << "trailer\n<< /Size " << (objs.size() + 1) << " /Root 1 0 R >>\nstartxref\n"
        << xref_offset << "\n%%EOF\n";

    return write_file_bytes_utf8(path_utf8, pdf.str(), error);
}

} // namespace

void set_platform_pdf_hook(PdfRenderHook hook) {
    g_pdf_hook = hook;
}

std::string model_to_html_body(const DocumentModel& model) {
    std::ostringstream oss;
    for (const auto& blk : model.blocks) {
        if (blk.kind == DocBlock::Kind::Paragraph) {
            emit_html_paragraph(oss, blk.paragraph, false);
        } else {
            const auto& tbl = blk.table;
            oss << "<table style=\"border-collapse:collapse;width:100%;margin:10pt 0;\">\n";
            for (const auto& row : tbl.rows) {
                oss << "<tr>";
                for (const auto& cell : row.cells) {
                    oss << "<td style=\"";
                    if (cell.has_bg) oss << "background-color:#" << color_to_hex(cell.bg_color) << ";";
                    if (cell.top.present) oss << "border-top:1px solid #" << color_to_hex(cell.top.color) << ";";
                    if (cell.bottom.present) oss << "border-bottom:1px solid #" << color_to_hex(cell.bottom.color) << ";";
                    if (cell.left.present) oss << "border-left:1px solid #" << color_to_hex(cell.left.color) << ";";
                    if (cell.right.present) oss << "border-right:1px solid #" << color_to_hex(cell.right.color) << ";";
                    if (!cell.top.present && !cell.bottom.present && !cell.left.present && !cell.right.present) {
                        oss << "border:1px solid #d9e1f2;";
                    }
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
    out.blocks.clear();

    std::vector<TextRun> style_stack;
    style_stack.push_back(TextRun{});

    Paragraph cur_p;
    bool has_open_p = false;
    bool skip_content = false;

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
        }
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

        if (!closing) {
            if (name == "head" || name == "style" || name == "script") {
                skip_content = true;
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
            if (name == "hr") {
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
                continue;
            }
            if (name == "tr" && in_table) {
                in_row = true;
                cur_row = TableRow{};
                continue;
            }
            if ((name == "td" || name == "th") && in_row) {
                in_cell = true;
                cur_cell = TableCell{};
                cur_cell.top.present = cur_cell.bottom.present = cur_cell.left.present = cur_cell.right.present = true;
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
                    parse_css_style(st, cell_style, nullptr);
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
                if (!has_open_p) { cur_p = Paragraph{}; has_open_p = true; }
                flush_para();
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
                else if (name == "li") { cur_p.list_type = 1; }
                std::string st = get_xml_attr_raw(attrs, "style");
                if (!st.empty()) parse_css_style(st, block_style, &cur_p.align);
                if (!self_closing) style_stack.push_back(block_style);
                continue;
            }
            if (!self_closing) {
                TextRun next_style = style_stack.back();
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
                name == "u" || name == "s" || name == "del" || name == "strike" || name == "span") {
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

bool is_readable_extension(const std::wstring& ext) {
    return ext == L".docx" || ext == L".rtf" || ext == L".html" || ext == L".htm" ||
           ext == L".md" || ext == L".markdown" || ext == L".txt";
}

bool is_writable_extension(const std::wstring& ext) {
    return is_readable_extension(ext) || ext == L".pdf";
}

bool load_file_to_model_utf8(const std::string& path_utf8, DocumentModel& out_model, std::string* error) {
    std::string ext = lowercase_ext_utf8(path_utf8);
    if (ext == ".pdf") {
        if (error) *error = "暂不支持直接打开编辑 PDF 文件，请选择 .docx / .rtf / .html / .md / .txt";
        return false;
    }
    if (ext != ".docx" && ext != ".rtf" && ext != ".html" && ext != ".htm" &&
        ext != ".md" && ext != ".markdown" && ext != ".txt") {
        if (error) *error = "不支持读取该文件格式";
        return false;
    }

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

bool save_model_to_file_utf8(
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
        if (g_pdf_hook && g_pdf_hook(model, path_utf8, native_editor_handle)) {
            return true;
        }
        return write_fallback_pdf_utf8(model, path_utf8, error);
    }
    return save_txt_model_utf8(model, path_utf8, error);
}

bool convert_file_utf8(const std::string& src_utf8, const std::string& dst_utf8, std::string* error) {
    DocumentModel model;
    if (!load_file_to_model_utf8(src_utf8, model, error)) return false;
    return save_model_to_file_utf8(model, dst_utf8, nullptr, error);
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
