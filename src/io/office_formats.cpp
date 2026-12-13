#include "io/office_formats.hpp"

#include "core/document_model.hpp"
#include "io/media.hpp"
#include "io/zip_io.hpp"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <locale>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace oaiof {
namespace {

namespace fs = std::filesystem;
using std::string;
using std::string_view;
using std::to_string;
using std::vector;
using std::runtime_error;

const string xml = R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>)";
const string rel_ns = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";
const string sheet_ns = "http://schemas.openxmlformats.org/spreadsheetml/2006/main";
const string slide_ns = "http://schemas.openxmlformats.org/presentationml/2006/main";
const string draw_ns = "http://schemas.openxmlformats.org/drawingml/2006/main";
const string mime = "application/vnd.openxmlformats-officedocument.";
constexpr size_t max_grid = 300000;

fs::path file_path(const string& path) {
    return fs::path(std::u8string(path.begin(), path.end()));
}

string lower(string s) {
    for (auto& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}

string extension(const string& path) {
    auto dot = path.rfind('.');
    return dot == string::npos ? "" : lower(path.substr(dot));
}

int number(string_view s, int fallback = 0) {
    int n;
    if (s.empty()) return fallback;
    auto result = std::from_chars(s.data(), s.data() + s.size(), n);
    return result.ec == std::errc{} && result.ptr == s.data() + s.size() && n >= 0 ? n : fallback;
}

string escape(string_view s) {
    string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\r': out += "&#13;"; break;
            default:
                if (c >= 32 || c == '\n' || c == '\t') out += static_cast<char>(c);
        }
    }
    return out;
}

string decode(string_view s) {
    string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '&') { out += s[i]; continue; }
        size_t n = s.substr(i, 16).find(';');
        if (n == string_view::npos) { out += '&'; continue; }
        auto entity = s.substr(i + 1, n - 1);
        if (entity == "amp") out += '&';
        else if (entity == "lt") out += '<';
        else if (entity == "gt") out += '>';
        else if (entity == "quot") out += '"';
        else if (entity == "apos") out += '\'';
        else if (entity == "nbsp") out += ' ';
        else if (entity.starts_with('#')) {
            entity.remove_prefix(1);
            bool hex = entity.starts_with('x') || entity.starts_with('X');
            if (hex) entity.remove_prefix(1);
            uint32_t cp = 0;
            auto result = std::from_chars(entity.data(), entity.data() + entity.size(), cp, hex ? 16 : 10);
            if (result.ec != std::errc{} || cp == 0 || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) cp = 0xfffd;
            std::wstring w;
            if (sizeof(wchar_t) == 2 && cp > 0xffff) {
                cp -= 0x10000;
                w.push_back(static_cast<wchar_t>(0xd800 + (cp >> 10)));
                cp = 0xdc00 + (cp & 1023);
            }
            w.push_back(static_cast<wchar_t>(cp));
            out += wide_to_utf8(w);
        } else { out += '&'; continue; }
        i += n;
    }
    return out;
}

// Non-owning spans let edits replace just the affected XML, without
// reserializing unknown namespaces, extensions, drawings or formatting.
struct Tag {
    string_view name, raw;
    bool closing = false, empty = false;
};

bool next_tag(string_view s, size_t& pos, Tag& t) {
    while ((pos = s.find('<', pos)) != string_view::npos) {
        size_t start = pos++;
        if (s.substr(start, 4) == "<!--") {
            auto end = s.find("-->", pos);
            if (end == string_view::npos) return false;
            pos = end + 3;
            continue;
        }
        char quote = 0;
        for (; pos < s.size(); ++pos) {
            char c = s[pos];
            if (quote) {
                if (c == quote) quote = 0;
            } else if (c == '"' || c == '\'') quote = c;
            else if (c == '>') break;
        }
        if (pos == s.size()) return false;
        t.raw = s.substr(start, ++pos - start);
        auto name = t.raw.substr(1);
        if (name.front() == '!' || name.front() == '?') continue;
        t.closing = name.front() == '/';
        if (t.closing) name.remove_prefix(1);
        name = name.substr(0, name.find_first_of(" \r\n\t/>"));
        t.name = name.substr(name.rfind(':') + 1);
        t.empty = t.raw[t.raw.size() - 2] == '/' || t.name == "br" || t.name == "img";
        return true;
    }
    return false;
}

struct Element {
    string_view name, open, body, full;
    explicit operator bool() const { return !open.empty(); }

    string_view attribute(string_view key, bool any_prefix = false) const {
        auto s = open;
        auto i = s.find_first_of(" \t\r\n");
        while (i < s.size()) {
            i = s.find_first_not_of(" \t\r\n", i);
            if (i >= s.size() || s[i] == '/' || s[i] == '>') break;
            auto k = i;
            i = s.find_first_of(" \t\r\n=>", i);
            auto attr = s.substr(k, i - k);
            i = s.find_first_not_of(" \t\r\n", i);
            if (i >= s.size() || s[i] != '=') continue;
            i = s.find_first_not_of(" \t\r\n", i + 1);
            if (i >= s.size()) break;
            bool quoted = s[i] == '\'' || s[i] == '"';
            char q = s[i];
            if (quoted) ++i;
            auto end = quoted ? s.find(q, i) : s.find_first_of(" \t\r\n>", i);
            if (attr == key || (any_prefix && attr.substr(attr.rfind(':') + 1) == key))
                return s.substr(i, end - i);
            if (end == string_view::npos) break;
            i = end + (quoted ? 1 : 0);
        }
        return {};
    }
    string attr(string_view key) const { return decode(attribute(key)); }
};

vector<Element> elements(string_view s, std::initializer_list<string_view> names) {
    vector<Element> result;
    size_t pos = 0;
    Tag tag;
    while (next_tag(s, pos, tag)) {
        if (tag.closing || std::find(names.begin(), names.end(), tag.name) == names.end()) continue;
        Element e{tag.name, tag.raw, {}, tag.raw};
        if (!tag.empty) {
            size_t start = pos, depth = 1;
            while (next_tag(s, pos, tag)) {
                if (tag.name != e.name) continue;
                if (tag.closing && --depth == 0) {
                    e.body = s.substr(start, pos - tag.raw.size() - start);
                    e.full = s.substr(start - e.open.size(), pos - start + e.open.size());
                    break;
                }
                if (!tag.closing && !tag.empty) ++depth;
            }
            if (depth) throw runtime_error("未闭合的文档标签: " + string(e.name));
        }
        result.push_back(e);
    }
    return result;
}

Element first(string_view s, string_view name) {
    auto nodes = elements(s, {name});
    return nodes.empty() ? Element{} : nodes.front();
}

string with_attr(const Element& e, string_view key, const string& value) {
    string out(e.open);
    auto old = e.attribute(key);
    if (old.data()) out.replace(old.data() - e.open.data(), old.size(), escape(value));
    else out.insert(out.size() - (out.ends_with("/>") ? 2 : 1), " " + string(key) + "=\"" + escape(value) + "\"");
    return out;
}

string with_body(const Element& e, string_view text) {
    if (!e) throw runtime_error("文档缺少必需的 XML 节点");
    if (e.open.ends_with("/>")) {
        auto tag = e.open.substr(1, e.open.find_first_of(" \t\r\n/>") - 1);
        return string(e.open.substr(0, e.open.size() - 2)) + ">" + string(text) + "</" + string(tag) + ">";
    }
    return string(e.open) + string(text) + string(e.full.substr(e.open.size() + e.body.size()));
}

void replace_span(string& s, string_view span, const string& replacement) {
    if (!span.data()) throw runtime_error("文档缺少必需的 XML 节点");
    s.replace(span.data() - s.data(), span.size(), replacement);
}

void append_xml(string& s, string_view parent, const string& extra) {
    auto elem = first(s, parent);
    replace_span(s, elem.full, with_body(elem, string(elem.body) + extra));
}

string plain(string_view s) {
    string result;
    size_t pos = 0, last = 0;
    Tag t;
    while (next_tag(s, pos, t)) {
        result += decode(s.substr(last, pos - t.raw.size() - last));
        if (!t.closing && (t.name == "br" || (t.name == "div" && !result.empty()))) result += '\n';
        last = pos;
    }
    result += decode(s.substr(last));
    return result == "\n" ? "" : result;
}

string html_text(string_view s) {
    string text = escape(s);
    for (size_t pos = 0; (pos = text.find('\n', pos)) != string::npos; pos += 4) text.replace(pos, 1, "<br>");
    return text;
}

string relationship(const string& id, const string& type, const string& target) {
    return "<Relationship Id=\"" + id + "\" Type=\"" + rel_ns + "/" + type + "\" Target=\"" + target + "\"/>";
}

string relationships(const string& body) {
    return xml + R"(<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">)" + body + "</Relationships>";
}

string content_type(const string& path, const string& type) {
    return "<Override PartName=\"/" + path + "\" ContentType=\"" + mime + type + "+xml\"/>";
}

struct Part {
    string name, path;
    int id;
};

// A relationship target is relative to its owning part, never to the .rels
// directory. Some producers percent-encode the URI but store raw UTF-8 names.
string target_part(const ZipReader& zip, const string& owner, const Element& rel) {
    auto target = rel.attr("Target");
    if (target.empty() || lower(rel.attr("TargetMode")) == "external") return {};
    std::replace(target.begin(), target.end(), '\\', '/');
    if (target.front() == '/') target.erase(0, 1);
    else target = owner.substr(0, owner.rfind('/') + 1) + target;
    auto bytes = file_path(target).lexically_normal().generic_u8string();
    string path(bytes.begin(), bytes.end());
    if (zip.has_entry(path)) return path;
    string decoded;
    for (size_t i = 0; i < path.size(); ++i) {
        if (path[i] == '%' && i + 2 < path.size()) {
            unsigned byte = 0;
            auto end = path.data() + i + 3;
            auto res = std::from_chars(end - 2, end, byte, 16);
            if (res.ec == std::errc{} && res.ptr == end) {
                decoded += static_cast<char>(byte);
                i += 2;
                continue;
            }
        }
        decoded += path[i];
    }
    return zip.has_entry(decoded) ? decoded : string{};
}

