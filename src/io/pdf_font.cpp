#include "io/pdf_font.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <stdexcept>

namespace oaiof {
namespace {

using View = std::string_view;
using Tables = std::map<std::string, std::string>;

void check(bool ok) {
    if (!ok) throw std::runtime_error("无效或不受支持的 TrueType 字体");
}

View slice(View bytes, size_t at, size_t length) {
    check(at <= bytes.size() && length <= bytes.size() - at);
    return bytes.substr(at, length);
}

uint16_t u16(View data, size_t at) {
    auto v = slice(data, at, 2);
    return static_cast<uint16_t>((uint8_t(v[0]) << 8) | uint8_t(v[1]));
}

uint32_t u32(View data, size_t at) {
    return (uint32_t(u16(data, at)) << 16) | u16(data, at + 2);
}

void put16(std::string& out, size_t at, uint32_t n) {
    out.at(at) = char(n >> 8);
    out.at(at + 1) = char(n);
}

void put32(std::string& out, size_t at, uint32_t n) {
    put16(out, at, n >> 16);
    put16(out, at + 2, n);
}

void add16(std::string& out, uint32_t n) {
    out.push_back(char(n >> 8));
    out.push_back(char(n));
}

void add32(std::string& out, uint32_t n) {
    add16(out, n >> 16);
    add16(out, n);
}

// Both the sfnt directory and format 4 use a power-of-two search header.
void search_header(std::string& out, uint32_t count, uint32_t stride) {
    uint32_t power = 1, exponent = 0;
    while (power * 2 <= count) { power *= 2; ++exponent; }
    add16(out, power * stride);
    add16(out, exponent);
    add16(out, (count - power) * stride);
}

struct UnicodeMap {
    View bmp, full;

    explicit UnicodeMap(View cmap) {
        for (size_t i = 0; i < u16(cmap, 2); ++i) {
            const size_t record = 4 + i * 8;
            auto platform = u16(cmap, record);
            auto encoding = u16(cmap, record + 2);
            if (platform != 0 && !(platform == 3 && (encoding == 1 || encoding == 10))) continue;
            const size_t pos = u32(cmap, record + 4);
            auto format = u16(cmap, pos);
            if (format == 4) bmp = slice(cmap, pos, u16(cmap, pos + 2));
            if (format == 12) full = slice(cmap, pos, u32(cmap, pos + 4));
        }
        check(!bmp.empty() || !full.empty());
    }

    uint16_t lookup(uint32_t cp) const {
        if (!full.empty()) {
            size_t lo = 0, hi = u32(full, 12);
            while (lo < hi) {
                const size_t mid = lo + (hi - lo) / 2;
                const size_t pos = 16 + 12 * mid;
                const auto start = u32(full, pos);
                if (cp < start) hi = mid;
                else if (cp > u32(full, pos + 4)) lo = mid + 1;
                else return uint16_t(u32(full, pos + 8) + cp - start);
            }
        }
        if (bmp.empty() || cp >= 0xffff) return 0;
        const size_t n = u16(bmp, 6) / 2;
        size_t lo = 0, hi = n;
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            if (u16(bmp, 14 + mid * 2) < cp) lo = mid + 1;
            else hi = mid;
        }
        if (lo == n) return 0;
        const size_t pos = 16 + n * 2 + lo * 2;
        const uint16_t start = u16(bmp, pos);
        if (cp < start) return 0;
        const uint16_t delta = u16(bmp, pos + 2 * n);
        const size_t range = pos + 4 * n;
        const auto offset = u16(bmp, range);
        if (!offset) return uint16_t(cp + delta);
        const auto gid = u16(bmp, range + offset + (cp - start) * 2);
        return gid ? uint16_t(gid + delta) : 0;
    }
};

std::string make_cmap(const std::map<uint32_t, uint16_t>& mapping) {
    struct Range { uint32_t start, end, gid; };
    std::vector<Range> ranges;
    for (const auto& [cp, gid] : mapping) {
        if (cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff) || cp == 0xffff || !gid) continue;
        if (!ranges.empty() && ranges.back().end + 1 == cp &&
            ranges.back().gid + (cp - ranges.back().start) == gid) ranges.back().end = cp;
        else ranges.push_back({cp, cp, gid});
    }
    std::string full;
    add16(full, 12);
    add16(full, 0);
    add32(full, 16 + 12 * uint32_t(ranges.size()));
    add32(full, 0);
    add32(full, uint32_t(ranges.size()));
    for (const auto& r : ranges) {
        add32(full, r.start);
        add32(full, r.end);
        add32(full, r.gid);
    }

