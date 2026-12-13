#include "io/zip_io.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>

#include "core/document_model.hpp"

namespace oaiof {

namespace fs = std::filesystem;

static fs::path path_from_utf8(const std::string& path_utf8) {
    return fs::path(std::u8string(path_utf8.begin(), path_utf8.end()));
}

uint32_t crc32(const uint8_t* data, size_t size) {
    static const std::array<uint32_t, 256> table = []() {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            t[i] = c;
        }
        return t;
    }();

    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; ++i) {
        crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

static void push_u16(std::vector<uint8_t>& buf, uint16_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

static void push_u32(std::vector<uint8_t>& buf, uint32_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

static uint16_t read_u16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

static uint32_t read_u32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

void ZipWriter::add_entry(const std::string& path_utf8, const std::string& content) {
    std::vector<uint8_t> bytes(content.begin(), content.end());
    add_entry(path_utf8, bytes);
}

void ZipWriter::add_entry(const std::string& path_utf8, const std::vector<uint8_t>& content) {
    Entry e;
    e.name = path_utf8;
    e.data = content;
    e.crc = content.empty() ? 0u : crc32(content.data(), content.size());
    entries_.push_back(std::move(e));
}

std::vector<uint8_t> ZipWriter::build_bytes() const {
    std::vector<uint8_t> out;
    std::vector<uint32_t> local_offsets;
    local_offsets.reserve(entries_.size());

    for (const auto& e : entries_) {
        local_offsets.push_back(static_cast<uint32_t>(out.size()));
        const uint16_t name_len = static_cast<uint16_t>(e.name.size());
        const uint32_t data_len = static_cast<uint32_t>(e.data.size());

        push_u32(out, 0x04034B50u);
        push_u16(out, 20);
        push_u16(out, 0x0800);
        push_u16(out, 0);
        push_u16(out, 0);
        push_u16(out, 0x5421);
        push_u32(out, e.crc);
        push_u32(out, data_len);
        push_u32(out, data_len);
        push_u16(out, name_len);
        push_u16(out, 0);
        out.insert(out.end(), e.name.begin(), e.name.end());
        out.insert(out.end(), e.data.begin(), e.data.end());
    }

    const uint32_t cd_offset = static_cast<uint32_t>(out.size());
    for (size_t i = 0; i < entries_.size(); ++i) {
        const auto& e = entries_[i];
        const uint16_t name_len = static_cast<uint16_t>(e.name.size());
        const uint32_t data_len = static_cast<uint32_t>(e.data.size());

        push_u32(out, 0x02014B50u);
        push_u16(out, 20);
        push_u16(out, 20);
        push_u16(out, 0x0800);
        push_u16(out, 0);
        push_u16(out, 0);
        push_u16(out, 0x5421);
        push_u32(out, e.crc);
        push_u32(out, data_len);
        push_u32(out, data_len);
        push_u16(out, name_len);
        push_u16(out, 0);
        push_u16(out, 0);
        push_u16(out, 0);
        push_u16(out, 0);
        push_u32(out, 0);
        push_u32(out, local_offsets[i]);
        out.insert(out.end(), e.name.begin(), e.name.end());
    }
    const uint32_t cd_size = static_cast<uint32_t>(out.size()) - cd_offset;

    push_u32(out, 0x06054B50u);
    push_u16(out, 0);
    push_u16(out, 0);
    push_u16(out, static_cast<uint16_t>(entries_.size()));
    push_u16(out, static_cast<uint16_t>(entries_.size()));
    push_u32(out, cd_size);
    push_u32(out, cd_offset);
    push_u16(out, 0);
    return out;
}

bool ZipWriter::write_file(const std::wstring& file_path, std::string* error) const {
    return write_file_utf8(wide_to_utf8(file_path), error);
}

bool ZipWriter::write_file_utf8(const std::string& path_utf8, std::string* error) const {
    std::vector<uint8_t> bytes = build_bytes();
    fs::path p = path_from_utf8(path_utf8);
    std::error_code ec;
    if (p.has_parent_path()) {
        fs::create_directories(p.parent_path(), ec);
    }
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        if (error) *error = "无法创建输出 ZIP/DOCX 文件";
        return false;
    }
    if (!bytes.empty()) {
        ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    if (!ofs) {
        if (error) *error = "写入 ZIP/DOCX 文件失败";
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// RFC 1951 Inflate Implementation
// ---------------------------------------------------------------------------
namespace {

class BitReader {
public:
    BitReader(const uint8_t* data, size_t len) : data_(data), len_(len) {}

    bool ensure(int bits) {
        while (bit_count_ < bits) {
            if (pos_ >= len_) return false;
            bit_buf_ |= static_cast<uint32_t>(data_[pos_++]) << bit_count_;
            bit_count_ += 8;
        }
        return true;
    }

    bool read_bits(int bits, uint32_t& out) {
        if (bits == 0) {
            out = 0;
            return true;
        }
        if (!ensure(bits)) return false;
        out = bit_buf_ & ((1u << bits) - 1u);
        bit_buf_ >>= bits;
        bit_count_ -= bits;
        return true;
    }

    void align_byte() {
        int drop = bit_count_ & 7;
        bit_buf_ >>= drop;
        bit_count_ -= drop;
    }

    bool read_aligned_bytes(uint8_t* dst, size_t n) {
        align_byte();
        while (n > 0 && bit_count_ >= 8) {
            *dst++ = static_cast<uint8_t>(bit_buf_ & 0xFFu);
            bit_buf_ >>= 8;
            bit_count_ -= 8;
            --n;
        }
        if (pos_ + n > len_) return false;
        if (n > 0) {
            std::memcpy(dst, data_ + pos_, n);
            pos_ += n;
        }
        return true;
    }

private:
    const uint8_t* data_;
    size_t len_;
    size_t pos_ = 0;
    uint32_t bit_buf_ = 0;
    int bit_count_ = 0;
};

struct HuffmanTree {
    static constexpr int MAX_BITS = 15;
    std::array<int, MAX_BITS + 1> count{};
    std::vector<int> symbols;

    bool build(const int* lengths, int num_syms) {
        count.fill(0);
        for (int i = 0; i < num_syms; ++i) {
            if (lengths[i] < 0 || lengths[i] > MAX_BITS) return false;
            if (lengths[i] > 0) count[lengths[i]]++;
        }

        std::array<int, MAX_BITS + 1> offsets{};
        int total = 0;
        for (int len = 1; len <= MAX_BITS; ++len) {
            offsets[len] = total;
            total += count[len];
        }
        symbols.assign(static_cast<size_t>(total), 0);

        for (int sym = 0; sym < num_syms; ++sym) {
            int len = lengths[sym];
            if (len > 0) {
                symbols[static_cast<size_t>(offsets[len]++)] = sym;
            }
        }
        return true;
    }

    bool decode(BitReader& br, int& sym) const {
        int code = 0;
        int first = 0;
        int index = 0;
        for (int len = 1; len <= MAX_BITS; ++len) {
            uint32_t bit = 0;
            if (!br.read_bits(1, bit)) return false;
            code |= static_cast<int>(bit);
            int cnt = count[len];
            if (code - cnt < first) {
                sym = symbols[static_cast<size_t>(index + (code - first))];
                return true;
            }
            index += cnt;
            first += cnt;
            first <<= 1;
            code <<= 1;
        }
        return false;
    }
};

} // namespace

bool inflate_raw(const uint8_t* src, size_t src_len, std::vector<uint8_t>& out, std::string* error, size_t limit) {
    out.clear();
    auto too_large = [&]() {
        if (error) *error = "解压数据超出预期大小";
        return false;
    };
    BitReader br(src, src_len);

    static const int len_base[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static const int len_extra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static const int dist_base[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
    };
    static const int dist_extra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };
    static const int cl_order[19] = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
    };

    uint32_t bfinal = 0;
    do {
        uint32_t btype = 0;
        if (!br.read_bits(1, bfinal) || !br.read_bits(2, btype)) {
            if (error) *error = "Deflate 流意外截断";
            return false;
        }

        if (btype == 0) {
            uint8_t hdr[4]{};
            if (!br.read_aligned_bytes(hdr, 4)) {
                if (error) *error = "Deflate 未压缩块头读取失败";
                return false;
            }
            uint16_t len = read_u16(hdr);
            uint16_t nlen = read_u16(hdr + 2);
            if (len != static_cast<uint16_t>(~nlen)) {
                if (error) *error = "Deflate 未压缩块校验失败";
                return false;
            }
            size_t old_sz = out.size();
            if (len > limit - old_sz) return too_large();
            out.resize(old_sz + len);
            if (!br.read_aligned_bytes(out.data() + old_sz, len)) {
                if (error) *error = "Deflate 未压缩块数据截断";
                return false;
            }
            continue;
        }

        if (btype == 3) {
            if (error) *error = "非法 Deflate 块类型";
            return false;
        }

        HuffmanTree lit_tree;
        HuffmanTree dist_tree;

        if (btype == 1) {
            std::array<int, 288> lit_lens{};
            for (int i = 0; i <= 143; ++i) lit_lens[i] = 8;
            for (int i = 144; i <= 255; ++i) lit_lens[i] = 9;
            for (int i = 256; i <= 279; ++i) lit_lens[i] = 7;
            for (int i = 280; i <= 287; ++i) lit_lens[i] = 8;
            std::array<int, 32> dist_lens{};
            dist_lens.fill(5);
            lit_tree.build(lit_lens.data(), 288);
            dist_tree.build(dist_lens.data(), 32);
        } else {
            uint32_t hlit_raw = 0, hdist_raw = 0, hclen_raw = 0;
            if (!br.read_bits(5, hlit_raw) || !br.read_bits(5, hdist_raw) || !br.read_bits(4, hclen_raw)) {
                if (error) *error = "动态 Huffman 头部读取失败";
                return false;
            }
            const int hlit = static_cast<int>(hlit_raw) + 257;
            const int hdist = static_cast<int>(hdist_raw) + 1;
            const int hclen = static_cast<int>(hclen_raw) + 4;

            std::array<int, 19> cl_lens{};
            for (int i = 0; i < hclen; ++i) {
                uint32_t v = 0;
                if (!br.read_bits(3, v)) {
                    if (error) *error = "动态 Huffman 码长表截断";
                    return false;
                }
                cl_lens[cl_order[i]] = static_cast<int>(v);
            }

            HuffmanTree cl_tree;
            if (!cl_tree.build(cl_lens.data(), 19)) {
                if (error) *error = "构建码长 Huffman 树失败";
                return false;
            }

            std::vector<int> lengths(static_cast<size_t>(hlit + hdist), 0);
            int idx = 0;
            while (idx < hlit + hdist) {
                int sym = 0;
                if (!cl_tree.decode(br, sym)) {
                    if (error) *error = "解码动态 Huffman 码长失败";
                    return false;
                }
                if (sym < 16) {
                    lengths[static_cast<size_t>(idx++)] = sym;
                } else {
                    int rep = 0;
                    int val = 0;
                    uint32_t extra = 0;
                    if (sym == 16) {
                        if (idx == 0 || !br.read_bits(2, extra)) return false;
                        val = lengths[static_cast<size_t>(idx - 1)];
                        rep = 3 + static_cast<int>(extra);
                    } else if (sym == 17) {
                        if (!br.read_bits(3, extra)) return false;
                        rep = 3 + static_cast<int>(extra);
                    } else {
                        if (!br.read_bits(7, extra)) return false;
                        rep = 11 + static_cast<int>(extra);
                    }
                    if (idx + rep > hlit + hdist) {
                        if (error) *error = "动态 Huffman 码长越界";
                        return false;
                    }
                    for (int k = 0; k < rep; ++k) {
                        lengths[static_cast<size_t>(idx++)] = val;
                    }
                }
            }

            if (!lit_tree.build(lengths.data(), hlit) ||
                !dist_tree.build(lengths.data() + hlit, hdist)) {
                if (error) *error = "构建动态 Huffman 树失败";
                return false;
            }
        }

        while (true) {
            int sym = 0;
            if (!lit_tree.decode(br, sym)) {
                if (error) *error = "解码 Deflate 符号失败";
                return false;
            }
            if (sym < 256) {
                if (out.size() >= limit) return too_large();
                out.push_back(static_cast<uint8_t>(sym));
            } else if (sym == 256) {
                break;
            } else {
                int len_idx = sym - 257;
                if (len_idx < 0 || len_idx >= 29) {
                    if (error) *error = "Deflate 长度编码越界";
                    return false;
                }
                uint32_t extra_len = 0;
                if (!br.read_bits(len_extra[len_idx], extra_len)) return false;
                int length = len_base[len_idx] + static_cast<int>(extra_len);

                int dist_sym = 0;
                if (!dist_tree.decode(br, dist_sym) || dist_sym < 0 || dist_sym >= 30) {
                    if (error) *error = "Deflate 距离编码非法";
                    return false;
                }
                uint32_t extra_dist = 0;
                if (!br.read_bits(dist_extra[dist_sym], extra_dist)) return false;
                size_t distance = static_cast<size_t>(dist_base[dist_sym] + static_cast<int>(extra_dist));
                if (distance == 0 || distance > out.size()) {
                    if (error) *error = "Deflate 回溯距离越界";
                    return false;
                }

                if (static_cast<size_t>(length) > limit - out.size()) return too_large();
                for (int k = 0; k < length; ++k) {
                    uint8_t b = out[out.size() - distance];
                    out.push_back(b);
                }
            }
        }
    } while (!bfinal);

    return true;
}

bool ZipReader::open_file(const std::wstring& file_path, std::string* error) {
    return open_file_utf8(wide_to_utf8(file_path), error);
}

bool ZipReader::open_file_utf8(const std::string& path_utf8, std::string* error) {
    fs::path p = path_from_utf8(path_utf8);
    std::ifstream ifs(p, std::ios::binary | std::ios::ate);
    if (!ifs) {
        if (error) *error = "无法打开 ZIP/DOCX 文件";
        return false;
    }
    auto sz = ifs.tellg();
    if (sz <= 0 || sz > 128LL * 1024 * 1024) {
        if (error) *error = "ZIP/DOCX 文件大小异常";
        return false;
    }
    std::vector<uint8_t> bytes(static_cast<size_t>(sz));
    ifs.seekg(0, std::ios::beg);
    ifs.read(reinterpret_cast<char*>(bytes.data()), sz);
    if (!ifs) {
        if (error) *error = "读取 ZIP/DOCX 文件失败";
        return false;
    }
    return open_bytes(bytes, error);
}

bool ZipReader::open_bytes(const std::vector<uint8_t>& bytes, std::string* error) {
    archive_ = bytes;
    entries_.clear();

    if (archive_.size() < 22) {
        if (error) *error = "无效的 ZIP 文件（文件过小）";
        return false;
    }

    size_t min_pos = archive_.size() > 65557 ? archive_.size() - 65557 : 0;
    size_t eocd_pos = std::string::npos;
    for (size_t pos = archive_.size() - 22;; --pos) {
        if (read_u32(archive_.data() + pos) == 0x06054B50u) {
            eocd_pos = pos;
            break;
        }
        if (pos == min_pos) break;
    }
    if (eocd_pos == std::string::npos) {
        if (error) *error = "未找到 ZIP EOCD 记录";
        return false;
    }

    uint16_t total_entries = read_u16(archive_.data() + eocd_pos + 10);
    uint32_t cd_offset = read_u32(archive_.data() + eocd_pos + 16);
    if (cd_offset >= archive_.size()) {
        if (error) *error = "ZIP Central Directory 偏移非法";
        return false;
    }

    size_t pos = cd_offset;
    for (uint16_t i = 0; i < total_entries; ++i) {
        if (pos + 46 > archive_.size() || read_u32(archive_.data() + pos) != 0x02014B50u) {
            if (error) *error = "ZIP Central Directory 结构损坏";
            return false;
        }
        EntryInfo info;
        info.method = read_u16(archive_.data() + pos + 10);
        info.crc = read_u32(archive_.data() + pos + 16);
        info.comp_size = read_u32(archive_.data() + pos + 20);
        info.uncomp_size = read_u32(archive_.data() + pos + 24);
        uint16_t name_len = read_u16(archive_.data() + pos + 28);
        uint16_t extra_len = read_u16(archive_.data() + pos + 30);
        uint16_t comment_len = read_u16(archive_.data() + pos + 32);
        info.local_header_offset = read_u32(archive_.data() + pos + 42);

        if (pos + 46 + name_len + extra_len + comment_len > archive_.size()) {
            if (error) *error = "ZIP 条目元数据越界";
            return false;
        }

        std::string name(reinterpret_cast<const char*>(archive_.data() + pos + 46), name_len);
        entries_[std::move(name)] = info;
        pos += 46 + name_len + extra_len + comment_len;
    }

    return true;
}

bool ZipReader::has_entry(const std::string& path_utf8) const {
    return entries_.find(path_utf8) != entries_.end();
}

bool ZipReader::read_entry(const std::string& path_utf8, std::string& out, std::string* error) const {
    auto it = entries_.find(path_utf8);
    if (it == entries_.end()) {
        if (error) *error = "ZIP 中不存在条目: " + path_utf8;
        return false;
    }
    const EntryInfo& info = it->second;
    const size_t lh = info.local_header_offset;
    if (lh + 30 > archive_.size() || read_u32(archive_.data() + lh) != 0x04034B50u) {
        if (error) *error = "ZIP Local File Header 损坏";
        return false;
    }
    uint16_t name_len = read_u16(archive_.data() + lh + 26);
    uint16_t extra_len = read_u16(archive_.data() + lh + 28);
    size_t data_pos = lh + 30 + name_len + extra_len;
    if (data_pos + info.comp_size > archive_.size()) {
        if (error) *error = "ZIP 条目数据越界";
        return false;
    }

    const uint8_t* payload = archive_.data() + data_pos;
    std::vector<uint8_t> decompressed;
    if (info.method == 0) {
        decompressed.assign(payload, payload + info.comp_size);
    } else if (info.method == 8) {
        if (!inflate_raw(payload, info.comp_size, decompressed, error,
                         std::min<size_t>(info.uncomp_size,128u*1024*1024))) return false;
    } else {
        if (error) *error = "不支持的 ZIP 压缩算法";
        return false;
    }

    if (decompressed.size() != info.uncomp_size) {
        if (error) *error = "ZIP 条目解压长度不匹配";
        return false;
    }
    uint32_t actual_crc = decompressed.empty() ? 0u : crc32(decompressed.data(), decompressed.size());
    if (actual_crc != info.crc) {
        if (error) *error = "ZIP 条目 CRC32 校验失败";
        return false;
    }

    out.assign(reinterpret_cast<const char*>(decompressed.data()), decompressed.size());
    return true;
}

} // namespace oaiof