struct Package {
    std::map<string, string> files;
    vector<Part> parts;
    string dir, main, rels;
    bool existing;
    int max_id;

    Package(const string& source, bool slides, ZipReader* preview = nullptr) :
        dir(slides ? "ppt/" : "xl/"), main(dir + (slides ? "presentation.xml" : "workbook.xml")),
        rels(dir + "_rels/" + main.substr(dir.size()) + ".rels"),
        existing(!source.empty()), max_id(slides ? 255 : 0) {
        if (!existing) {
            files["_rels/.rels"] = relationships(relationship("rId1", "officeDocument", main));
            files["[Content_Types].xml"] = xml +
                R"(<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Default Extension="xml" ContentType="application/xml"/>)" +
                content_type(main, slides ? "presentationml.presentation.main" : "spreadsheetml.sheet.main") + "</Types>";
            files[rels] = relationships("");
            return;
        }
        ZipReader original;
        auto& zip = preview ? *preview : original;
        string err;
        if (!zip.open_file_utf8(source, &err)) throw runtime_error(err);
        size_t total = 0;
        for (const auto& name : zip.entry_names()) {
            // Unpack media on demand under the preview budget. On save we
            // retain every member, including unsupported media and OLE data.
            if (preview && !name.ends_with(".xml") && !name.ends_with(".rels") && !name.ends_with(".vml")) continue;
            if (!zip.read_entry(name, files[name], &err)) throw runtime_error(err);
            total += files[name].size();
            if (total > 256u * 1024 * 1024) throw runtime_error("文档解压后超出编辑容量");
        }
        std::map<string, string> targets;
        for (auto r : elements(files.at(rels), {"Relationship"})) {
            targets[r.attr("Id")] = target_part(zip, main, r);
        }
        for (auto item : elements(files.at(main), {slides ? "sldId" : "sheet"})) {
            string id = item.attr("r:id");
            if (!targets.count(id) || !files.count(targets[id])) throw runtime_error("工作表或幻灯片的关联文件缺失");
            int key = number(item.attr(slides ? "id" : "sheetId"));
            max_id = std::max(max_id, key);
            parts.push_back({item.attr("name"), targets[id], key});
        }
        if (parts.empty()) throw runtime_error("没有可编辑的工作表或幻灯片");
    }

    string add_relation(const string& type, const string& path) {
        string id;
        do { id = "rIdOaiof" + to_string(++relation_seq); }
        while (files[rels].find("\"" + id + "\"") != string::npos);
        append_xml(files[rels], "Relationships", relationship(id, type, path.substr(dir.size())));
        return id;
    }
    void register_part(const string& path, const string& type) {
        append_xml(files["[Content_Types].xml"], "Types", content_type(path, type));
    }
    void save(const string& path) const {
        ZipWriter writer;
        for (auto& [name, contents] : files) writer.add_entry(name, contents);
        string err;
        if (!writer.write_file_utf8(path, &err)) throw runtime_error(err);
    }
private:
    int relation_seq = 0;
};

// DrawingML IDs are scoped to a slide, worksheet, or drawing. Never attach a
// preview to a page solely because a file happens to exist in */media/.
using Links = std::map<string, string>;

Links part_links(const Package& pkg, const ZipReader& zip, const string& owner) {
    const size_t start = owner.rfind('/') + 1;
    auto rels = pkg.files.find(owner.substr(0, start) + "_rels/" + owner.substr(start) + ".rels");
    Links result;
    if (rels == pkg.files.end()) return result;
    for (auto rel : elements(rels->second, {"Relationship"})) {
        auto target = target_part(zip, owner, rel);
        if (!target.empty()) result.emplace(rel.attr("Id"), std::move(target));
    }
    return result;
}

string linked_part(const Element& node, const Links& links) {
    for (auto key : {"embed", "link", "id", "relid"}) {
        auto id = node.attribute(key, true);
        if (id.empty()) continue;
        auto it = links.find(decode(id));
        if (it != links.end()) return it->second;
    }
    return {};
}

// Keep all layout calculations in CSS pixels at 96 dpi. OOXML stores drawing
// coordinates in EMU, spreadsheet row heights and VML dimensions in points.
constexpr double emu_per_pixel = 9525.0;
constexpr double px_per_pt = 96.0 / 72.0;

double layout_number(string_view text, double fallback = 0) {
    if (text.empty()) return fallback;
    std::istringstream in{string(text)};
    in.imbue(std::locale::classic());
    double n;
    return (in >> n) && std::abs(n) <= 1.e12 ? n : fallback;
}

string layout_value(double n) {
    if (!std::isfinite(n)) return "0";
    auto scaled = std::llround(std::clamp(n, -1.e12, 1.e12) * 1000);
    if (scaled % 1000 == 0) return to_string(scaled / 1000);
    string digits = to_string(1000 + std::abs(scaled) % 1000).substr(1);
    while (digits.back() == '0') digits.pop_back();
    return (scaled < 0 ? "-" : "") + to_string(std::abs(scaled) / 1000) + "." + digits;
}

struct MediaRect {
    double x = 0, y = 0, w = 0, h = 0;
    bool valid() const { return w > 0 && h > 0; }
    string value() const {
        return layout_value(x) + " " + layout_value(y) + " " + layout_value(w) + " " + layout_value(h);
    }
};

MediaRect drawing_rect(const Element& xfrm) {
    auto off = first(xfrm.body, "off"), ext = first(xfrm.body, "ext");
    if (off.attribute("x").empty() || off.attribute("y").empty()) return {};
    return {layout_number(off.attribute("x")) / emu_per_pixel, layout_number(off.attribute("y")) / emu_per_pixel,
            layout_number(ext.attribute("cx")) / emu_per_pixel, layout_number(ext.attribute("cy")) / emu_per_pixel};
}

bool sheet_flag(const Element& e, string_view name, bool fallback = false) {
    auto val = e.attribute(name);
    return val.empty() ? fallback : val == "1" || val == "true";
}

struct SheetLayout {
    // One extra column edge per sheet is cheap. Keep rows sparse: an image
    // may be anchored far beyond the last non-empty row of an otherwise tiny sheet.
    vector<double> edges;
    std::map<int, double> row_deltas;
    double row_default = 0, width = 0, height = 0;
    bool gridlines, custom;

    SheetLayout(string_view source, const std::map<int, Element>& rows, int cols, int count) {
        gridlines = sheet_flag(first(source, "sheetView"), "showGridLines", true);
        auto format = first(source, "sheetFormatPr");
        // SpreadsheetML width includes padding. The standard 11pt Calibri
        // maximum digit advance is 7 pixels. Round the default to 8 px stops.
        auto column_px = [](double chars) {
            return std::floor((std::clamp(chars, 0., 255.) + 18. / 256.) * 7.);
        };
        auto base = std::clamp(layout_number(format.attribute("baseColWidth"), 8), 0., 255.);
        double standard = std::ceil((base * 7 + 5) / 8) * 8;
        if (!format.attribute("defaultColWidth").empty())
            standard = column_px(layout_number(format.attribute("defaultColWidth")));
        edges.assign(16385, standard);
        edges.front() = 0;
        auto columns = first(source, "cols");
        for (auto col : elements(columns.body, {"col"})) {
            int start = number(col.attribute("min")), end = std::min(16384, number(col.attribute("max"), start));
            if (!start || end < start) continue;
            auto chars = layout_number(col.attribute("width"), -1);
            double pixels = sheet_flag(col, "hidden") ? 0 : (chars < 0 ? standard : column_px(chars));
            std::fill(edges.begin() + start, edges.begin() + end + 1, pixels);
        }
        for (size_t i = 1; i < edges.size(); ++i) edges[i] += edges[i - 1];
        auto points = std::clamp(layout_number(format.attribute("defaultRowHeight"), 15), 0., 409.);
        row_default = sheet_flag(format, "zeroHeight") ? 0 : points * px_per_pt;
        custom = columns || !gridlines || row_default != 20 || standard != 64;
        double delta = 0;
        for (const auto& [index, row] : rows) {
            double h = sheet_flag(row, "hidden") ? 0 :
                std::clamp(layout_number(row.attribute("ht"), points), 0., 409.) * px_per_pt;
            if (h == row_default) continue;
            custom = true;
            delta += h - row_default;
            row_deltas.emplace(index, delta);
        }
        width = left(cols);
        height = top(count);
    }

    double left(int n) const { return edges[std::clamp(n, 0, 16384)]; }
    double top(int n) const {
        n = std::clamp(n, 0, 1048576);
        auto it = row_deltas.upper_bound(n);
        return n * row_default + (it == row_deltas.begin() ? 0 : std::prev(it)->second);
    }
    void include(MediaRect r) {
        width = std::max(width, r.x + r.w);
        height = std::max(height, r.y + r.h);
    }

    MediaRect anchor(const Element& e) const {
        auto point = [&](const Element& marker) {
            auto field = [&](string_view name) { return layout_number(first(marker.body, name).body); };
            return std::pair{left(static_cast<int>(std::clamp(field("col"), 0., 16384.))) + field("colOff") / emu_per_pixel,
                             top(static_cast<int>(std::clamp(field("row"), 0., 1048576.))) + field("rowOff") / emu_per_pixel};
        };
        auto from = first(e.body, "from"), to = first(e.body, "to"), pos = first(e.body, "pos");
        auto [x, y] = point(from);
        if (pos) {
            x = layout_number(pos.attribute("x")) / emu_per_pixel;
            y = layout_number(pos.attribute("y")) / emu_per_pixel;
        }
        if (from && to) {
            auto [right, bottom] = point(to);
            return {std::min(x, right), std::min(y, bottom), std::abs(right - x), std::abs(bottom - y)};
        }
        if (!from && !pos) return {};
        auto ext = first(e.body, "ext");
        return {x, y, layout_number(ext.attribute("cx")) / emu_per_pixel, layout_number(ext.attribute("cy")) / emu_per_pixel};
    }