    // Format 4 has a 16-bit byte length. For larger repertoires, format 12
    // already contains every BMP mapping and is sufficient on its own.
    while (!ranges.empty() && ranges.back().start >= 0xffff) ranges.pop_back();
    ranges.push_back({0xffff, 0xffff, 0});
    const auto count = uint32_t(ranges.size());
    std::string bmp;
    if (16 + 8 * count <= 65535) {
        add16(bmp, 4);
        add16(bmp, 16 + 8 * count);
        add16(bmp, 0);
        add16(bmp, 2 * count);
        search_header(bmp, count, 2);
        for (const auto& r : ranges) add16(bmp, r.end);
        add16(bmp, 0);
        for (const auto& r : ranges) add16(bmp, r.start);
        for (const auto& r : ranges) add16(bmp, r.gid - r.start);
        bmp.append(2 * count, '\0');
    }
    std::string cmap;
    add16(cmap, 0);
    add16(cmap, bmp.empty() ? 1 : 2);
    if (!bmp.empty()) {
        add16(cmap, 3);
        add16(cmap, 1);
        add32(cmap, 20);
    }
    add16(cmap, 3);
    add16(cmap, 10);
    add32(cmap, uint32_t(cmap.size()) + 4 + uint32_t(bmp.size()));
    return cmap + bmp + full;
}

uint32_t checksum(View bytes) {
    uint32_t sum = 0;
    for (size_t i = 0; i < bytes.size(); i += 4) sum += u32(bytes, i);
    return sum;
}

std::string build_sfnt(Tables& tables) {
    std::string result;
    add32(result, 0x00010000);
    add16(result, uint32_t(tables.size()));
    search_header(result, uint32_t(tables.size()), 16);
    result.resize(12 + tables.size() * 16);
    size_t record = 12, head = 0;
    for (auto& [tag, bytes] : tables) {
        if (tag == "head") {
            head = result.size();
            put32(bytes, 8, 0);
        }
        result.replace(record, 4, tag);
        put32(result, record + 8, uint32_t(result.size()));
        put32(result, record + 12, uint32_t(bytes.size()));
        while (bytes.size() % 4) bytes.push_back('\0');
        put32(result, record + 4, checksum(bytes));
        result += bytes;
        record += 16;
    }
    check(head != 0);
    put32(result, head + 8, 0xb1b0afbau - checksum(result));
    return result;
}

} // namespace

