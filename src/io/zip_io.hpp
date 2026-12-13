#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace oaiof {

uint32_t crc32(const uint8_t* data, size_t size);

class ZipWriter {
public:
    void add_entry(const std::string& path_utf8, const std::string& content);
    void add_entry(const std::string& path_utf8, const std::vector<uint8_t>& content);

    std::vector<uint8_t> build_bytes() const;
    bool write_file(const std::wstring& file_path, std::string* error = nullptr) const;
    bool write_file_utf8(const std::string& path_utf8, std::string* error = nullptr) const;

private:
    struct Entry {
        std::string name;
        std::vector<uint8_t> data;
        uint32_t crc = 0;
    };
    std::vector<Entry> entries_;
};

class ZipReader {
public:
    bool open_file(const std::wstring& file_path, std::string* error = nullptr);
    bool open_file_utf8(const std::string& path_utf8, std::string* error = nullptr);
    bool open_bytes(const std::vector<uint8_t>& bytes, std::string* error = nullptr);

    bool has_entry(const std::string& path_utf8) const;
    size_t entry_size(const std::string& path) const {
        auto it = entries_.find(path);
        return it == entries_.end() ? 0 : it->second.uncomp_size;
    }
    std::vector<std::string> entry_names() const {
        std::vector<std::string> names;
        names.reserve(entries_.size());
        for (const auto& entry : entries_) names.push_back(entry.first);
        return names;
    }
    bool read_entry(const std::string& path_utf8, std::string& out, std::string* error = nullptr) const;

private:
    struct EntryInfo {
        uint16_t method = 0;
        uint32_t crc = 0;
        uint32_t comp_size = 0;
        uint32_t uncomp_size = 0;
        uint32_t local_header_offset = 0;
    };

    std::vector<uint8_t> archive_;
    std::map<std::string, EntryInfo> entries_;
};

// Pure C++ RFC 1951 Deflate decompression
bool inflate_raw(const uint8_t* src, size_t src_len, std::vector<uint8_t>& out,
                 std::string* error = nullptr, size_t limit = 128u * 1024 * 1024);

} // namespace oaiof