    MediaRect vml(const Element& shape) const {
        string css = lower(shape.attr("style"));
        css.erase(std::remove_if(css.begin(), css.end(), [](unsigned char c) { return std::isspace(c); }), css.end());
        css.insert(0, ";");
        auto pixels = [&](const string& key, double fallback = 0.) {
            auto i = css.find(";" + key + ":");
            if (i == string::npos) return fallback;
            i += key.size() + 2;
            auto v = string_view(css).substr(i, css.find(';', i) - i);
            double n = layout_number(v);
            if (v.ends_with("pt")) return n * px_per_pt;
            if (v.ends_with("in")) return n * 96;
            if (v.ends_with("cm")) return n * 96 / 2.54;
            if (v.ends_with("mm")) return n * 96 / 25.4;
            return n;
        };
        MediaRect r{pixels("margin-left", pixels("left")), pixels("margin-top", pixels("top")),
                    pixels("width"), pixels("height")};
        auto values = first(shape.body, "Anchor").body;
        if (!values.empty()) {
            string fields(values);
            std::replace(fields.begin(), fields.end(), ',', ' ');
            std::istringstream in(fields);
            int col, row, dx, dy, end_col, end_row, end_dx, end_dy;
            if (in >> col >> dx >> row >> dy >> end_col >> end_dx >> end_row >> end_dy) {
                r.x = left(col) + dx;
                r.y = top(row) + dy;
                if (r.w <= 0) r.w = left(end_col) + end_dx - r.x;
                if (r.h <= 0) r.h = top(end_row) + end_dy - r.y;
            }
        }
        return r;
    }
};

struct MediaRef {
    string file, poster, ole_shape;
    int width = 0, height = 0;
    MediaRect rect;
    string_view source;
};

// The shape tree paints back to front. Both passes use spans into the same
// slide XML, so their byte offsets preserve order even inside nested groups.
string slide_layer(string_view slide, string_view node) {
    return " data-oaiof-z=\"" + to_string(node.data() - slide.data() + 1) + "\"";
}

void collect_slide_media(string_view body, const Links& links, vector<MediaRef>& refs);

void collect_objects(string_view body, const Links& links, vector<MediaRef>& refs,
                     const SheetLayout* sheet = nullptr, MediaRect anchor = {}) {
    for (auto node : elements(body, {"pic", "picture", "oleObj", "oleObject", "videoFile",
                                    "media", "blip", "imagedata"})) {
        MediaRef ref;
        ref.rect = anchor;
        ref.source = node.full;
        if (node.name == "pic" || node.name == "oleObj" || node.name == "oleObject") {
            // A video may have both a:videoFile/@r:link and p14:media/@r:embed
            // for the same payload. Its a:blip is the poster, not a second item.
            if (node.name != "pic") ref.file = linked_part(node, links);
            if (node.name == "oleObject") {
                ref.ole_shape = node.attr("shapeId");
                if (sheet) {
                    auto obj = first(node.body, "objectPr");
                    auto bounds = sheet->anchor(first(obj.body, "anchor"));
                    if (bounds.valid()) ref.rect = bounds;
                }
            }
            if (ref.file.empty()) ref.file = linked_part(first(node.body, "media"), links);
            if (ref.file.empty()) ref.file = linked_part(first(node.body, "videoFile"), links);
            ref.poster = linked_part(first(node.body, "blip"), links);
            if (ref.poster.empty()) ref.poster = linked_part(first(node.body, "objectPr"), links);
            if (ref.file.empty()) {
                ref.file = std::move(ref.poster);
                ref.poster.clear();
            }
            auto xf = first(node.body, "xfrm");
            if (!ref.rect.valid()) ref.rect = drawing_rect(xf);
            auto ext = first(xf.body, "ext");
            if (int cx = number(ext.attr("cx"), number(node.attr("imgW")))) ref.width = cx / 635;
            if (int cy = number(ext.attr("cy"), number(node.attr("imgH")))) ref.height = cy / 635;
        } else {
            ref.file = linked_part(node, links);
        }
        if (!ref.file.empty()) refs.push_back(std::move(ref));
    }
}

void collect_drawing(const Package& pkg, const ZipReader& zip, const string& path,
                     vector<MediaRef>& refs, bool legacy, const SheetLayout& sheet) {
    auto drawing = pkg.files.find(path);
    if (drawing == pkg.files.end()) return;
    auto links = part_links(pkg, zip, path);
    if (links.empty() && !legacy) return;
    if (legacy) {
        // Excel links the OLE object to its VML cover by shape ID, not by
        // image path. A different shape can use that same file independently.
        std::multimap<string, size_t> objects;
        for (size_t i = 0; i < refs.size(); ++i) {
            if (!refs[i].ole_shape.empty()) objects.emplace(refs[i].ole_shape, i);
        }
        for (auto shape : elements(drawing->second, {"shape"})) {
            auto id = shape.attribute("spid", true);
            if (id.empty()) id = shape.attribute("id");
            if (id.starts_with("_x0000_s")) id.remove_prefix(8);
            auto [begin, end] = objects.equal_range(string(id));
            auto bounds = sheet.vml(shape);
            if (begin == end) collect_objects(shape.body, links, refs, &sheet, bounds);
            for (auto object = begin; object != end; ++object) {
                auto& ref = refs[object->second];
                if (ref.poster.empty()) ref.poster = linked_part(first(shape.body, "imagedata"), links);
                if (!ref.rect.valid()) ref.rect = bounds;
            }
        }
        return;
    }
    auto anchors = elements(drawing->second, {"oneCellAnchor", "twoCellAnchor", "absoluteAnchor"});
    if (anchors.empty()) collect_objects(drawing->second, links, refs, &sheet);
    for (auto anchor : anchors) {
        auto bounds = sheet.anchor(anchor);
        // Some writers omit the zero origin but still supply an explicit extent.
        if (!bounds.valid() && anchor.name != "twoCellAnchor") {
            auto ext = first(anchor.body, "ext");
            bounds.w = layout_number(ext.attribute("cx")) / emu_per_pixel;
            bounds.h = layout_number(ext.attribute("cy")) / emu_per_pixel;
        }
        collect_objects(anchor.body, links, refs, &sheet, bounds);
    }
}

string preview_media(const Package& pkg, const ZipReader& zip, const string& owner, size_t& remaining,
                     SheetLayout* sheet = nullptr) {
    auto links = part_links(pkg, zip, owner);
    if (links.empty()) return {};
    const auto& body = pkg.files.at(owner);
    vector<MediaRef> refs;
    if (sheet) {
        collect_objects(body, links, refs, sheet);
        // Excel pictures live in their own drawing parts. Legacy VML often
        // repeats an OLE object's preview image from the worksheet.
        std::set<string> drawings;
        for (auto node : elements(body, {"drawing", "legacyDrawing", "legacyDrawingHF"})) {
            auto path = linked_part(node, links);
            if (!path.empty() && drawings.insert(path).second)
                collect_drawing(pkg, zip, path, refs, node.name == "legacyDrawing", *sheet);
        }
    } else {
        collect_slide_media(body, links, refs);
    }

    string result;
    std::set<std::pair<string, string>> shown;
    for (const auto& ref : refs) {
        auto bounds = ref.rect.valid() ? ref.rect.value() : string{};
        // An AlternateContent fallback can describe the same OLE shape
        // again using VML. Separate pictures may share bytes at different anchors.
        auto identity = ref.ole_shape.empty() ? bounds : "ole:" + ref.ole_shape;
        if (!shown.emplace(ref.file, identity).second) continue;
        EmbeddedMedia media, poster;
        read_package_media(zip, ref.file, media, remaining);
        bool has_poster = !ref.poster.empty() && ref.poster != ref.file &&
            read_package_media(zip, ref.poster, poster, remaining) && poster.mime.starts_with("image/");
        auto twips = [](double px) { return static_cast<int>(std::round(std::clamp(px * 15, 0., 2.e9))); };
        auto html = media_to_html(media, has_poster ? &poster : nullptr,
            bounds.empty() ? ref.width : twips(ref.rect.w), bounds.empty() ? ref.height : twips(ref.rect.h));
        string attrs;
        if (!bounds.empty()) {
            attrs = " data-oaiof-rect=\"" + bounds + "\"";
            if (sheet) sheet->include(ref.rect);
        }
        if (!sheet) attrs += slide_layer(body, ref.source);
        if (!attrs.empty()) html.insert(html.find('>'), attrs);
        result += html;
    }
    return result;
}

// Delimited text. Preserve empty cells, embedded newlines, and doubled quotes.
string read_delimited(const string& path, char sep) {
    std::ifstream in(file_path(path), std::ios::binary | std::ios::ate);
    if (!in || in.tellg() < 0 || in.tellg() > 128LL * 1024 * 1024) throw runtime_error("无法读取表格文件或文件过大");
    string data(static_cast<size_t>(in.tellg()), '\0');
    in.seekg(0);
    if (!in.read(data.data(), static_cast<std::streamsize>(data.size()))) throw runtime_error("读取表格文件失败");
    string result = R"(<section data-oaiof-sheet="Sheet1"><table>)";
    size_t count = 0, pos = data.starts_with("\xef\xbb\xbf") ? 3 : 0;
    do {
        result += "<tr>";
        bool more;
        do {
            if (++count > max_grid) throw runtime_error("表格超过可编辑的单元格数量");
            string cell;
            if (pos < data.size() && data[pos] == '"') {
                ++pos;
                bool closed = false;
                while (pos < data.size()) {
                    char c = data[pos++];
                    if (c == '"') {
                        if (pos == data.size() || data[pos] != '"') { closed = true; break; }
                        ++pos;
                    }
                    if (c == '\r' && pos < data.size() && data[pos] == '\n') continue;
                    cell += c;
                }
                if (!closed) throw runtime_error("表格包含未闭合的引号");
            } else {
                while (pos < data.size() && data[pos] != sep && data[pos] != '\r' && data[pos] != '\n') cell += data[pos++];
            }
            result += "<td>" + html_text(cell) + "</td>";
            more = pos < data.size() && data[pos] == sep;
            if (more) ++pos;
        } while (more);
        if (pos < data.size() && data[pos] != '\r' && data[pos] != '\n') throw runtime_error("表格分隔符无效");
        if (pos < data.size() && data[pos] == '\r') ++pos;
        if (pos < data.size() && data[pos] == '\n') ++pos;
        result += "</tr>";
    } while (pos < data.size());
    return result + "</table></section>";
}

