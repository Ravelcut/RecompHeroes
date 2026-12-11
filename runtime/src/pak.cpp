// .pak reader shared by the game (custom_assets.cpp) and the small debug exes (debug_ui.cpp): whole
// (ParsePak) or on demand (PakReader).
// Format, built by tools/make_pak.py, all little-endian:
//   "SHPK", u32 version, u32 count, then per file: u16 name length, name (UTF-8, '/' separators),
//   v1: u32 size, bytes
//   v2: u32 stored size, u32 original size, bytes (zstd frame when stored != original, else raw)
// The stored bytes are XOR-ed with a xorshift32 keystream seeded from the name (FNV-1a | 1).
#include "pak.h"

#include <zstd.h>

#include <cstring>

namespace sh {
namespace {

// Stored bytes -> the file: undo the name-seeded XOR, then zstd when stored != raw.
bool Decode(const std::string& name, std::vector<uint8_t>& data, size_t raw) {
    uint32_t x = 2166136261u;
    for (unsigned char c : name)
        x = (x ^ c) * 16777619u;
    x |= 1u;
    for (uint8_t& b : data) {
        x ^= x << 13, x ^= x >> 17, x ^= x << 5;
        b ^= uint8_t(x);
    }
    if (raw != data.size()) {
        std::vector<uint8_t> out(raw);
        const size_t got = ZSTD_decompress(out.data(), raw, data.data(), data.size());
        if (ZSTD_isError(got) || got != raw)
            return false;
        data = std::move(out);
    }
    return true;
}

uint32_t U32(const uint8_t* b) { return uint32_t(b[0]) | b[1] << 8 | b[2] << 16 | uint32_t(b[3]) << 24; }

}  // namespace

bool ParsePak(const std::vector<uint8_t>& all, PakFiles& files) {
    auto u32 = [&](size_t o) { return uint32_t(all[o]) | all[o + 1] << 8 | all[o + 2] << 16 | uint32_t(all[o + 3]) << 24; };
    if (all.size() < 12 || std::memcmp(all.data(), "SHPK", 4) != 0)
        return false;
    const uint32_t version = u32(4);
    if (version != 1 && version != 2)
        return false;
    const size_t head = version == 2 ? 8 : 4;
    size_t o = 12;
    for (uint32_t i = 0, n = u32(8); i < n; i++) {
        if (o + 2 > all.size())
            return false;
        const size_t nlen = all[o] | all[o + 1] << 8;
        o += 2;
        if (o + nlen + head > all.size())
            return false;
        std::string name(reinterpret_cast<const char*>(&all[o]), nlen);
        o += nlen;
        const size_t size = u32(o);
        const size_t raw = version == 2 ? u32(o + 4) : size;
        o += head;
        if (o + size > all.size())
            return false;
        std::vector<uint8_t> data(all.begin() + o, all.begin() + o + size);
        o += size;
        if (!Decode(name, data, raw))
            return false;
        files.emplace(std::move(name), std::move(data));
    }
    return true;
}

bool PakReader::Open(const std::filesystem::path& file) {
    std::lock_guard<std::mutex> lock(mutex_);
    in_.open(file, std::ios::binary);
    if (!in_)
        return false;
    in_.seekg(0, std::ios::end);
    const uint64_t end = uint64_t(in_.tellg());
    in_.seekg(0);
    uint8_t h[12];
    if (!in_.read(reinterpret_cast<char*>(h), 12) || std::memcmp(h, "SHPK", 4) != 0 || U32(h + 4) != 2)
        return false;
    uint64_t o = 12;
    for (uint32_t i = 0, n = U32(h + 8); i < n; i++) {
        uint8_t l[2];
        if (!in_.read(reinterpret_cast<char*>(l), 2))
            return false;
        std::string name(size_t(l[0] | l[1] << 8), '\0');
        uint8_t s[8];
        if (!in_.read(name.data(), std::streamsize(name.size())) || !in_.read(reinterpret_cast<char*>(s), 8))
            return false;
        o += 2 + name.size() + 8;
        const Entry e{o, U32(s), U32(s + 4)};
        if (o + e.stored > end)
            return false;
        o += e.stored;
        index_.emplace(std::move(name), e);
        in_.seekg(std::streamoff(o));
    }
    return true;
}

bool PakReader::Read(const std::string& name, std::vector<uint8_t>& out) {
    const auto it = index_.find(name);
    if (it == index_.end())
        return false;
    std::vector<uint8_t> data(it->second.stored);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        in_.clear();
        in_.seekg(std::streamoff(it->second.offset));
        if (!in_.read(reinterpret_cast<char*>(data.data()), std::streamsize(data.size())))
            return false;
    }
    if (!Decode(name, data, it->second.raw))
        return false;
    out = std::move(data);
    return true;
}

}  // namespace sh
