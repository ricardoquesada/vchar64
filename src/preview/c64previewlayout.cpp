/****************************************************************************
Copyright 2026 Ricardo Quesada

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
****************************************************************************/

#include "preview/c64previewlayout.h"

#include <array>
#include <cstddef>
#include <cstdint>

#include "state.h"

namespace vchar64 {

namespace {

    // C64 live preview runs strictly in Text/ECM modes where VIC-II Screen RAM
    // addresses a single 256-glyph charset bank.
    constexpr int kPreviewCharsetCount = 256;

    // Returns true if `tile_properties` describes a valid Formulaic or Arbitrary
    // tile grid for C64 live preview. Validates against the 256-char VIC-II
    // Screen RAM limit (`kPreviewCharsetCount`) for 1D Formulaic interleave and
    // `State::kMaxInterleaved` (255) for 2D Sheet row stride.
    [[nodiscard]] bool HasValidTileGeometry(const State::TileProperties& tile_properties) noexcept
    {
        const int tile_width = tile_properties.size.width();
        const int tile_height = tile_properties.size.height();
        if (tile_width < 1 || tile_width > State::MAX_TILE_WIDTH
            || tile_height < 1 || tile_height > State::MAX_TILE_HEIGHT) {
            return false;
        }
        const int chars_per_tile = tile_width * tile_height;
        if (chars_per_tile < 1 || chars_per_tile > State::kMaxTileArea) {
            return false;
        }
        if (tile_properties.layoutMode == State::TILE_LAYOUT_FORMULA) {
            return tile_properties.interleaved >= 1 && tile_properties.interleaved <= kPreviewCharsetCount;
        }
        if (tile_properties.layoutMode == State::TILE_LAYOUT_FORMULA_SHEET) {
            return tile_properties.interleaved >= tile_width && tile_properties.interleaved <= State::kMaxInterleaved;
        }
        if (tile_properties.layoutMode == State::TILE_LAYOUT_ARBITRARY) {
            return tile_properties.interleaved == 1
                && tile_properties.tileCount >= 1
                && tile_properties.tileCount <= State::kMaxArbitraryTiles;
        }
        return false;
    }

    // Initializes Screen RAM with PETSCII spaces and fills rows 0..7 (cols 0..31) with chars 0..255.
    void FillPreviewCharsetRows(C64ScreenBuffer& screen) noexcept
    {
        screen.fill(0x20U);
        for (int row = 0; row < kC64CharsetRows; ++row) {
            for (int col = 0; col < kC64CharsetCols; ++col) {
                const uint8_t char_index = static_cast<uint8_t>(row * kC64CharsetCols + col);
                const size_t offset = static_cast<size_t>(row * kC64ScreenCols + col);
                screen[offset] = char_index;
            }
        }
    }

} // namespace

C64ScreenBuffer buildC64PreviewScreen(const State::TileProperties& tile_properties) noexcept
{
    C64ScreenBuffer screen { };
    FillPreviewCharsetRows(screen);

    if ((tile_properties.layoutMode != State::TILE_LAYOUT_FORMULA
            && tile_properties.layoutMode != State::TILE_LAYOUT_FORMULA_SHEET)
        || !HasValidTileGeometry(tile_properties)) {
        return screen;
    }

    const int tile_width = tile_properties.size.width();
    const int tile_height = tile_properties.size.height();
    const int max_tiles = State::formulaMaxTiles(tile_properties, kPreviewCharsetCount);

    int col = 0;
    int row = kC64TileStartRow;

    for (int tile_index = 0; tile_index < max_tiles; ++tile_index) {
        if (col + tile_width > kC64TileGridCols) {
            col = 0;
            row += tile_height;
        }
        // Whole-tile fit guard: stop before placing any tile whose right or bottom
        // edge would exceed the 40x25 Screen RAM (e.g., 7x4 at row 24 or 7x7 at row 19).
        if (col + tile_width > kC64ScreenCols || row + tile_height > kC64ScreenRows) {
            break;
        }

        for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
            for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                const int char_index = State::formulaTileCharIndex(
                    tile_properties,
                    tile_index,
                    sub_x,
                    sub_y,
                    kPreviewCharsetCount);
                const size_t offset = static_cast<size_t>((row + sub_y) * kC64ScreenCols + (col + sub_x));
                screen[offset] = (char_index >= 0)
                    ? static_cast<uint8_t>(static_cast<unsigned int>(char_index) & 0xFFU)
                    : uint8_t { 0x20U };
            }
        }

        col += tile_width;
    }

    return screen;
}

C64ScreenBuffer buildC64PreviewScreen(const State& state) noexcept
{
    const State::TileProperties tile_properties = state.getTileProperties();
    if (!state.isArbitraryTileLayout()) {
        return buildC64PreviewScreen(tile_properties);
    }

    C64ScreenBuffer screen { };
    FillPreviewCharsetRows(screen);

    if (!HasValidTileGeometry(tile_properties)) {
        return screen;
    }

    const int tile_width = tile_properties.size.width();
    const int tile_height = tile_properties.size.height();
    const int chars_per_tile = tile_width * tile_height;
    const int max_tiles = state.maxTiles();

    int col = 0;
    int row = kC64TileStartRow;

    for (int tile_index = 0; tile_index < max_tiles; ++tile_index) {
        if (col + tile_width > kC64TileGridCols) {
            col = 0;
            row += tile_height;
        }
        if (col + tile_width > kC64ScreenCols || row + tile_height > kC64ScreenRows) {
            break;
        }

        for (int cell = 0; cell < chars_per_tile; ++cell) {
            const int sub_x = cell % tile_width;
            const int sub_y = cell / tile_width;
            const int char_index = state.getTileCharIndex(tile_index, sub_x, sub_y);
            const size_t offset = static_cast<size_t>((row + sub_y) * kC64ScreenCols + (col + sub_x));
            screen[offset] = (char_index >= 0)
                ? static_cast<uint8_t>(static_cast<unsigned int>(char_index) & 0xFFU)
                : uint8_t { 0x20U };
        }

        col += tile_width;
    }

    return screen;
}