vector<Element> table_rows(string_view html) {
    auto table = first(html, "table");
    return elements(table ? table.body : html, {"tr"});
}

// When converting a text document, use a single column and one row per
// paragraph. Keep the spans alive in the caller until serialization finishes.
string single_column(string_view html) {
    string rows;
    for (auto block : elements(html, {"p", "h1", "h2", "h3", "div", "li"}))
        rows += "<tr><td>" + string(block.body) + "</td></tr>";
    if (rows.empty()) rows = "<tr><td>" + string(html) + "</td></tr>";
    return "<table>" + rows + "</table>";
}

string delimited_text(string_view html, char sep) {
    string out, fallback;
    auto rows = table_rows(html);
    if (rows.empty()) {
        fallback = single_column(html);
        rows = table_rows(fallback);
    }
    for (const auto& row : rows) {
        bool first_cell = true;
        for (auto td : elements(row.body, {"td", "th"})) {
            if (!first_cell) out += sep;
            first_cell = false;
            string s = plain(td.body);
            bool quote = s.find(sep) != string::npos || s.find_first_of("\"\r\n") != string::npos;
            if (quote) out += '"';
            for (char c : s) {
                if (c == '"') out += '"';
                out += c;
            }
            if (quote) out += '"';
        }
        out += "\r\n";
    }
    return out;
}

string rgb(string value) {
    if (value.starts_with("rgb(") && value.ends_with(')')) {
        constexpr char hex[] = "0123456789ABCDEF";
        string color;
        size_t pos = 4;
        for (int i = 0; i < 3; ++i) {
            auto end = value.find(i == 2 ? ')' : ',', pos);
            if (end == string::npos) return {};
            int channel = number(value.substr(pos, end - pos), -1);
            if (channel < 0 || channel > 255) return {};
            color += hex[channel / 16];
            color += hex[channel % 16];
            pos = end + 1;
        }
        return color;
    }
    if (value.starts_with('#')) value.erase(0, 1);
    if (value.size() == 3) {
        string full;
        for (char ch : value) full.append(2, ch);
        value = std::move(full);
    }
    if (value.size() == 8) value.erase(0, 2);
    if (value.size() != 6) return {};
    for (auto& c : value) {
        if (!std::isxdigit(static_cast<unsigned char>(c))) return {};
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return value;
}

struct Style {
    bool bold = false, italic = false, underline = false;
    string fg, bg;
    string css() const {
        string text;
        if (bold) text += "font-weight:bold;";
        if (italic) text += "font-style:italic;";
        if (underline) text += "text-decoration:underline;";
        if (!fg.empty()) text += "color:#" + fg + ";";
        if (!bg.empty()) text += "background-color:#" + bg + ";";
        return text;
    }
    bool operator==(const Style&) const = default;
};

Style html_style(const Element& td) {
    Style style;
    string css = lower(td.attr("style"));
    if (auto span = first(td.body, "span")) css += ";" + lower(span.attr("style"));
    css.erase(std::remove_if(css.begin(), css.end(), [](unsigned char c) { return std::isspace(c); }), css.end());
    style.bold = td.name == "th" || first(td.body, "b") || first(td.body, "strong");
    style.italic = first(td.body, "i") || first(td.body, "em");
    style.underline = static_cast<bool>(first(td.body, "u"));
    if (auto font = first(td.body, "font")) style.fg = rgb(font.attr("color"));
    for (size_t i = 0; i < css.size();) {
        auto end = css.find(';', i);
        auto rule = css.substr(i, end - i);
        if (rule == "font-weight:bold" || rule == "font-weight:700") style.bold = true;
        if (rule == "font-style:italic") style.italic = true;
        if (rule == "text-decoration:underline") style.underline = true;
        if (rule.starts_with("background-color:")) style.bg = rgb(rule.substr(17));
        if (rule.starts_with("color:")) style.fg = rgb(rule.substr(6));
        if (end == string::npos) break;
        i = end + 1;
    }
    return style;
}

struct Styles {
    vector<Style> list;
    // Rendering hints are independent of editable font attributes. They
    // must not trigger a new style ID and discard the original number format.
    vector<string> layout_css;
    std::map<string, int> ids;
    int font_count = 0, fill_count = 0;
    string fonts, fills, xfs;

    explicit Styles(string_view source) {
        auto font_nodes = elements(first(source, "fonts").body, {"font"});
        auto fill_nodes = elements(first(source, "fills").body, {"fill"});
        font_count = static_cast<int>(font_nodes.size());
        fill_count = static_cast<int>(fill_nodes.size());
        for (auto xf : elements(first(source, "cellXfs").body, {"xf"})) {
            Style s;
            string css;
            auto font_id = number(xf.attr("fontId"));
            auto fill_id = number(xf.attr("fillId"));
            if (font_id < font_count) {
                auto body = font_nodes[font_id].body;
                auto enabled = [&](string_view prop) {
                    auto node = first(body, prop);
                    return node && node.attr("val") != "0" && node.attr("val") != "false";
                };
                s.bold = enabled("b");
                s.italic = enabled("i");
                s.underline = enabled("u");
                s.fg = rgb(first(body, "color").attr("rgb"));
                double size = layout_number(first(body, "sz").attribute("val"));
                if (size > 0 && size <= 409) css += "font-size:" + layout_value(size) + "pt;";
                auto family = first(body, "name").attr("val");
                if (!family.empty() && std::all_of(family.begin(), family.end(), [](unsigned char ch) {
                    return ch >= 128 || std::isalnum(ch) || ch == ' ' || ch == '-' || ch == '_';
                })) css += "font-family:'" + family + "',sans-serif;";
            }
            auto align = first(xf.body, "alignment");
            auto horizontal = align.attribute("horizontal");
            if (horizontal == "left" || horizontal == "center" || horizontal == "right" || horizontal == "justify")
                css += "text-align:" + string(horizontal) + ";";
            auto vertical = align.attribute("vertical");
            if (vertical == "center") css += "vertical-align:middle;";
            if (vertical == "top" || vertical == "bottom") css += "vertical-align:" + string(vertical) + ";";
            if (sheet_flag(align, "wrapText")) css += "white-space:pre-wrap;";
            layout_css.push_back(std::move(css));
            if (fill_id < fill_count) s.bg = rgb(first(fill_nodes[fill_id].body, "fgColor").attr("rgb"));
            ids.emplace(s.css(), static_cast<int>(list.size()));
            list.push_back(s);
        }
    }
    Style get(int id) const {
        return id >= 0 && id < static_cast<int>(list.size()) ? list[id] : Style{};
    }
    int index(const Style& style, int prev) {
        if (style == get(prev)) return prev;
        if (auto it = ids.find(style.css()); it != ids.end()) return it->second;
        int font = font_count++;
        fonts += "<font>";
        if (style.bold) fonts += "<b/>";
        if (style.italic) fonts += "<i/>";
        if (style.underline) fonts += "<u/>";
        if (!style.fg.empty()) fonts += "<color rgb=\"FF" + style.fg + "\"/>";
        fonts += R"(<sz val="11"/><name val="Calibri"/></font>)";
        int fill = 0;
        if (!style.bg.empty()) {
            fill = fill_count++;
            fills += R"(<fill><patternFill patternType="solid"><fgColor rgb="FF)" + style.bg + R"("/><bgColor indexed="64"/></patternFill></fill>)";
        }
        xfs += "<xf numFmtId=\"0\" fontId=\"" + to_string(font) + "\" fillId=\"" + to_string(fill) +
            "\" borderId=\"0\" xfId=\"0\" applyFont=\"1\" applyFill=\"1\"/>";
        ids[style.css()] = static_cast<int>(list.size());
        list.push_back(style);
        return static_cast<int>(list.size()) - 1;
    }
    void update(string& source) const {
        if (xfs.empty()) return;
        auto extend = [&](string_view block, const string& extra, int count) {
            if (extra.empty()) return;
            append_xml(source, block, extra);
            auto node = first(source, block);
            replace_span(source, node.open, with_attr(node, "count", to_string(count)));
        };
        extend("fonts", fonts, font_count);
        extend("fills", fills, fill_count);
        extend("cellXfs", xfs, static_cast<int>(list.size()));
    }
};

string initial_styles() {
    return xml + "<styleSheet xmlns=\"" + sheet_ns + R"(">
<fonts count="1"><font><sz val="11"/><name val="Calibri"/></font></fonts>
<fills count="2"><fill><patternFill patternType="none"/></fill><fill><patternFill patternType="gray125"/></fill></fills>
<borders count="1"><border><left/><right/><top/><bottom/><diagonal/></border></borders>
<cellStyleXfs count="1"><xf numFmtId="0" fontId="0" fillId="0" borderId="0"/></cellStyleXfs>
<cellXfs count="1"><xf numFmtId="0" fontId="0" fillId="0" borderId="0" xfId="0"/></cellXfs>
<cellStyles count="1"><cellStyle name="Normal" xfId="0" builtinId="0"/></cellStyles></styleSheet>)";
}

string cell_ref(int row, int col) {
    string ref;
    while (col > 0) {
        --col;
        ref.insert(ref.begin(), static_cast<char>('A' + col % 26));
        col /= 26;
    }
    return ref + to_string(row);
}

string all_text(string_view xml_text) {
    string out;
    for (auto t : elements(xml_text, {"t", "rPh"})) if (t.name == "t") out += decode(t.body);
    return out;
}

vector<string> shared_strings(const Package& book) {
    vector<string> values;
    auto it = book.files.find("xl/sharedStrings.xml");
    if (it != book.files.end()) {
        for (auto item : elements(it->second, {"si"})) values.push_back(all_text(item.body));
    }
    return values;
}

