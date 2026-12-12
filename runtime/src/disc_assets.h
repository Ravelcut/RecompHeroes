// Reading the player's disc files: .one archives (PRS) and RenderWare texture dictionaries.
// Implemented in options_hex.cpp (TitleNormalize: menu_title_font.cpp).
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <vector>

namespace sh::disc {

struct Tex {
    uint32_t w = 0, h = 0;
    std::vector<uint8_t> rgba;
};

std::vector<uint8_t> ReadAll(const std::filesystem::path& p);  // empty on error
bool Prs(const uint8_t* src, size_t n, std::vector<uint8_t>& out);
bool OneFile(const std::vector<uint8_t>& one, const char* name, std::vector<uint8_t>& out);
bool TxdTexture(const std::vector<uint8_t>& txd, const char* name, Tex& out);
// Also the raw GX texels (for hashing).
bool TxdTexels(const std::vector<uint8_t>& txd, const char* name, Tex& out, std::vector<uint8_t>& texels);
// A title word's colours onto the reference title palette.
bool TitleNormalize(std::vector<uint8_t>& rgba);

}  // namespace sh::disc