bool subset_pdf_font(std::string_view ttf, const std::vector<uint32_t>& unicode,
                     PdfFontSubset& out, std::string* err) {
    out = {};
    try {
        check(u32(ttf, 0) == 0x00010000);
        std::map<std::string, View> src;
        for (size_t i = 0; i < u16(ttf, 4); ++i) {
            const size_t rec = 12 + 16 * i;
            src[std::string(slice(ttf, rec, 4))] = slice(ttf, u32(ttf, rec + 8), u32(ttf, rec + 12));
        }
        const auto head = src.at("head"), hhea = src.at("hhea"), hmtx = src.at("hmtx");
        const auto glyf = src.at("glyf"), loca = src.at("loca");
        const uint16_t total = u16(src.at("maxp"), 4), nmetrics = u16(hhea, 34), em = u16(head, 18);
        check(nmetrics && nmetrics <= total && em);
        const auto long_loca = u16(head, 50);
        check(long_loca <= 1);
        auto offset = [&](size_t gid) -> size_t {
            return long_loca ? u32(loca, gid * 4) : 2u * u16(loca, gid * 2);
        };
        auto width = [&](size_t gid) {
            return u16(hmtx, std::min<size_t>(gid, nmetrics - 1) * 4);
        };
        auto scale = [em](int value) { return int(std::lround(value * 1000.0 / em)); };
        out.ascent = scale(int16_t(u16(hhea, 4)));
        out.descent = scale(int16_t(u16(hhea, 6)));
        out.x_min = scale(int16_t(u16(head, 36)));
        out.y_min = scale(int16_t(u16(head, 38)));
        out.x_max = scale(int16_t(u16(head, 40)));
        out.y_max = scale(int16_t(u16(head, 42)));

        UnicodeMap cmap(src.at("cmap"));
        uint16_t fallback = cmap.lookup(0x25a1);
        if (!fallback) fallback = cmap.lookup(0xfffd);
        if (!fallback) fallback = cmap.lookup('?');
        std::vector<uint16_t> old_ids;
        std::vector<uint16_t> new_ids(total, 0xffff);
        auto include = [&](uint16_t old) {
            check(old < total);
            if (new_ids[old] == 0xffff) {
                new_ids[old] = uint16_t(old_ids.size());
                old_ids.push_back(old);
            }
            return new_ids[old];
        };
        include(0); // TrueType reserves glyph zero for .notdef.
        std::map<uint32_t, uint16_t> mapping;
        for (auto cp : unicode) {
            auto old = cmap.lookup(cp);
            if (!old) old = fallback;
            auto gid = include(old);
            mapping[cp] = gid;
            out.gids.push_back(gid);
            out.widths.push_back(scale(width(old)));
        }

        Tables dst;
        for (auto tag : {"head", "hhea", "maxp", "name", "OS/2", "fpgm", "prep", "cvt ", "gasp"}) {
            if (src.count(tag)) dst[tag] = src.at(tag);
        }
        // Format 3 avoids references to the original font's glyph name order.
        if (src.count("post")) {
            dst["post"] = slice(src.at("post"), 0, 32);
            put32(dst["post"], 0, 0x00030000);
        }
        dst["cmap"] = make_cmap(mapping);
        auto& outlines = dst["glyf"];
        auto& metrics = dst["hmtx"];
        auto& positions = dst["loca"];
        // Appending newly discovered components to the same work list handles
        // nested composites without recursion or duplicate glyph records.
        for (size_t i = 0; i < old_ids.size(); ++i) {
            const size_t old = old_ids[i];
            add32(positions, uint32_t(outlines.size()));
            add16(metrics, width(old));
            add16(metrics, u16(hmtx, old < nmetrics ? old * 4 + 2 : nmetrics * 4 + 2 * (old - nmetrics)));
            const auto start = offset(old), end = offset(old + 1);
            check(start <= end);
            if (start == end) continue;
            std::string glyph(slice(glyf, start, end - start));
            if (int16_t(u16(glyph, 0)) < 0) {
                size_t pos = 10;
                uint16_t flags;
                do {
                    flags = u16(glyph, pos);
                    put16(glyph, pos + 2, include(u16(glyph, pos + 2)));
                    pos += 4 + ((flags & 1) ? 4 : 2);
                    if (flags & 8) pos += 2;
                    else if (flags & 0x40) pos += 4;
                    else if (flags & 0x80) pos += 8;
                    check(pos <= glyph.size());
                } while (flags & 0x20);
            }
            outlines += glyph;
            while (outlines.size() % 4) outlines.push_back('\0');
        }
        add32(positions, uint32_t(outlines.size()));
        put16(dst.at("head"), 50, 1);
        put16(dst.at("hhea"), 34, uint32_t(old_ids.size()));
        put16(dst.at("maxp"), 4, uint32_t(old_ids.size()));
        out.ttf = build_sfnt(dst);
        return true;
    } catch (const std::exception& e) {
        out = {};
        if (err) *err = std::string("无法嵌入 PDF 字体：") + e.what();
        return false;
    }
}

} // namespace oaiof