struct Cell {
    Element original;
    string type, text, formula;
    int style = 0;
};

struct Sheet {
    std::map<int, Element> rows;
    std::map<std::pair<int, int>, Cell> cells;
    int height = 1, width = 1;

    Sheet(string_view source, const vector<string>& strings) {
        auto data = first(source, "sheetData");
        if (!source.empty() && !data) throw runtime_error("仅支持含单元格的标准工作表");
        int r = 0;
        for (auto row : elements(data.body, {"row"})) {
            r = number(row.attr("r"), r + 1);
            if (r == 0 || r > 1048576) throw runtime_error("工作表行号超出范围");
            rows[r] = row;
            int col = 0;
            for (auto entry : elements(row.body, {"c"})) {
                auto ref = entry.attr("r");
                if (ref.empty()) ++col;
                else {
                    col = 0;
                    for (auto ch : ref) {
                        if (ch < 'A' || ch > 'Z') break;
                        col = col * 26 + ch - 'A' + 1;
                        if (col > 16384) throw runtime_error("工作表列号超出范围");
                    }
                }
                if (col <= 0) throw runtime_error("单元格地址无效");
                auto& cell = cells[{r, col}];
                cell.original = entry;
                cell.type = entry.attr("t");
                cell.style = number(entry.attr("s"));
                cell.formula = decode(first(entry.body, "f").body);
                cell.text = decode(first(entry.body, "v").body);
                if (cell.type == "s") {
                    int i = number(cell.text, -1);
                    if (i < 0 || i >= static_cast<int>(strings.size())) throw runtime_error("工作表共享字符串索引无效");
                    cell.text = strings[i];
                } else if (cell.type == "inlineStr") cell.text = all_text(entry.body);
                else if (cell.type == "b") cell.text = cell.text == "1" ? "TRUE" : "FALSE";
                if (cell.text.empty() && !cell.formula.empty()) cell.text = "=" + cell.formula;
                height = std::max(height, r);
                width = std::max(width, col);
                if (static_cast<size_t>(height) * width > max_grid) throw runtime_error("工作表范围超过可编辑的单元格数量");
            }
        }
    }

    string html(const string& name, const Styles& styles, const string& media, const SheetLayout& grid) const {
        bool positioned = grid.custom || media.find(" data-oaiof-rect=") != string::npos;
        string result = "<section data-oaiof-sheet=\"" + escape(name) + "\"";
        if (positioned) {
            result += " data-oaiof-grid-size=\"" + layout_value(grid.width) + " " + layout_value(grid.height)
                   + "\" data-oaiof-gridlines=\"" + (grid.gridlines ? "1" : "0") + "\">";
            // The editable range ends at the last actual cell. The section,
            // rather than extra rows/columns, provides space for distant media.
            result += "<table style=\"width:" + layout_value(grid.left(width)) +
                      "px;table-layout:fixed;border-collapse:collapse;\"><colgroup>";
            for (int c = 1; c <= width; ++c) {
                auto pixels = grid.left(c) - grid.left(c - 1);
                result += "<col style=\"width:" + layout_value(pixels) + "px;";
                if (!pixels) result += "display:none;";
                result += "\"/>";
            }
            result += "</colgroup>";
        } else result += "><table>";
        for (int r = 1; r <= height; ++r) {
            if (positioned) {
                auto pixels = grid.top(r) - grid.top(r - 1);
                result += "<tr style=\"height:" + layout_value(pixels) + "px;";
                if (pixels < .001) result += "display:none;";
                result += "\">";
            } else result += "<tr>";
            for (int c = 1; c <= width; ++c) {
                auto it = cells.find({r, c});
                bool hidden = positioned && grid.left(c) == grid.left(c - 1);
                if (it == cells.end()) {
                    result += hidden ? "<td style=\"display:none;\"></td>" : "<td></td>";
                    continue;
                }
                const auto& v = it->second;
                result += "<td";
                if (!v.formula.empty()) result += " data-oaiof-formula=\"" + escape(v.formula) + "\"";
                if (!v.type.empty()) result += " data-oaiof-type=\"" + escape(v.type) + "\"";
                auto css = styles.get(v.style).css();
                if (positioned && static_cast<size_t>(v.style) < styles.layout_css.size())
                    css += styles.layout_css[v.style];
                if (hidden) css += "display:none;";
                if (!css.empty()) result += " style=\"" + css + "\"";
                result += ">" + html_text(v.text) + "</td>";
            }
            result += "</tr>";
        }
        result += "</table>";
        result += media;
        result += "</section>";
        return result;
    }
};

bool numeric(string_view value) {
    if (value.empty()) return false;
    if (value.front() == '-') value.remove_prefix(1);
    if (value.empty()) return false;
    if (value[0] == '0' && value.size() > 1 && std::isdigit(static_cast<unsigned char>(value[1]))) return false;
    size_t i = 0, digits = 0;
    auto scan = [&] { while (i < value.size() && value[i] >= '0' && value[i] <= '9') { ++i; ++digits; } };
    scan();
    if (i < value.size() && value[i] == '.') { ++i; scan(); }
    if (!digits || digits > 15) return false;
    if (i < value.size() && (value[i] == 'E' || value[i] == 'e')) {
        ++i;
        if (i < value.size() && (value[i] == '-' || value[i] == '+')) ++i;
        digits = 0;
        scan();
    }
    return digits && i == value.size();
}

string write_cell(const Element& td, const string& ref, const Cell& old, Styles& styles) {
    string text = plain(td.body);
    string formula = td.attr("data-oaiof-formula");
    string type = td.attr("data-oaiof-type");
    auto format = html_style(td);
    // A hole in a sparse sheet has an empty HTML grid slot, not an OOXML
    // cell. Comparing it to a coloured default font would create a new style.
    if (!old.original && text.empty() && formula.empty() && format == Style{}) return {};
    int style = styles.index(format, old.style);
    if (old.original && style == old.style && old.text == text && old.formula == formula) return string(old.original.full);
    bool literal = type == "inlineStr" || type == "s" || type == "str";
    if (!literal && text.starts_with('=') && text.size() > 1) formula = text.substr(1);
    if (formula.starts_with('=')) formula.erase(0, 1);
    if (text.empty() && formula.empty() && style == 0) return {};
    string start = "<c r=\"" + ref + "\"";
    if (style) start += " s=\"" + to_string(style) + "\"";
    if (!formula.empty()) {
        string cache = numeric(text) ? "<v>" + text + "</v>" : "";
        return start + "><f>" + escape(formula) + "</f>" + cache + "</c>";
    }
    if (text.empty()) return start + "/>";
    if (type == "b" && (text == "TRUE" || text == "FALSE"))
        return start + " t=\"b\"><v>" + (text == "TRUE" ? "1" : "0") + "</v></c>";
    if (!literal && numeric(text)) return start + "><v>" + text + "</v></c>";
    return start + " t=\"inlineStr\"><is><t xml:space=\"preserve\">" + escape(text) + "</t></is></c>";
}

void write_sheet(string& source, string_view table, const vector<string>& strings, Styles& styles) {
    Sheet old(source, strings);
    string output;
    int row = 0, width = 1;
    bool changed = source.empty();
    auto rows = table_rows(table);
    for (auto tr : rows) {
        ++row;
        string cells;
        bool row_changed = false;
        int col = 0;
        auto columns = elements(tr.body, {"td", "th"});
        for (auto td : columns) {
            ++col;
            if (col > 16384 || static_cast<size_t>(row) * col > max_grid) throw runtime_error("工作表超过可编辑范围");
            auto it = old.cells.find({row, col});
            const Cell empty;
            auto ref = cell_ref(row, col);
            string cell = write_cell(td, ref, it == old.cells.end() ? empty : it->second, styles);
            if (cell.empty() && static_cast<size_t>(row) == rows.size() && static_cast<size_t>(col) == columns.size() &&
                (source.empty() || row > old.height || col > old.width))
                cell = "<c r=\"" + ref + "\"/>";
            if (it == old.cells.end() ? !cell.empty() : cell != it->second.original.full) row_changed = true;
            cells += cell;
        }
        auto last = old.cells.upper_bound({row, col});
        if (last != old.cells.end() && last->first.first == row)
            throw runtime_error("工作表中有单元格缺失，已取消保存");
        width = std::max(width, col);
        changed |= row_changed;
        if (!row_changed && old.rows.count(row)) output += old.rows.at(row).full;
        else if (old.rows.count(row)) {
            const auto& original = old.rows.at(row);
            auto extras = first(original.body, "extLst");
            if (extras) cells += extras.full;
            output += with_body(original, cells);
        }
        else if (!cells.empty()) output += "<row r=\"" + to_string(row) + "\">" + cells + "</row>";
    }
    if (!row || row < old.height || width < old.width) throw runtime_error("工作表数据不完整，已取消保存");
    if (!changed) return;
    for (auto it = old.rows.upper_bound(row); it != old.rows.end(); ++it) output += it->second.full;
    if (source.empty()) source = xml + "<worksheet xmlns=\"" + sheet_ns + "\"><sheetData/></worksheet>";
    auto data = first(source, "sheetData");
    replace_span(source, data.full, with_body(data, output));
    if (auto dim = first(source, "dimension")) replace_span(source, dim.open, with_attr(dim, "ref", "A1:" + cell_ref(row, width)));
}

vector<Element> sections(string_view html, string_view key) {
    vector<Element> out;
    for (auto section : elements(html, {"section"})) {
        if (section.attribute(key).data()) out.push_back(section);
    }
    return out;
}