C64ScreenBuffer buildC64PreviewColorRam(const State& state) noexcept
{
    C64ScreenBuffer color_ram { };
    const State::ForegroundColorMode foreground_mode = state.getForegroundColorMode();

    if (foreground_mode != State::FOREGROUND_COLOR_PER_TILE
        && foreground_mode != State::FOREGROUND_COLOR_PER_CHAR_DEF) {
        const uint8_t global_foreground = static_cast<uint8_t>(
            static_cast<unsigned int>(state.getGlobalColorForPen(State::PEN_FOREGROUND)) & 0x0FU);
        color_ram.fill(global_foreground);
        return color_ram;
    }

    color_ram.fill(0x08U);
    const bool is_per_char_def = (foreground_mode == State::FOREGROUND_COLOR_PER_CHAR_DEF);
    const State::TileColorsBuffer& tile_colors = state.getTileColors();
    const State::TileProperties tile_properties = state.getTileProperties();

    // In Arbitrary PER_TILE mode, precompute char->first-tile in one O(T*W*H)
    // pass instead of invoking `getTileIndexFromCharIndex()` 256 times.
    const bool use_arbitrary_lut = !is_per_char_def && state.isArbitraryTileLayout();
    std::array<int, 256> char_to_tile { };
    if (use_arbitrary_lut) {
        char_to_tile.fill(-1);
        if (HasValidTileGeometry(tile_properties)) {
            const int lut_tile_width = tile_properties.size.width();
            const int lut_tile_height = tile_properties.size.height();
            const int lut_max_tiles = state.maxTiles();
            for (int tile_index = 0; tile_index < lut_max_tiles; ++tile_index) {
                for (int sub_y = 0; sub_y < lut_tile_height; ++sub_y) {
                    for (int sub_x = 0; sub_x < lut_tile_width; ++sub_x) {
                        const int char_index = state.getTileCharIndex(tile_index, sub_x, sub_y);
                        if (char_index >= 0 && char_index < 256 && char_to_tile[static_cast<size_t>(char_index)] < 0) {
                            char_to_tile[static_cast<size_t>(char_index)] = tile_index;
                        }
                    }
                }
            }
        }
    }

    // Top 8 rows (columns 0..31): per-char or per-tile foreground color for charset glyphs 0..255.
    for (int row = 0; row < kC64CharsetRows; ++row) {
        for (int col = 0; col < kC64CharsetCols; ++col) {
            const int char_index = row * kC64CharsetCols + col;
            const size_t offset = static_cast<size_t>(row * kC64ScreenCols + col);
            if (is_per_char_def) {
                color_ram[offset] = static_cast<uint8_t>(
                    static_cast<unsigned int>(state.getColorForPenForChar(State::PEN_FOREGROUND, char_index)) & 0x0FU);
            } else {
                const int tile_index = use_arbitrary_lut
                    ? char_to_tile[static_cast<size_t>(char_index)]
                    : state.getTileIndexFromCharIndex(char_index);
                if (tile_index >= 0 && tile_index < static_cast<int>(tile_colors.size())) {
                    color_ram[offset] = static_cast<uint8_t>(
                        tile_colors[static_cast<size_t>(tile_index)] & 0x0FU);
                }
            }
        }
    }

    if (!HasValidTileGeometry(tile_properties)) {
        return color_ram;
    }

    const int tile_width = tile_properties.size.width();
    const int tile_height = tile_properties.size.height();
    const int max_tiles = state.maxTiles();

    int col = 0;
    int row = kC64TileStartRow;

    for (int tile_index = 0; tile_index < max_tiles; ++tile_index) {
        if (col + tile_width > kC64TileGridCols) {
            col = 0;
            row += tile_height;
        }
        if (col + tile_width > kC64ScreenCols || row + tile_height > kC64ScreenRows) {
            break;
        }

        if (!is_per_char_def && tile_index >= static_cast<int>(tile_colors.size())) {
            break;
        }
        const uint8_t tile_color = is_per_char_def
            ? uint8_t { 0x08U }
            : static_cast<uint8_t>(tile_colors[static_cast<size_t>(tile_index)] & 0x0FU);
        for (int cell_y = 0; cell_y < tile_height; ++cell_y) {
            for (int cell_x = 0; cell_x < tile_width; ++cell_x) {
                const size_t offset = static_cast<size_t>((row + cell_y) * kC64ScreenCols + (col + cell_x));
                if (is_per_char_def) {
                    const int char_index = state.getTileCharIndex(tile_index, cell_x, cell_y);
                    color_ram[offset] = (char_index >= 0)
                        ? static_cast<uint8_t>(
                              static_cast<unsigned int>(state.getColorForPenForChar(State::PEN_FOREGROUND, char_index))
                              & 0x0FU)
                        : uint8_t { 0x08U };
                } else {
                    color_ram[offset] = tile_color;
                }
            }
        }

        col += tile_width;
    }

    return color_ram;
}

} // namespace vchar64
