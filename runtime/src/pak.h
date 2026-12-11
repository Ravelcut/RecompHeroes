#pragma once
// .pak files next to the exe (SonicHeroes.pak, Launcher.pak): format in pak.cpp.
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace sh {

using PakFiles = std::map<std::string, std::vector<uint8_t>>;

// Parses a whole .pak file; false if it is damaged (files read before the damage stay in `files`).
bool ParsePak(const std::vector<uint8_t>& all, PakFiles& files);

// A .pak read on demand (HDMenus_<lang>.pak, ~3-7 MB of HD menu layers): Open reads only the names
// and offsets, Read seeks to one file. Thread-safe.
class PakReader {
public:
    bool Open(const std::filesystem::path& file);  // false: missing or damaged
    bool Read(const std::string& name, std::vector<uint8_t>& out);
    size_t Count() const { return index_.size(); }

private:
    struct Entry {
        uint64_t offset;
        uint32_t stored, raw;
    };
    std::map<std::string, Entry> index_;
    std::ifstream in_;
    std::mutex mutex_;
};

}  // namespace sh