void write_book(Package& book, const string& html) {
    if (!book.existing) book.files[book.main] = xml + "<workbook xmlns=\"" + sheet_ns +
        "\" xmlns:r=\"" + rel_ns + R"("><sheets/><calcPr fullCalcOnLoad="1"/></workbook>)";
    if (!book.files.count("xl/styles.xml")) {
        book.files["xl/styles.xml"] = initial_styles();
        book.add_relation("styles", "xl/styles.xml");
        book.register_part("xl/styles.xml", "spreadsheetml.styles");
    }
    Styles styles(book.files.at("xl/styles.xml"));
    auto strings = shared_strings(book);
    auto pages = sections(html, "data-oaiof-sheet");
    string fallback;
    if (pages.empty()) {
        if (book.existing) throw runtime_error("缺少源工作表，已取消保存");
        fallback = first(html, "table") ? html : single_column(html);
        pages.push_back({{}, {}, fallback, fallback});
    }
    if (pages.size() < book.parts.size()) throw runtime_error("工作表数量减少，已取消保存");
    std::map<string, bool> used;
    for (size_t i = 0; i < pages.size(); ++i) {
        string name = pages[i].attr("data-oaiof-sheet");
        if (name.empty()) name = "Sheet" + to_string(i + 1);
        if (used[lower(name)] || name.find_first_of("\\/:?*[]") != string::npos || utf8_to_wide(name).size() > 31)
            throw runtime_error("工作表重名或名称无效: " + name);
        used[lower(name)] = true;
        string path;
        if (i < book.parts.size()) {
            if (name != book.parts[i].name) throw runtime_error("源工作表名称或顺序发生变化，已取消保存");
            path = book.parts[i].path;
        } else {
            int n = static_cast<int>(i + 1);
            do { path = "xl/worksheets/sheet" + to_string(n++) + ".xml"; } while (book.files.count(path));
            auto rid = book.add_relation("worksheet", path);
            book.register_part(path, "spreadsheetml.worksheet");
            append_xml(book.files[book.main], "sheets", "<sheet name=\"" + escape(name) + "\" sheetId=\"" +
                to_string(++book.max_id) + "\" xmlns:r=\"" + rel_ns + "\" r:id=\"" + rid + "\"/>");
        }
        write_sheet(book.files[path], pages[i].body, strings, styles);
    }
    styles.update(book.files.at("xl/styles.xml"));
    auto& workbook = book.files.at(book.main);
    if (auto calc = first(workbook, "calcPr")) replace_span(workbook, calc.open, with_attr(calc, "fullCalcOnLoad", "1"));
}

// Minimal widescreen presentation with a shared blank layout, master, and
// theme. Existing presentations keep their original layout and media parts.
string theme_xml() {
    string theme = xml + "<a:theme xmlns:a=\"" + draw_ns + R"(" name="Oaiof"><a:themeElements>
<a:clrScheme name="Oaiof">
<a:dk1><a:sysClr val="windowText" lastClr="000000"/></a:dk1><a:lt1><a:sysClr val="window" lastClr="FFFFFF"/></a:lt1>
<a:dk2><a:srgbClr val="17365D"/></a:dk2><a:lt2><a:srgbClr val="EEF4F8"/></a:lt2>
<a:accent1><a:srgbClr val="2F75B5"/></a:accent1><a:accent2><a:srgbClr val="ED7D31"/></a:accent2>
<a:accent3><a:srgbClr val="808080"/></a:accent3><a:accent4><a:srgbClr val="FFC000"/></a:accent4>
<a:accent5><a:srgbClr val="5B9BD5"/></a:accent5><a:accent6><a:srgbClr val="70AD47"/></a:accent6>
<a:hlink><a:srgbClr val="0563C1"/></a:hlink><a:folHlink><a:srgbClr val="954F72"/></a:folHlink>
</a:clrScheme>
<a:fontScheme name="Oaiof">
<a:majorFont><a:latin typeface="Calibri"/><a:ea typeface="Microsoft YaHei"/><a:cs typeface="Arial"/></a:majorFont>
<a:minorFont><a:latin typeface="Calibri"/><a:ea typeface="Microsoft YaHei"/><a:cs typeface="Arial"/></a:minorFont>
</a:fontScheme>
<a:fmtScheme name="Oaiof"><a:fillStyleLst>)";
    const string fill = R"(<a:solidFill><a:schemeClr val="phClr"/></a:solidFill>)";
    theme += fill + fill + fill + "</a:fillStyleLst><a:lnStyleLst>";
    for (int width : {6350, 12700, 19050})
        theme += "<a:ln w=\"" + to_string(width) + "\">" + fill + R"(<a:prstDash val="solid"/></a:ln>)";
    theme += "</a:lnStyleLst><a:effectStyleLst>";
    for (int i = 0; i < 3; ++i) theme += "<a:effectStyle><a:effectLst/></a:effectStyle>";
    return theme + "</a:effectStyleLst><a:bgFillStyleLst>" + fill + fill + fill +
        "</a:bgFillStyleLst></a:fmtScheme></a:themeElements></a:theme>";
}

const string namespaces = " xmlns:a=\"" + draw_ns + "\" xmlns:p=\"" + slide_ns + "\" xmlns:r=\"" + rel_ns + "\"";
const string group_xml = R"(<p:nvGrpSpPr><p:cNvPr id="1" name=""/><p:cNvGrpSpPr/><p:nvPr/></p:nvGrpSpPr><p:grpSpPr/>)";

void init_deck(Package& deck) {
    auto master = deck.add_relation("slideMaster", "ppt/slideMasters/slideMaster1.xml");
    deck.files[deck.main] = xml + "<p:presentation" + namespaces +
        "><p:sldMasterIdLst><p:sldMasterId id=\"2147483648\" r:id=\"" + master +
        R"("/></p:sldMasterIdLst><p:sldIdLst/><p:sldSz cx="12192000" cy="6858000"/><p:notesSz cx="6858000" cy="9144000"/></p:presentation>)";
    auto tree = "<p:cSld><p:spTree>" + group_xml + "</p:spTree></p:cSld>";
    deck.files["ppt/slideMasters/slideMaster1.xml"] = xml + "<p:sldMaster" + namespaces + ">" + tree +
        R"(<p:clrMap bg1="lt1" tx1="dk1" bg2="lt2" tx2="dk2" accent1="accent1" accent2="accent2" accent3="accent3" accent4="accent4" accent5="accent5" accent6="accent6" hlink="hlink" folHlink="folHlink"/>
<p:sldLayoutIdLst><p:sldLayoutId id="2147483649" r:id="rId1"/></p:sldLayoutIdLst>
<p:txStyles><p:titleStyle/><p:bodyStyle/><p:otherStyle/></p:txStyles></p:sldMaster>)";
    deck.files["ppt/slideMasters/_rels/slideMaster1.xml.rels"] = relationships(
        relationship("rId1", "slideLayout", "../slideLayouts/slideLayout1.xml") +
        relationship("rId2", "theme", "../theme/theme1.xml"));
    deck.files["ppt/slideLayouts/slideLayout1.xml"] = xml + "<p:sldLayout" + namespaces +
        " type=\"blank\" preserve=\"1\">" + tree + "<p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr></p:sldLayout>";
    deck.files["ppt/slideLayouts/_rels/slideLayout1.xml.rels"] = relationships(
        relationship("rId1", "slideMaster", "../slideMasters/slideMaster1.xml"));
    deck.files["ppt/theme/theme1.xml"] = theme_xml();
    deck.register_part("ppt/slideMasters/slideMaster1.xml", "presentationml.slideMaster");
    deck.register_part("ppt/slideLayouts/slideLayout1.xml", "presentationml.slideLayout");
    deck.register_part("ppt/theme/theme1.xml", "theme");
}

string paragraph_text(string_view paragraph) {
    string text;
    for (auto e : elements(paragraph, {"t", "br"})) text += e.name == "br" ? "\n" : decode(e.body);
    return text;
}

string slide_text(string_view body) {
    string result;
    bool started = false;
    for (auto p : elements(body, {"p"})) {
        if (started) result += '\n';
        result += paragraph_text(p.body);
        started = true;
    }
    return result;
}

// Group children use a local coordinate system. Apply the very same mapping to
// pictures and text, including nested groups with a nonzero child origin.
struct SlideGroup {
    double x = 0, y = 0, sx = 1, sy = 1;

    MediaRect map(MediaRect r) const {
        if (!r.valid() || sx <= 0 || sy <= 0) return {};
        return {x + r.x * sx, y + r.y * sy, r.w * sx, r.h * sy};
    }

    SlideGroup child(const Element& group) const {
        auto xf = first(first(group.body, "grpSpPr").body, "xfrm");
        auto frame = map(drawing_rect(xf));
        auto origin = first(xf.body, "chOff"), extent = first(xf.body, "chExt");
        double w = layout_number(extent.attribute("cx")) / emu_per_pixel;
        double h = layout_number(extent.attribute("cy")) / emu_per_pixel;
        if (!frame.valid() || w <= 0 || h <= 0) return {0, 0, 0, 0};
        double dx = frame.w / w, dy = frame.h / h;
        return {frame.x - dx * layout_number(origin.attribute("x")) / emu_per_pixel,
                frame.y - dy * layout_number(origin.attribute("y")) / emu_per_pixel, dx, dy};
    }
};

template<class Visit>
void slide_segments(string_view body, const Visit& visit, SlideGroup group = {}, int depth = 0) {
    if (depth >= 16) {
        visit(body, SlideGroup{0, 0, 0, 0});
        return;
    }
    for (auto child : elements(body, {"grpSp"})) {
        size_t start = child.full.data() - body.data();
        visit(body.substr(0, start), group);
        slide_segments(child.body, visit, group.child(child), depth + 1);
        body.remove_prefix(start + child.full.size());
    }
    visit(body, group);
}

void collect_slide_media(string_view body, const Links& links, vector<MediaRef>& refs) {
    slide_segments(body, [&](string_view segment, const SlideGroup& group) {
        size_t begin = refs.size();
        collect_objects(segment, links, refs);
        for (size_t i = begin; i < refs.size(); ++i) refs[i].rect = group.map(refs[i].rect);
    });
}

// PowerPoint commonly leaves placeholder geometry on the layout and uses
// scheme colours from the related master/theme, not necessarily theme1.xml.
struct SlideDesign {
    string_view slide;
    Element palette, color_map, fonts, styles;
    vector<Element> layout_boxes, master_boxes;
    string background;

