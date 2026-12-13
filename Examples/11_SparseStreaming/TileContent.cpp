//----------------------------------------------------------------------------------------------------------------------
/// @file TileContent.cpp
/// @brief Generates a tile's texels: a per-level tint, a border and the level and tile coordinates as digits.
//----------------------------------------------------------------------------------------------------------------------
#include "TileContent.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <string_view>

namespace {
    struct Color
    {
        uint8_t r, g, b;
    };

    // One tint per level, cycling, so neighbouring levels differ at a glance.
    constexpr std::array<Color, 8> kLevelTints{ {
        { 214, 92, 82 },
        { 232, 160, 64 },
        { 214, 204, 78 },
        { 96, 190, 96 },
        { 70, 190, 190 },
        { 84, 130, 224 },
        { 150, 104, 214 },
        { 208, 110, 178 },
    } };

    // A 3 x 5 bitmap font of the glyphs a tile prints. Each row is three bits, the leftmost texel in bit 2.
    struct Glyph
    {
        char character;
        std::array<uint8_t, 5> rows;
    };

    constexpr std::array<Glyph, 12> kFont{ {
        { '0', { 7, 5, 5, 5, 7 } },
        { '1', { 2, 6, 2, 2, 7 } },
        { '2', { 7, 1, 7, 4, 7 } },
        { '3', { 7, 1, 7, 1, 7 } },
        { '4', { 5, 5, 7, 1, 1 } },
        { '5', { 7, 4, 7, 1, 7 } },
        { '6', { 7, 4, 7, 5, 7 } },
        { '7', { 7, 1, 1, 2, 2 } },
        { '8', { 7, 5, 7, 5, 7 } },
        { '9', { 7, 5, 7, 1, 7 } },
        { 'L', { 4, 4, 4, 4, 7 } },
        { ',', { 0, 0, 0, 2, 4 } },
    } };

    constexpr uint32_t kGlyphWidth = 3;
    constexpr uint32_t kGlyphHeight = 5;

    const Glyph* findGlyph(char character)
    {
        for (const Glyph& glyph : kFont)
        {
            if (glyph.character == character)
            {
                return &glyph;
            }
        }
        return nullptr;
    }

    struct Canvas
    {
        std::byte* bytes;
        uint32_t width;
        uint32_t height;
        uint32_t rowPitch;

        void put(uint32_t x, uint32_t y, Color color) const
        {
            if (x < width && y < height)
            {
                std::byte* texel = bytes + size_t(y) * rowPitch + size_t(x) * 4;
                texel[0] = std::byte(color.r);
                texel[1] = std::byte(color.g);
                texel[2] = std::byte(color.b);
                texel[3] = std::byte(255);
            }
        }

        // Draws `text` with its top-left corner at (x, y), each glyph texel `scale` texels wide, clipped to the canvas.
        void text(std::string_view text, uint32_t x, uint32_t y, uint32_t scale, Color color) const
        {
            for (const char character : text)
            {
                if (const Glyph* glyph = findGlyph(character))
                {
                    for (uint32_t row = 0; row < kGlyphHeight; ++row)
                    {
                        for (uint32_t column = 0; column < kGlyphWidth; ++column)
                        {
                            if ((glyph->rows[row] >> (kGlyphWidth - 1 - column)) & 1u)
                            {
                                for (uint32_t dy = 0; dy < scale; ++dy)
                                {
                                    for (uint32_t dx = 0; dx < scale; ++dx)
                                    {
                                        put(x + column * scale + dx, y + row * scale + dy, color);
                                    }
                                }
                            }
                        }
                    }
                }
                x += (kGlyphWidth + 1) * scale;
            }
        }
    };

    uint8_t shade(uint8_t value, int amount)
    {
        return uint8_t(std::clamp(int(value) + amount, 0, 255));
    }
} // namespace

void generateTile(
    uint32_t level,
    uint32_t originX,
    uint32_t originY,
    uint32_t width,
    uint32_t height,
    uint32_t tileX,
    uint32_t tileY,
    uint32_t rowPitch,
    std::span<std::byte> out
)
{
    const Canvas canvas{ out.data(), width, height, rowPitch };
    const Color tint = kLevelTints[level % kLevelTints.size()];

    for (uint32_t y = 0; y < height; ++y)
    {
        for (uint32_t x = 0; x < width; ++x)
        {
            // A large two-tone checker in mip 0 texels, the same at every level, so the ground reads as one surface.
            const uint32_t worldX = (originX + x) << level;
            const uint32_t worldY = (originY + y) << level;
            const bool dark = (((worldX >> 10) + (worldY >> 10)) & 1u) != 0;
            const Color ground = dark ? Color{ 74, 96, 70 } : Color{ 110, 128, 94 };

            // A small checker in this level's own texels: its squares stay about as large on screen at any distance
            // when the level chosen fits the pixel, and grow where a coarser one stands in.
            const int detail = (((originX + x) >> 3) + ((originY + y) >> 3)) & 1u ? 10 : -10;

            // Two thirds ground, one third the level's tint.
            const Color color{ uint8_t((ground.r * 2 + tint.r) / 3), uint8_t((ground.g * 2 + tint.g) / 3), uint8_t((ground.b * 2 + tint.b) / 3) };
            canvas.put(x, y, { shade(color.r, detail), shade(color.g, detail), shade(color.b, detail) });
        }
    }

    // A border of three texels in the tint's own color: the tile's edge.
    for (uint32_t y = 0; y < height; ++y)
    {
        for (uint32_t x = 0; x < width; ++x)
        {
            if (x < 3 || y < 3 || x + 3 >= width || y + 3 >= height)
            {
                canvas.put(x, y, tint);
            }
        }
    }

    // The level large and the tile's coordinates small, each with a shadow under it.
    std::array<char, 24> levelBuffer{};
    size_t levelLength = 0;
    levelBuffer[levelLength++] = 'L';
    if (level >= 10)
    {
        levelBuffer[levelLength++] = char('0' + level / 10);
    }
    levelBuffer[levelLength++] = char('0' + level % 10);
    const std::string_view levelLabel(levelBuffer.data(), levelLength);

    std::array<char, 24> coordinateBuffer{};
    size_t coordinateLength = 0;
    const auto appendNumber = [&](uint32_t value) {
        std::array<char, 10> digits{};
        size_t count = 0;
        do
        {
            digits[count++] = char('0' + value % 10);
            value /= 10;
        } while (value != 0);
        while (count != 0)
        {
            coordinateBuffer[coordinateLength++] = digits[--count];
        }
    };
    appendNumber(tileX);
    coordinateBuffer[coordinateLength++] = ',';
    appendNumber(tileY);
    const std::string_view coordinates(coordinateBuffer.data(), coordinateLength);

    constexpr Color kShadow{ 20, 24, 20 };
    constexpr Color kInk{ 245, 245, 235 };
    canvas.text(levelLabel, 12 + 2, 12 + 2, 8, kShadow);
    canvas.text(levelLabel, 12, 12, 8, kInk);
    canvas.text(coordinates, 12 + 1, 72 + 1, 4, kShadow);
    canvas.text(coordinates, 12, 72, 4, kInk);
}