    SlideDesign(const Package& deck, const ZipReader& zip, string owner) : slide(deck.files.at(owner)) {
        auto related = [&](string_view dir) -> string_view {
            if (owner.empty()) return {};
            for (const auto& [id, path] : part_links(deck, zip, owner)) {
                if (path.starts_with(dir) && deck.files.count(path)) {
                    owner = path;
                    return deck.files.at(path);
                }
            }
            owner.clear();
            return {};
        };
        auto layout = related("ppt/slideLayouts/");
        auto master = related("ppt/slideMasters/");
        auto theme = related("ppt/theme/");
        palette = first(theme, "clrScheme");
        fonts = first(theme, "fontScheme");
        styles = first(master, "txStyles");
        layout_boxes = elements(layout, {"sp"});
        master_boxes = elements(master, {"sp"});
        color_map = first(slide, "overrideClrMapping");
        if (!color_map) color_map = first(layout, "overrideClrMapping");
        if (!color_map) color_map = first(master, "clrMap");
        for (auto sheet : {slide, layout, master}) {
            if (auto bg = first(sheet, "bg")) {
                auto fill = first(bg.body, "solidFill");
                background = color(fill ? fill : first(bg.body, "bgRef"));
                break;
            }
        }
    }

    string color(Element fill) const {
        if (auto scheme = first(fill.body, "schemeClr")) {
            auto key = scheme.attribute("val");
            auto mapped = color_map.attribute(key);
            if (!mapped.empty()) key = mapped;
            else if (key == "bg1") key = "lt1";
            else if (key == "tx1") key = "dk1";
            fill = first(palette.body, key);
        }
        if (auto srgb = first(fill.body, "srgbClr")) return rgb(srgb.attr("val"));
        return rgb(first(fill.body, "sysClr").attr("lastClr"));
    }

    MediaRect rect(const Element& shape) const {
        auto geometry = [](const Element& sp) {
            return drawing_rect(first(first(sp.body, "spPr").body, "xfrm"));
        };
        auto bounds = geometry(shape);
        auto ph = first(shape.body, "ph");
        if (bounds.valid() || !ph) return bounds;
        auto type = ph.attribute("type");
        for (auto box : layout_boxes) {
            auto match = first(box.body, "ph");
            if (!match || number(match.attribute("idx")) != number(ph.attribute("idx"))) continue;
            if (auto r = geometry(box); r.valid()) return r;
            if (!match.attribute("type").empty()) type = match.attribute("type");
            break;
        }
        if (type == "ctrTitle") type = "title";
        if (type.empty() || type == "obj" || type == "subTitle") type = "body";
        for (auto box : master_boxes) {
            if (first(box.body, "ph").attribute("type") == type) return geometry(box);
        }
        return {};
    }
};

struct SlideFont {
    int size = 1800;
    bool bold = false, italic = false, underline = false;
    string color, latin, east_asian;

    void apply(const Element& props, const SlideDesign& design) {
        if (!props) return;
        size = std::clamp(number(props.attribute("sz"), size), 100, 400000);
        auto flag = [&](string_view key, bool& value) {
            auto attr = props.attribute(key);
            if (!attr.empty()) value = attr == "1" || attr == "true" || attr == "on";
        };
        flag("b", bold);
        flag("i", italic);
        if (auto u = props.attribute("u"); !u.empty()) underline = u != "none";
        auto fg = design.color(first(props.body, "solidFill"));
        if (!fg.empty()) color = fg;
        auto face = [&](string_view key, string& value) {
            auto name = first(props.body, key).attr("typeface");
            if (name.starts_with("+mj") || name.starts_with("+mn")) {
                auto scheme = first(design.fonts.body, name.starts_with("+mj") ? "majorFont" : "minorFont");
                name = first(scheme.body, key).attr("typeface");
            }
            if (!name.empty() && name.size() <= 128 && name.find_first_of("'\"\\\r\n;{}<>") == string::npos)
                value = name;
        };
        face("latin", latin);
        face("ea", east_asian);
    }

    string css(double scale) const {
        string result = "font-size:" + layout_value(size * px_per_pt * scale / 100) + "px;";
        result += bold ? "font-weight:bold;" : "font-weight:normal;";
        if (italic) result += "font-style:italic;";
        if (underline) result += "text-decoration:underline;";
        if (!color.empty()) result += "color:#" + color + ";";
        if (!latin.empty() || !east_asian.empty()) {
            result += "font-family:";
            if (!latin.empty()) result += "'" + latin + "',";
            if (!east_asian.empty() && east_asian != latin) result += "'" + east_asian + "',";
            result += "sans-serif;";
        }
        return result;
    }
};

string slide_box(const SlideDesign& design, const Element& shape, const Element& tx,
                 const SlideGroup& group, int index) {
    const string tag = index == 0 ? "h2" : "p";
    string start = "<" + tag + " data-oaiof-shape=\"" + to_string(index) + "\"";
    const string end = "</" + tag + ">";
    auto rect = group.map(design.rect(shape));
    if (rect.valid()) start += " data-oaiof-rect=\"" + rect.value() + "\"";
    start += slide_layer(design.slide, tx.full);
    if (!rect.valid()) return start + ">" + html_text(slide_text(tx.body)) + end;

    auto body = first(tx.body, "bodyPr");
    auto inset = [&](string_view side, double fallback, double scale) {
        return layout_value(layout_number(body.attribute(side), fallback) * scale / emu_per_pixel) + "px";
    };
    string css = "box-sizing:border-box;margin:0;line-height:1.2;padding:" +
        inset("tIns", 45720, group.sy) + " " + inset("rIns", 91440, group.sx) + " " +
        inset("bIns", 45720, group.sy) + " " + inset("lIns", 91440, group.sx) + ";";
    css += body.attribute("wrap") == "none" ? "white-space:pre;" : "white-space:pre-wrap;";
    auto anchor = body.attribute("anchor");
    css += anchor == "ctr" ? "align-content:center;" : anchor == "b" ? "align-content:end;" : "align-content:start;";
    auto sp = first(shape.body, "spPr");
    for (auto fill : elements(sp.body, {"solidFill", "ln"})) {
        if (fill.name == "solidFill") {
            auto color = design.color(fill);
            if (!color.empty()) css += "background-color:#" + color + ";";
        }
        break;
    }
    auto ph = first(shape.body, "ph");
    auto type = ph.attribute("type");
    auto base = first(design.styles.body, type == "title" || type == "ctrTitle" ? "titleStyle" :
                      ph ? "bodyStyle" : "otherStyle");
    auto list = first(tx.body, "lstStyle");
    auto fit = first(body.body, "normAutofit");
    double scale = group.sy * std::clamp(number(fit.attribute("fontScale"), 100000), 1000, 100000) / 100000;
    string text, font_css;
    bool started = false, mixed = false;
    auto span = [](const string& style, const string& value) {
        return "<span style=\"" + escape(style) + "\">" + value + "</span>";
    };
    for (auto p : elements(tx.body, {"p"})) {
        auto props = first(p.body, "pPr");
        auto key = "lvl" + to_string(1 + std::min(8, number(props.attribute("lvl")))) + "pPr";
        auto inherited = first(base.body, key), local = first(list.body, key);
        if (started) text += "<br>";
        else {
            auto align = props.attribute("algn");
            if (align.empty()) align = local.attribute("algn");
            if (align.empty()) align = inherited.attribute("algn");
            css += align == "ctr" ? "text-align:center;" : align == "r" ? "text-align:right;" :
                   align == "just" || align == "dist" ? "text-align:justify;" : "text-align:left;";
        }
        started = true;
        SlideFont defaults;
        for (auto level : {inherited, local, props}) defaults.apply(first(level.body, "defRPr"), design);
        for (auto run : elements(p.body, {"r", "fld", "br", "t"})) {
            if (run.name == "br") { text += "<br>"; continue; }
            auto font = defaults;
            font.apply(first(run.body, "rPr"), design);
            string style = font.css(scale);
            auto value = html_text(run.name == "t" ? decode(run.body) : paragraph_text(run.body));
            if (font_css.empty()) font_css = style;
            // A first run with a colour or underline must not style its siblings.
            // Keep single-style text directly editable without extra spans.
            if (!mixed && style != font_css) {
                text = span(font_css, text);
                mixed = true;
            }
            if (mixed) text += span(style, value);
            else text += value;
        }
    }
    if (!mixed) css += font_css;
    return start + " style=\"" + escape(css) + "\">" + text + end;
}

string slide_html(const Package& deck, const ZipReader& zip, const string& path,
                  const string& size, size_t order, const string& media) {
    const auto& slide = deck.files.at(path);
    if (!first(slide, "spTree")) throw runtime_error("幻灯片没有可识别的形状树");
    SlideDesign design(deck, zip, path);
    string html = "<section data-oaiof-slide=\"" + to_string(order) + "\"";
    if (!size.empty()) html += " data-oaiof-slide-size=\"" + size + "\"";
    if (!design.background.empty()) html += " style=\"background-color:#" + design.background + ";\"";
    html += ">";
    int n = 0;
    // write_slide indexes all txBody nodes, including table cells and other
    // non-shape text. Keep that order even when geometry cannot be resolved.
    slide_segments(slide, [&](string_view segment, const SlideGroup& group) {
        for (auto item : elements(segment, {"sp", "txBody"})) {
            if (item.name == "txBody") html += slide_box(design, {}, item, group, n++);
            else for (auto tx : elements(item.body, {"txBody"}))
                html += slide_box(design, item, tx, group, n++);
        }
    });
    if (!n && (size.empty() || media.find(" data-oaiof-rect=") == string::npos)) html += "<p><br></p>";
    html += media;
    html += "</section>";
    return html;
}

string new_paragraph(string_view line, bool heading) {
    string formatting = heading ? R"(<a:rPr sz="3200" b="1"/>)" : R"(<a:rPr sz="2000"/>)";
    return "<a:p><a:r>" + formatting + "<a:t>" + escape(line) + "</a:t></a:r></a:p>";
}

string paragraphs(const string& text, bool heading, string_view old_body = {}) {
    auto old = elements(old_body, {"p"});
    size_t pos = 0, index = 0;
    string result;
    do {
        auto end = text.find('\n', pos);
        auto line = text.substr(pos, end - pos);
        if (index < old.size()) {
            auto para = old[index];
            if (paragraph_text(para.body) == line) result += para.full;
            else {
                auto props = first(para.body, "pPr");
                auto run = first(para.body, "rPr");
                auto suffix = first(para.body, "endParaRPr");
                string content = string(props.full) + "<a:r>" + string(run.full) + "<a:t>" + escape(line) +
                    "</a:t></a:r>" + string(suffix.full);
                result += with_body(para, content);
            }
        } else result += new_paragraph(line, heading);
        ++index;
        if (end == string::npos) break;
        pos = end + 1;
    } while (pos <= text.size());
    return result;
}

string edit_body(const Element& body, const string& text) {
    if (text == slide_text(body.body)) return string(body.full);
    auto old = elements(body.body, {"p"});
    string content(body.body);
    string replacement = paragraphs(text, false, body.body);
    if (old.empty()) content += replacement;
    else {
        auto begin = old.front().full.data();
        auto end = old.back().full.data() + old.back().full.size();
        content.replace(begin - body.body.data(), end - begin, replacement);
    }
    auto out = with_body(body, content);
    if (!body.attribute("xmlns:a").data()) out.insert(body.open.find_first_of(" \t\r\n/>"), " xmlns:a=\"" + draw_ns + "\"");
    return out;
}

string make_shape(int id, const string& text, bool heading, int top, int height, int width) {
    return "<p:sp xmlns:p=\"" + slide_ns + "\" xmlns:a=\"" + draw_ns + "\"><p:nvSpPr><p:cNvPr id=\"" +
        to_string(id) + "\" name=\"Text " + to_string(id) + R"("/><p:cNvSpPr txBox="1"/><p:nvPr/></p:nvSpPr>
<p:spPr><a:xfrm><a:off x="457200" y=")" + to_string(top) + "\"/><a:ext cx=\"" + to_string(width - 914400) +
        "\" cy=\"" + to_string(height) + R"("/></a:xfrm><a:prstGeom prst="rect"><a:avLst/></a:prstGeom><a:noFill/></p:spPr>
<p:txBody><a:bodyPr wrap="square"><a:normAutofit/></a:bodyPr><a:lstStyle/>)" + paragraphs(text, heading) + "</p:txBody></p:sp>";
}

struct TextBox {
    int index = -1;
    bool heading = false;
    string text;
};

using Slide = vector<TextBox>;

vector<Slide> parse_slides(const string& html) {
    vector<Slide> slides;
    auto pages = sections(html, "data-oaiof-slide");
    auto read = [&](string_view body, bool split) {
        slides.emplace_back();
        bool preview = false;
        for (auto item : elements(body, {"h1", "h2", "h3", "p", "div", "li", "tr", "figure"})) {
            if (item.name == "figure" && item.attribute("data-oaiof-media").data()) {
                preview = true;
                continue;
            }
            if (split && item.name == "h1" && !slides.back().empty()) slides.emplace_back();
            string text;
            if (item.name == "tr") {
                for (auto td : elements(item.body, {"td", "th"})) {
                    if (!text.empty()) text += "\t";
                    text += plain(td.body);
                }
            } else text = plain(item.body);
            slides.back().push_back({number(item.attr("data-oaiof-shape"), -1), item.name.starts_with('h'), text});
        }
        if (slides.back().empty() && !preview) slides.back().push_back({-1, false, plain(body)});
    };
    if (pages.empty()) read(html, true);
    else for (const auto& page : pages) read(page.body, false);
    return slides;
}

void write_slide(string& source, const Slide& boxes, int width, int height) {
    bool created = source.empty();
    if (created) source = xml + "<p:sld" + namespaces + "><p:cSld><p:spTree>" + group_xml +
        "</p:spTree></p:cSld><p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr></p:sld>";
    auto bodies = elements(source, {"txBody"});
    // The empty paragraph shown on image-only slides is an editing placeholder.
    if (!created && bodies.empty() && boxes.size() == 1 && boxes.front().text.empty()) return;
    vector<const TextBox*> updates(bodies.size(), nullptr);
    vector<const TextBox*> added;
    for (size_t i = 0; i < boxes.size(); ++i) {
        const auto& box = boxes[i];
        // The editor still holds the initial markup after saving a new slide.
        // Match its unnumbered text boxes by order on subsequent saves.
        int index = box.index < 0 && i < bodies.size() ? static_cast<int>(i) : box.index;
        if (created || index < 0) {
            added.push_back(&box);
        } else {
            if (static_cast<size_t>(index) >= bodies.size() || updates[index])
                throw runtime_error("幻灯片文本框与源文件不匹配");
            updates[index] = &box;
        }
    }
    // Leave non-text shapes, animations and slide-specific parts untouched.
    string output;
    size_t tail = 0;
    for (size_t i = 0; i < bodies.size(); ++i) {
        auto& body = bodies[i];
        if (!updates[i]) throw runtime_error("幻灯片文本框缺失，已取消保存");
        auto offset = static_cast<size_t>(body.full.data() - source.data());
        output.append(source, tail, offset - tail);
        output += edit_body(body, updates[i]->text);
        tail = offset + body.full.size();
    }
    output.append(source, tail);
    source = std::move(output);
    if (added.empty()) return;
    int last_id = 1;
    for (auto node : elements(source, {"cNvPr"})) last_id = std::max(last_id, number(node.attr("id")));
    int offset = bodies.empty() ? 342900 : height / 2;
    int slot = std::max(1, (height - offset - 228600) / static_cast<int>(added.size()));
    string shapes;
    for (auto box : added) {
        shapes += make_shape(++last_id, box->text, box->heading, offset, slot, width);
        offset += slot;
    }
    append_xml(source, "spTree", shapes);
}

void write_deck(Package& deck, const string& html) {
    if (!deck.existing) init_deck(deck);
    auto pages = parse_slides(html);
    if (pages.size() < deck.parts.size()) throw runtime_error("幻灯片数量减少，已取消保存");
    auto& main = deck.files.at(deck.main);
    auto size = first(main, "sldSz");
    int width = number(size.attr("cx"), 12192000);
    int height = number(size.attr("cy"), 6858000);
    for (size_t i = 0; i < pages.size(); ++i) {
        string path;
        if (i < deck.parts.size()) path = deck.parts[i].path;
        else {
            int n = static_cast<int>(i + 1);
            string name;
            do {
                name = "slide" + to_string(n++) + ".xml";
                path = "ppt/slides/" + name;
            } while (deck.files.count(path));
            string layout;
            for (const auto& item : deck.files) {
                if (item.first.starts_with("ppt/slideLayouts/slideLayout") && item.first.ends_with(".xml")) {
                    layout = "../" + item.first.substr(4);
                    if (first(item.second, "sldLayout").attr("type") == "blank") break;
                }
            }
            if (layout.empty()) throw runtime_error("演示文稿缺少可用的版式");
            deck.files["ppt/slides/_rels/" + name + ".rels"] = relationships(relationship("rId1", "slideLayout", layout));
            deck.register_part(path, "presentationml.slide");
            auto id = deck.add_relation("slide", path);
            append_xml(main, "sldIdLst", "<p:sldId xmlns:p=\"" + slide_ns + "\" xmlns:r=\"" + rel_ns +
                "\" id=\"" + to_string(++deck.max_id) + "\" r:id=\"" + id + "\"/>");
        }
        write_slide(deck.files[path], pages[i], width, height);
    }
}

} // namespace

bool office_to_html(const string& path, string& html, string* error) {
    html.clear();
    try {
        auto ext = extension(path);
        ZipReader zip;
        size_t remaining = media_preview_budget;
        if (ext == ".csv" || ext == ".tsv") html = read_delimited(path, ext == ".csv" ? ',' : '\t');
        else if (ext == ".xlsx") {
            Package book(path, false, &zip);
            Styles styles(book.files["xl/styles.xml"]);
            auto strings = shared_strings(book);
            for (auto& part : book.parts) {
                auto& source = book.files.at(part.path);
                Sheet sheet(source, strings);
                SheetLayout grid(source, sheet.rows, sheet.width, sheet.height);
                auto media = preview_media(book, zip, part.path, remaining, &grid);
                html += sheet.html(part.name, styles, media, grid);
            }
        } else if (ext == ".pptx") {
            Package deck(path, true, &zip);
            auto dimensions = first(deck.files.at(deck.main), "sldSz");
            double w = number(dimensions.attribute("cx")) / emu_per_pixel;
            double h = number(dimensions.attribute("cy")) / emu_per_pixel;
            string size = w > 0 && h > 0 ? layout_value(w) + " " + layout_value(h) : "";
            size_t order = 0;
            for (auto& part : deck.parts) {
                auto media = preview_media(deck, zip, part.path, remaining);
                html += slide_html(deck, zip, part.path, size, ++order, media);
            }
        } else throw runtime_error("不支持的表格或演示文稿格式");
        return true;
    } catch (const std::exception& ex) {
        html.clear();
        if (error) *error = ex.what();
        return false;
    }
}

bool office_from_html(const string& html, const string& source_path, const string& dst_path, string* error) {
    try {
        auto ext = extension(dst_path);
        auto source = extension(source_path) == ext ? source_path : "";
        if (ext == ".csv" || ext == ".tsv") {
            auto data = delimited_text(html, ext == ".csv" ? ',' : '\t');
            auto path = file_path(dst_path);
            if (path.has_parent_path()) fs::create_directories(path.parent_path());
            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            out.write(data.data(), static_cast<std::streamsize>(data.size()));
            out.close();
            if (!out) throw runtime_error("保存表格文件失败");
        } else if (ext == ".xlsx") {
            Package book(source, false);
            write_book(book, html);
            book.save(dst_path);
        } else if (ext == ".pptx") {
            Package deck(source, true);
            write_deck(deck, html);
            deck.save(dst_path);
        } else throw runtime_error("不支持的表格或演示文稿格式");
        return true;
    } catch (const std::exception& ex) {
        if (error) *error = ex.what();
        return false;
    }
}

} // namespace oaiof
