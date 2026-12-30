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

#include "core/documentimagerenderer.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

#include <QColor>
#include <QImage>
#include <QPoint>
#include <QRgb>
#include <QSize>

#include "palette.h"
#include "state.h"

namespace {

// Hard 256 MiB memory ceiling for headless PNG rasterization (renderTileset and renderMap).
constexpr uint64_t kMaxRenderedImageBytes = 256ULL * 1024ULL * 1024ULL;

// Resolved VIC-II pen colors for a single character or shared tile across all 5 VIC-II modes.
struct ResolvedCharColors {
    bool is_multicolor = false;
    bool is_ecm = false;
    QRgb background_rgb = qRgba(0, 0, 0, 0);
    QRgb foreground_hires_rgb = qRgba(0, 0, 0, 255);
    std::array<QRgb, 4> multicolor_palette { };
    std::array<QRgb, 4> ecm_backgrounds { };
};

// Checks ARGB32 image dimensions in 64-bit division form to prevent 32-bit int
// overflow and enforce the 256 MiB headless render cap.
[[nodiscard]] bool IsWithinImageBudget(uint64_t width_px, uint64_t height_px) noexcept
{
    const uint64_t max_int = static_cast<uint64_t>(std::numeric_limits<int>::max());
    if (width_px == 0ULL || height_px == 0ULL
        || width_px > max_int || height_px > max_int) {
        return false;
    }
    return (width_px * 4ULL) <= (kMaxRenderedImageBytes / height_px);
}

// Returns true when `image` is a non-null 32-bit ARGB/RGB raster surface whose
// scanlines can be safely written as `QRgb*` words.
[[nodiscard]] bool IsSupportedArgb32Target(const QImage& image) noexcept
{
    if (image.isNull()) {
        return false;
    }
    const QImage::Format format = image.format();
    return (format == QImage::Format_ARGB32)
        || (format == QImage::Format_ARGB32_Premultiplied)
        || (format == QImage::Format_RGB32);
}

// Resolves global pen `pen` (0..4) for `map_index` and optional `room_index`
// using the 3-tier hierarchy: Room override -> Map override -> Project base pen.
[[nodiscard]] int ResolveGlobalPenForRoom(
    const State& state,
    int pen,
    int map_index,
    int room_index = -1) noexcept
{
    if (pen < 0 || pen >= State::PEN_MAX) {
        return 0;
    }
    if (room_index >= 0) {
        return static_cast<int>(state.effectivePenColorForRoom(pen, room_index, map_index));
    }
    if (map_index < 0) {
        return state.getGlobalColorForPen(pen);
    }
    const State::MapColorOverride& override_config = state.mapColorOverride(map_index);
    if (override_config.enabled) {
        return static_cast<int>(override_config.penColors[static_cast<size_t>(pen)] & 0x0FU);
    }
    return static_cast<int>(state.basePenColor(pen));
}

// Returns the ARGB32 fill color for pen 00 (transparent black or the room/map/state background).
// All palette colors have alpha == 255, so straight ARGB32 and premultiplied ARGB32 are identical.
[[nodiscard]] QRgb ResolveBackgroundRgb(
    const State& state,
    bool transparent_background,
    int map_index = -1,
    int room_index = -1)
{
    if (transparent_background) {
        return qRgba(0, 0, 0, 0);
    }
    return Palette::getColor(ResolveGlobalPenForRoom(state, State::PEN_BACKGROUND, map_index, room_index)).rgba();
}

// Resolves all active VIC-II pen RGB colors for one character or tile across all 5 VIC-II modes
// using the target bank's own mode, foreground color mode, and color buffers.
// Pass `char_index < 0` to resolve shared tile-level colors without PER_CHAR_DEF lookup.
// Pass `map_index >= 0` and/or `room_index >= 0` to resolve map/room color overrides.
[[nodiscard]] ResolvedCharColors ResolveCharColors(
    const State& state,
    int char_index,
    int tile_index,
    bool transparent_background,
    int forced_foreground_color,
    int forced_screen_color,
    int map_index = -1,
    int room_index = -1,
    int bank_index = -1)
{
    ResolvedCharColors colors;
    const int resolved_bank = (bank_index >= 0) ? bank_index : state.activeBankIndex();
    const State::CharacterMode bank_mode = state.characterModeForBank(resolved_bank);
    const State::ForegroundColorMode fg_mode = state.foregroundColorModeForBank(resolved_bank);
    const bool use_per_char_def = (char_index >= 0)
        && (forced_foreground_color < 0)
        && (fg_mode == State::FOREGROUND_COLOR_PER_CHAR_DEF);
    const bool is_per_tile = (fg_mode == State::FOREGROUND_COLOR_PER_TILE);
    const int resolved_tile_index = (tile_index >= 0)
        ? tile_index
        : ((resolved_bank == state.activeBankIndex()) ? state.getTileIndex() : 0);

    if (bank_mode == State::CHARACTER_MODE_BITMAP_HIRES) {
        int vmx_hi = 0;
        int vmx_lo = 0;
        if (forced_screen_color >= 0) {
            vmx_hi = static_cast<int>((static_cast<unsigned int>(forced_screen_color) >> 4U) & 0x0FU);
            vmx_lo = static_cast<int>(static_cast<unsigned int>(forced_screen_color) & 0x0FU);
        } else if (use_per_char_def) {
            const uint8_t screen_color = state.getScreenColorForCharInBank(resolved_bank, char_index);
            vmx_hi = static_cast<int>((static_cast<unsigned int>(screen_color) >> 4U) & 0x0FU);
            vmx_lo = static_cast<int>(static_cast<unsigned int>(screen_color) & 0x0FU);
        } else if (is_per_tile) {
            const uint8_t screen_color = state.getScreenColorForTileInBank(resolved_bank, resolved_tile_index);
            vmx_hi = static_cast<int>((static_cast<unsigned int>(screen_color) >> 4U) & 0x0FU);
            vmx_lo = static_cast<int>(static_cast<unsigned int>(screen_color) & 0x0FU);
        } else {
            vmx_hi = ResolveGlobalPenForRoom(state, State::PEN_MULTICOLOR1, map_index, room_index);
            vmx_lo = ResolveGlobalPenForRoom(state, State::PEN_MULTICOLOR2, map_index, room_index);
        }
        colors.background_rgb = transparent_background
            ? qRgba(0, 0, 0, 0)
            : Palette::getColor(vmx_lo).rgba();
        colors.foreground_hires_rgb = Palette::getColor(vmx_hi).rgba();
        return colors;
    }

    if (bank_mode == State::CHARACTER_MODE_BITMAP_MULTICOLOR) {
        colors.is_multicolor = true;
        int vmx_hi = 0;
        int vmx_lo = 0;
        if (forced_screen_color >= 0) {
            vmx_hi = static_cast<int>((static_cast<unsigned int>(forced_screen_color) >> 4U) & 0x0FU);
            vmx_lo = static_cast<int>(static_cast<unsigned int>(forced_screen_color) & 0x0FU);
        } else if (use_per_char_def) {
            const uint8_t screen_color = state.getScreenColorForCharInBank(resolved_bank, char_index);
            vmx_hi = static_cast<int>((static_cast<unsigned int>(screen_color) >> 4U) & 0x0FU);
            vmx_lo = static_cast<int>(static_cast<unsigned int>(screen_color) & 0x0FU);
        } else if (is_per_tile) {
            const uint8_t screen_color = state.getScreenColorForTileInBank(resolved_bank, resolved_tile_index);
            vmx_hi = static_cast<int>((static_cast<unsigned int>(screen_color) >> 4U) & 0x0FU);
            vmx_lo = static_cast<int>(static_cast<unsigned int>(screen_color) & 0x0FU);
        } else {
            vmx_hi = ResolveGlobalPenForRoom(state, State::PEN_MULTICOLOR1, map_index, room_index);
            vmx_lo = ResolveGlobalPenForRoom(state, State::PEN_MULTICOLOR2, map_index, room_index);
        }
        // Bitmap Multicolor uses full 4-bit Color RAM (0..15) with no bit-3 gating.
        const int cmx_lo = (forced_foreground_color >= 0)
            ? static_cast<int>(static_cast<unsigned int>(forced_foreground_color) & 0x0FU)
            : (use_per_char_def
                      ? state.getColorForCharInBank(resolved_bank, char_index)
                      : (is_per_tile
                                ? state.getColorForTileInBank(resolved_bank, resolved_tile_index)
                                : ResolveGlobalPenForRoom(state, State::PEN_FOREGROUND, map_index, room_index)));
        colors.background_rgb = ResolveBackgroundRgb(state, transparent_background, map_index, room_index);
        colors.multicolor_palette = {
            colors.background_rgb,
            Palette::getColor(vmx_hi).rgba(),
            Palette::getColor(vmx_lo).rgba(),
            Palette::getColor(cmx_lo).rgba(),
        };
        return colors;
    }

    const int raw_foreground = (forced_foreground_color >= 0)
        ? static_cast<int>(static_cast<unsigned int>(forced_foreground_color) & 0x0FU)
        : (use_per_char_def
                  ? state.getColorForCharInBank(resolved_bank, char_index)
                  : (is_per_tile
                            ? state.getColorForTileInBank(resolved_bank, resolved_tile_index)
                            : ResolveGlobalPenForRoom(state, State::PEN_FOREGROUND, map_index, room_index)));
    colors.is_multicolor = (bank_mode == State::CHARACTER_MODE_MULTICOLOR) && (raw_foreground >= 8);

    const QRgb base_background_rgb = ResolveBackgroundRgb(state, transparent_background, map_index, room_index);
    const QRgb multicolor1_rgb = Palette::getColor(
        ResolveGlobalPenForRoom(state, State::PEN_MULTICOLOR1, map_index, room_index))
                                     .rgba();
    const QRgb multicolor2_rgb = Palette::getColor(
        ResolveGlobalPenForRoom(state, State::PEN_MULTICOLOR2, map_index, room_index))
                                     .rgba();

    colors.is_ecm = (bank_mode == State::CHARACTER_MODE_EXTENDED_COLOR);
    if (colors.is_ecm) {
        // ECM banks #1..#3 ($D022..$D024) stay opaque even when transparent_background is true.
        colors.ecm_backgrounds = {
            base_background_rgb,
            multicolor1_rgb,
            multicolor2_rgb,
            Palette::getColor(ResolveGlobalPenForRoom(state, State::PEN_BACKGROUND3, map_index, room_index)).rgba(),
        };
        const size_t bank = (char_index >= 0)
            ? static_cast<size_t>((static_cast<unsigned int>(char_index) >> 6U) & 0x03U)
            : 0U;
        colors.background_rgb = colors.ecm_backgrounds[bank];
    } else {
        colors.background_rgb = base_background_rgb;
    }

    colors.foreground_hires_rgb = Palette::getColor(raw_foreground).rgba();
    // VIC-II multicolor character mode restricts foreground Color RAM to pens 0..7.
    const QRgb foreground_multicolor_rgb = Palette::getColor(
        static_cast<int>(static_cast<unsigned int>(raw_foreground) & 0x07U))
                                               .rgba();
    colors.multicolor_palette = {
        colors.background_rgb,
        multicolor1_rgb,
        multicolor2_rgb,
        foreground_multicolor_rgb,
    };
    return colors;
}

// Writes one 8x8 glyph from caller-supplied `glyph_bytes` into a validated
// 32-bit `image` rect at `(dest_pixel_x, dest_pixel_y)` using pre-resolved
// `colors`.
void BlitGlyphBytesWithResolvedColors(
    QImage& image,
    int dest_pixel_x,
    int dest_pixel_y,
    const uint8_t glyph_bytes[8],
    int char_index,
    const ResolvedCharColors& colors)
{
    if (!IsSupportedArgb32Target(image) || glyph_bytes == nullptr
        || dest_pixel_x < 0 || dest_pixel_y < 0
        || dest_pixel_x + 8 > image.width() || dest_pixel_y + 8 > image.height()) {
        return;
    }
    const QRgb background_rgb = (colors.is_ecm && char_index >= 0)
        ? colors.ecm_backgrounds[static_cast<size_t>((static_cast<unsigned int>(char_index) >> 6U) & 0x03U)]
        : colors.background_rgb;

    for (int row = 0; row < 8; ++row) {
        const uint8_t row_byte = glyph_bytes[row];
        QRgb* const scanline = static_cast<QRgb*>(static_cast<void*>(image.scanLine(dest_pixel_y + row)));
        QRgb* dest_pixels = scanline + dest_pixel_x;

        if (colors.is_multicolor) {
            for (unsigned int pair_index = 0; pair_index < 4U; ++pair_index) {
                const unsigned int shift = 6U - (pair_index * 2U);
                const size_t pen_bits = static_cast<size_t>((row_byte >> shift) & 0x03U);
                const QRgb pixel_rgb = colors.multicolor_palette[pen_bits];
                dest_pixels[pair_index * 2U] = pixel_rgb;
                dest_pixels[pair_index * 2U + 1U] = pixel_rgb;
            }
        } else {
            for (unsigned int bit = 0; bit < 8U; ++bit) {
                const bool is_pixel_set = ((row_byte >> (7U - bit)) & 0x01U) != 0U;
                dest_pixels[bit] = is_pixel_set ? colors.foreground_hires_rgb : background_rgb;
            }
        }
    }
}

// Rasterizes one 8x8 glyph using pre-resolved `colors`, filling overflow sub-cells with
// `colors.background_rgb` so reused tile atlas slots never leak stale pixels.
void BlitCharWithResolvedColors(
    const State& state,
    QImage& image,
    int dest_pixel_x,
    int dest_pixel_y,
    int char_index,
    const ResolvedCharColors& colors,
    int bank_index = -1)
{
    if (!IsSupportedArgb32Target(image) || dest_pixel_x < 0 || dest_pixel_y < 0
        || dest_pixel_x + 8 > image.width() || dest_pixel_y + 8 > image.height()) {
        return;
    }

    const auto fill_background = [&](QRgb fill_rgb) {
        for (int row = 0; row < 8; ++row) {
            QRgb* const scanline = static_cast<QRgb*>(static_cast<void*>(image.scanLine(dest_pixel_y + row)));
            std::fill_n(scanline + dest_pixel_x, 8, fill_rgb);
        }
    };

    const int resolved_bank = (bank_index >= 0) ? bank_index : state.activeBankIndex();
    if (char_index < 0 || char_index >= state.activeCharCountForBank(resolved_bank)) {
        fill_background(colors.background_rgb);
        return;
    }

    const State::CharsetBuffer& charset = state.getCharsetBufferForBank(resolved_bank);
    const int physical_char = state.effectiveCharIndexForBank(resolved_bank, char_index);
    const size_t char_byte_base = static_cast<size_t>(physical_char) * 8U;
    if (physical_char < 0 || char_byte_base + 8U > charset.size()) {
        fill_background(colors.background_rgb);
        return;
    }

    BlitGlyphBytesWithResolvedColors(
        image,
        dest_pixel_x,
        dest_pixel_y,
        charset.data() + char_byte_base,
        char_index,
        colors);
}

// Rasterizes all `tile_width x tile_height` sub-characters of `tile_index`
// using optional per-room, per-map, and per-bank overrides (active bank when < 0).
void DrawTileToImageForMap(
    const State& state,
    QImage& image,
    int dest_pixel_x,
    int dest_pixel_y,
    int tile_index,
    int tile_width,
    int tile_height,
    bool transparent_background,
    int forced_foreground_color,
    int forced_screen_color,
    int map_index,
    int room_index = -1,
    int bank_index = -1)
{
    if (image.isNull()) {
        return;
    }

    const int resolved_bank = (bank_index >= 0) ? bank_index : state.activeBankIndex();
    const bool use_per_char_def = (forced_foreground_color < 0)
        && (state.foregroundColorModeForBank(resolved_bank) == State::FOREGROUND_COLOR_PER_CHAR_DEF);
    const ResolvedCharColors shared_colors = use_per_char_def
        ? ResolvedCharColors { }
        : ResolveCharColors(
              state,
              -1,
              tile_index,
              transparent_background,
              forced_foreground_color,
              forced_screen_color,
              map_index,
              room_index,
              resolved_bank);

    for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
        for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
            const int char_index = state.getTileCharIndexForBank(resolved_bank, tile_index, sub_x, sub_y);
            const ResolvedCharColors colors = use_per_char_def
                ? ResolveCharColors(
                      state,
                      char_index,
                      tile_index,
                      transparent_background,
                      forced_foreground_color,
                      forced_screen_color,
                      map_index,
                      room_index,
                      resolved_bank)
                : shared_colors;
            BlitCharWithResolvedColors(
                state,
                image,
                dest_pixel_x + sub_x * 8,
                dest_pixel_y + sub_y * 8,
                char_index,
                colors,
                resolved_bank);
        }
    }
}

// Samples representative pixel `(4, 4)` of `char_index` using pre-resolved `colors`,
// falling back to `overflow_background_rgb` when `char_index` is out of bounds.
[[nodiscard]] QRgb SampleCharCenterPixelWithColors(
    const State& state,
    int char_index,
    const ResolvedCharColors& colors,
    QRgb overflow_background_rgb,
    int bank_index = -1)
{
    const int resolved_bank = (bank_index >= 0) ? bank_index : state.activeBankIndex();
    if (char_index < 0 || char_index >= state.activeCharCountForBank(resolved_bank)) {
        return overflow_background_rgb;
    }

    const int physical_char = state.effectiveCharIndexForBank(resolved_bank, char_index);
    const State::CharsetBuffer& charset = state.getCharsetBufferForBank(resolved_bank);
    const size_t char_byte_base = static_cast<size_t>(physical_char) * 8U;
    if (physical_char < 0 || char_byte_base + 8U > charset.size()) {
        return overflow_background_rgb;
    }

    const uint8_t row_byte = charset[char_byte_base + 4U];
    if (colors.is_multicolor) {
        const size_t pen_bits = static_cast<size_t>((static_cast<unsigned int>(row_byte) >> 2U) & 0x03U);
        return colors.multicolor_palette[pen_bits];
    }

    const bool is_pixel_set = ((row_byte >> 3U) & 0x01U) != 0U;
    if (is_pixel_set) {
        return colors.foreground_hires_rgb;
    }
    if (colors.is_ecm) {
        const size_t bank = static_cast<size_t>((static_cast<unsigned int>(char_index) >> 6U) & 0x03U);
        return colors.ecm_backgrounds[bank];
    }
    return colors.background_rgb;
}

// Resolves the owning tile index for `char_index` inside `bank_index`,
// matching `State::getTileIndexFromCharIndex` without mutating or reading
// active-bank state.
[[nodiscard]] int ResolveTileIndexFromCharInBank(
    const State& state,
    int bank_index,
    int char_index) noexcept
{
    const int char_count = std::max(1, state.activeCharCountForBank(bank_index));
    const int clamped_char = std::clamp(char_index, 0, char_count - 1);
    const State::TileProperties tile_properties = state.tilePropertiesForBank(bank_index);
    if (tile_properties.layoutMode == State::TILE_LAYOUT_ARBITRARY) {
        const int target_effective_char = state.effectiveCharIndexForBank(bank_index, clamped_char);
        const int total_tiles = state.maxTilesForBank(bank_index);
        const int tile_width = std::clamp(tile_properties.size.width(), 1, State::MAX_TILE_WIDTH);
        const int tile_height = std::clamp(tile_properties.size.height(), 1, State::MAX_TILE_HEIGHT);
        for (int tile_index = 0; tile_index < total_tiles; ++tile_index) {
            for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
                for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                    const int sub_char = state.getTileCharIndexForBank(bank_index, tile_index, sub_x, sub_y);
                    if (sub_char >= 0 && state.effectiveCharIndexForBank(bank_index, sub_char) == target_effective_char) {
                        return tile_index;
                    }
                }
            }
        }
        return 0;
    }
    return State::formulaTileFromCharIndex(tile_properties, clamped_char, char_count);
}

// Builds a single-pass map from effective character index to the lowest tile index
// referencing it (or -1 if unreferenced) for `bank_index`, avoiding
// O(chars * tiles * tile_area) rescans in Arbitrary layout + FOREGROUND_COLOR_PER_TILE mode.
[[nodiscard]] std::vector<int> BuildFirstTileForEffectiveChar(const State& state, int bank_index)
{
    const bool is_ecm = (state.characterModeForBank(bank_index) == State::CHARACTER_MODE_EXTENDED_COLOR);
    const int pool_size = is_ecm
        ? State::ECM_CHAR_COUNT
        : std::max(1, state.activeCharCountForBank(bank_index));
    std::vector<int> first_tile(static_cast<size_t>(pool_size), -1);

    const State::TileProperties tile_properties = state.tilePropertiesForBank(bank_index);
    const int tile_width = std::clamp(tile_properties.size.width(), 1, State::MAX_TILE_WIDTH);
    const int tile_height = std::clamp(tile_properties.size.height(), 1, State::MAX_TILE_HEIGHT);
    const int max_tiles = std::max(1, state.maxTilesForBank(bank_index));

    for (int tile_index = 0; tile_index < max_tiles; ++tile_index) {
        for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
            for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                const int sub_char = state.getTileCharIndexForBank(bank_index, tile_index, sub_x, sub_y);
                if (sub_char < 0) {
                    continue;
                }
                const int effective_char = state.effectiveCharIndexForBank(bank_index, sub_char);
                if (effective_char >= 0 && effective_char < pool_size
                    && first_tile[static_cast<size_t>(effective_char)] < 0) {
                    first_tile[static_cast<size_t>(effective_char)] = tile_index;
                }
            }
        }
    }
    return first_tile;
}

} // namespace

QImage DocumentImageRenderer::renderCharset(
    const State& state,
    bool transparent_background,
    int room_index,
    int columns,
    int max_chars,
    int bank_index)
{
    const int resolved_bank = (bank_index >= 0) ? bank_index : state.activeBankIndex();
    const int resolved_columns = std::max(1, columns);
    const int active_chars = (max_chars > 0) ? max_chars : std::max(1, state.activeCharCountForBank(resolved_bank));
    const int rows = std::max(1, (active_chars + resolved_columns - 1) / resolved_columns);

    QImage image(resolved_columns * 8, rows * 8, QImage::Format_ARGB32);
    if (image.isNull()) {
        return QImage { };
    }
    image.fill(ResolveBackgroundRgb(state, transparent_background, -1, room_index));

    const bool is_bitmap = state.isBitmapModeForBank(resolved_bank);
    const bool use_bitmap_tile_colors = is_bitmap && (max_chars > 0);
    const bool is_per_tile = (state.foregroundColorModeForBank(resolved_bank) == State::FOREGROUND_COLOR_PER_TILE);
    const bool needs_arbitrary_lookup = !use_bitmap_tile_colors
        && is_per_tile
        && state.isArbitraryTileLayoutForBank(resolved_bank);
    const std::vector<int> first_tile_for_char = needs_arbitrary_lookup
        ? BuildFirstTileForEffectiveChar(state, resolved_bank)
        : std::vector<int> { };

    for (int char_index = 0; char_index < active_chars; ++char_index) {
        const int col = char_index % resolved_columns;
        const int row = char_index / resolved_columns;
        if (use_bitmap_tile_colors) {
            const int forced_foreground = state.getColorForTileInBank(resolved_bank, char_index);
            const int forced_screen = static_cast<int>(state.getScreenColorForTileInBank(resolved_bank, char_index));
            drawCharToImage(
                state,
                image,
                col * 8,
                row * 8,
                char_index,
                char_index,
                transparent_background,
                forced_foreground,
                forced_screen,
                room_index,
                resolved_bank);
            continue;
        }
        int tile_index = 0;
        if (needs_arbitrary_lookup) {
            const int effective_char = state.effectiveCharIndexForBank(resolved_bank, char_index);
            if (effective_char >= 0 && static_cast<size_t>(effective_char) < first_tile_for_char.size()
                && first_tile_for_char[static_cast<size_t>(effective_char)] >= 0) {
                tile_index = first_tile_for_char[static_cast<size_t>(effective_char)];
            }
        } else if (is_per_tile) {
            tile_index = ResolveTileIndexFromCharInBank(state, resolved_bank, char_index);
        }
        drawCharToImage(
            state,
            image,
            col * 8,
            row * 8,
            char_index,
            tile_index,
            transparent_background,
            -1,
            -1,
            room_index,
            resolved_bank);
    }
    return image;
}

QImage DocumentImageRenderer::renderTileset(
    const State& state,
    bool transparent_background,
    int bank_index)
{
    constexpr int kBaseCharColumns = 32;
    const int resolved_bank = (bank_index >= 0) ? bank_index : state.activeBankIndex();
    const State::TileProperties tile_properties = state.tilePropertiesForBank(resolved_bank);
    const int tile_width = std::clamp(tile_properties.size.width(), 1, State::MAX_TILE_WIDTH);
    const int tile_height = std::clamp(tile_properties.size.height(), 1, State::MAX_TILE_HEIGHT);

    const int tile_columns = std::max(1, kBaseCharColumns / tile_width);
    const int max_tiles = std::max(1, state.maxTilesForBank(resolved_bank));
    const int tile_rows = std::max(1, (max_tiles + tile_columns - 1) / tile_columns);

    const uint64_t width_px = static_cast<uint64_t>(tile_columns)
        * static_cast<uint64_t>(tile_width)
        * 8ULL;
    const uint64_t height_px = static_cast<uint64_t>(tile_rows)
        * static_cast<uint64_t>(tile_height)
        * 8ULL;
    if (!IsWithinImageBudget(width_px, height_px)) {
        return QImage { };
    }

    QImage image(
        static_cast<int>(width_px),
        static_cast<int>(height_px),
        QImage::Format_ARGB32);
    if (image.isNull()) {
        return QImage { };
    }
    image.fill(ResolveBackgroundRgb(state, transparent_background));

    for (int tile_index = 0; tile_index < max_tiles; ++tile_index) {
        const int tile_x = (tile_index % tile_columns) * tile_width * 8;
        const int tile_y = (tile_index / tile_columns) * tile_height * 8;
        drawTileToImage(
            state,
            image,
            tile_x,
            tile_y,
            tile_index,
            tile_width,
            tile_height,
            transparent_background,
            -1,
            -1,
            -1,
            resolved_bank);
    }
    return image;
}

QImage DocumentImageRenderer::renderMap(const State& state, int map_index, bool transparent_background)
{
    // Clamp map_index before querying dimensions so heterogeneous multi-map
    // projects render non-active maps at their own per-map size.
    const int clamped_map_index = std::clamp(map_index, 0, state.getMapCount() - 1);
    const QSize map_size = state.getMapSize(clamped_map_index);
    const int map_width = std::max(1, map_size.width());
    const int map_height = std::max(1, map_size.height());

    const State::TileProperties tile_properties = state.tilePropertiesForMap(clamped_map_index);
    const int tile_width = std::clamp(tile_properties.size.width(), 1, State::MAX_TILE_WIDTH);
    const int tile_height = std::clamp(tile_properties.size.height(), 1, State::MAX_TILE_HEIGHT);
    const int tile_pixel_width = tile_width * 8;
    const int tile_pixel_height = tile_height * 8;

    const uint64_t width_px = static_cast<uint64_t>(map_width)
        * static_cast<uint64_t>(tile_pixel_width);
    const uint64_t height_px = static_cast<uint64_t>(map_height)
        * static_cast<uint64_t>(tile_pixel_height);
    if (!IsWithinImageBudget(width_px, height_px)) {
        return QImage { };
    }

    QImage image(
        static_cast<int>(width_px),
        static_cast<int>(height_px),
        QImage::Format_ARGB32);
    if (image.isNull()) {
        return QImage { };
    }
    image.fill(ResolveBackgroundRgb(state, transparent_background, clamped_map_index));

    const bool is_per_char = (state.foregroundColorModeForMap(clamped_map_index) == State::FOREGROUND_COLOR_PER_CHAR);
    const bool is_bitmap = state.isBitmapModeForMap(clamped_map_index);

    for (int map_y = 0; map_y < map_height; ++map_y) {
        for (int map_x = 0; map_x < map_width; ++map_x) {
            const QPoint cell_position(map_x, map_y);
            const int tile_index = state.getTileIndexFromMap(clamped_map_index, cell_position);
            const int forced_foreground = is_per_char
                ? state.getColorFromMap(clamped_map_index, cell_position)
                : -1;
            const int forced_screen_color = (is_per_char && is_bitmap)
                ? state.getScreenColorFromMap(clamped_map_index, cell_position)
                : -1;
            const int room_index = state.roomIndexForCell(cell_position, clamped_map_index);
            const int bank_index = state.effectiveBankForRoom(room_index, clamped_map_index);
            DrawTileToImageForMap(
                state,
                image,
                map_x * tile_pixel_width,
                map_y * tile_pixel_height,
                tile_index,
                tile_width,
                tile_height,
                transparent_background,
                forced_foreground,
                forced_screen_color,
                clamped_map_index,
                room_index,
                bank_index);
        }
    }
    return image;
}

QImage DocumentImageRenderer::renderMap(const State& state, bool transparent_background)
{
    return renderMap(state, state.getMapIndex(), transparent_background);
}

void DocumentImageRenderer::drawCharsetChars(
    const State& state,
    QImage& image,
    const std::vector<int>& char_indices,
    bool transparent_background,
    int room_index)
{
    constexpr int kColumns = 32;
    if (image.isNull() || char_indices.empty()) {
        return;
    }

    const int active_bank = state.activeBankIndex();
    const int active_chars = std::max(1, state.activeCharCount());
    const bool is_per_tile = (state.getForegroundColorMode() == State::FOREGROUND_COLOR_PER_TILE);
    const bool use_lookup_table = is_per_tile && state.isArbitraryTileLayout() && (char_indices.size() > 1U);
    const std::vector<int> first_tile_for_char = use_lookup_table
        ? BuildFirstTileForEffectiveChar(state, active_bank)
        : std::vector<int> { };

    for (const int char_index : char_indices) {
        if (char_index < 0 || char_index >= active_chars) {
            continue;
        }
        const int col = char_index % kColumns;
        const int row = char_index / kColumns;
        int tile_index = 0;
        if (use_lookup_table) {
            const int effective_char = state.effectiveCharIndex(char_index);
            if (effective_char >= 0 && static_cast<size_t>(effective_char) < first_tile_for_char.size()
                && first_tile_for_char[static_cast<size_t>(effective_char)] >= 0) {
                tile_index = first_tile_for_char[static_cast<size_t>(effective_char)];
            }
        } else if (is_per_tile) {
            tile_index = state.getTileIndexFromCharIndex(char_index);
        }
        drawCharToImage(
            state,
            image,
            col * 8,
            row * 8,
            char_index,
            tile_index,
            transparent_background,
            -1,
            -1,
            room_index);
    }
}

void DocumentImageRenderer::drawCharToImage(
    const State& state,
    QImage& image,
    int dest_pixel_x,
    int dest_pixel_y,
    int char_index,
    int tile_index,
    bool transparent_background,
    int forced_foreground_color,
    int forced_screen_color,
    int room_index,
    int bank_index)
{
    const ResolvedCharColors colors = ResolveCharColors(
        state,
        char_index,
        tile_index,
        transparent_background,
        forced_foreground_color,
        forced_screen_color,
        -1,
        room_index,
        bank_index);
    BlitCharWithResolvedColors(state, image, dest_pixel_x, dest_pixel_y, char_index, colors, bank_index);
}

void DocumentImageRenderer::drawCharGlyphToImage(
    const State& state,
    QImage& target,
    int dest_x,
    int dest_y,
    const uint8_t glyph_bytes[8],
    int char_index,
    int tile_index,
    int map_index,
    const QPoint& map_coord,
    int bank_index)
{
    if (!IsSupportedArgb32Target(target) || glyph_bytes == nullptr
        || dest_x < 0 || dest_y < 0
        || dest_x + 8 > target.width() || dest_y + 8 > target.height()) {
        return;
    }

    const int resolved_map_index = (map_index >= 0)
        ? std::clamp(map_index, 0, state.getMapCount() - 1)
        : -1;
    const int effective_map_for_cell = (resolved_map_index >= 0)
        ? resolved_map_index
        : state.getMapIndex();
    const bool has_map_coord = (map_coord.x() >= 0 && map_coord.y() >= 0);
    const int room_index = has_map_coord
        ? state.roomIndexForCell(map_coord, effective_map_for_cell)
        : -1;
    const int resolved_bank_index = (bank_index >= 0)
        ? bank_index
        : (has_map_coord
                  ? state.effectiveBankForRoom(room_index, effective_map_for_cell)
                  : ((resolved_map_index >= 0)
                            ? state.mapBankIndex(resolved_map_index)
                            : state.activeBankIndex()));
    const State::ForegroundColorMode bank_fg_mode = state.foregroundColorModeForBank(resolved_bank_index);
    const int bank_char_count = state.activeCharCountForBank(resolved_bank_index);

    int resolved_tile_index = tile_index;
    if (resolved_tile_index < 0
        && bank_fg_mode == State::FOREGROUND_COLOR_PER_TILE
        && char_index >= 0 && char_index < bank_char_count) {
        resolved_tile_index = ResolveTileIndexFromCharInBank(state, resolved_bank_index, char_index);
    }

    const bool use_per_char = (bank_fg_mode == State::FOREGROUND_COLOR_PER_CHAR) && has_map_coord;
    const int forced_foreground_color = use_per_char
        ? state.getColorFromMap(effective_map_for_cell, map_coord)
        : -1;
    const int forced_screen_color = (use_per_char && state.isBitmapModeForBank(resolved_bank_index))
        ? state.getScreenColorFromMap(effective_map_for_cell, map_coord)
        : -1;

    const ResolvedCharColors colors = ResolveCharColors(
        state,
        char_index,
        resolved_tile_index,
        /*transparent_background=*/false,
        forced_foreground_color,
        forced_screen_color,
        resolved_map_index,
        room_index,
        resolved_bank_index);
    BlitGlyphBytesWithResolvedColors(target, dest_x, dest_y, glyph_bytes, char_index, colors);
}

void DocumentImageRenderer::drawTileToImage(
    const State& state,
    QImage& image,
    int dest_pixel_x,
    int dest_pixel_y,
    int tile_index,
    int tile_width,
    int tile_height,
    bool transparent_background,
    int forced_foreground_color,
    int forced_screen_color,
    int room_index,
    int bank_index)
{
    DrawTileToImageForMap(
        state,
        image,
        dest_pixel_x,
        dest_pixel_y,
        tile_index,
        tile_width,
        tile_height,
        transparent_background,
        forced_foreground_color,
        forced_screen_color,
        /*map_index=*/-1,
        room_index,
        bank_index);
}

QRgb DocumentImageRenderer::sampleTileCenterPixel(
    const State& state,
    int tile_index,
    const QPoint& map_cell,
    bool use_per_char_colors,
    QRgb global_background_rgb)
{
    const int room_index = state.roomIndexForCell(map_cell);
    const int bank_index = state.effectiveBankForRoom(room_index);
    const QRgb resolved_bg_rgb = (room_index >= 0)
        ? Palette::getColor(state.effectivePenColorForRoom(State::PEN_BACKGROUND, room_index)).rgb()
        : global_background_rgb;
    const QSize tile_size = state.tilePropertiesForBank(bank_index).size;
    const int tile_width = std::max(1, tile_size.width());
    const int tile_height = std::max(1, tile_size.height());
    const int char_index = state.getTileCharIndexForBank(bank_index, tile_index, tile_width / 2, tile_height / 2);
    if (char_index < 0 || char_index >= state.activeCharCountForBank(bank_index)) {
        return resolved_bg_rgb;
    }

    const int forced_foreground_color = use_per_char_colors ? state.getColorFromMap(map_cell) : -1;
    const int forced_screen_color = (use_per_char_colors && state.isBitmapModeForBank(bank_index))
        ? state.getScreenColorFromMap(map_cell)
        : -1;
    const ResolvedCharColors colors = ResolveCharColors(
        state,
        char_index,
        tile_index,
        false,
        forced_foreground_color,
        forced_screen_color,
        /*map_index=*/-1,
        room_index,
        bank_index);
    return SampleCharCenterPixelWithColors(state, char_index, colors, resolved_bg_rgb, bank_index);
}

QRgb DocumentImageRenderer::sampleTileCenterPixelForBank(
    const State& state,
    int bank_index,
    int tile_index,
    int room_index)
{
    const int resolved_bank = (bank_index >= 0) ? bank_index : state.activeBankIndex();
    const QRgb resolved_bg_rgb = ResolveBackgroundRgb(
        state,
        /*transparent_background=*/false,
        /*map_index=*/-1,
        room_index);
    const QSize tile_size = state.tilePropertiesForBank(resolved_bank).size;
    const int tile_width = std::max(1, tile_size.width());
    const int tile_height = std::max(1, tile_size.height());
    const int char_index = state.getTileCharIndexForBank(
        resolved_bank,
        tile_index,
        tile_width / 2,
        tile_height / 2);
    if (char_index < 0 || char_index >= state.activeCharCountForBank(resolved_bank)) {
        return resolved_bg_rgb;
    }

    const ResolvedCharColors colors = ResolveCharColors(
        state,
        char_index,
        tile_index,
        /*transparent_background=*/false,
        /*forced_foreground_color=*/-1,
        /*forced_screen_color=*/-1,
        /*map_index=*/-1,
        room_index,
        resolved_bank);
    return SampleCharCenterPixelWithColors(state, char_index, colors, resolved_bg_rgb, resolved_bank);
}

void DocumentImageRenderer::rasterizeTileMicroThumbnail(
    const State& state,
    QImage& micro_buffer,
    int tile_index,
    int tile_width,
    int tile_height,
    int forced_foreground_color,
    int forced_screen_color,
    QRgb global_background_rgb,
    int room_index,
    int bank_index)
{
    if (!IsSupportedArgb32Target(micro_buffer)
        || tile_width <= 0 || tile_height <= 0
        || tile_width > micro_buffer.width() || tile_height > micro_buffer.height()) {
        return;
    }

    const int resolved_bank = (bank_index >= 0) ? bank_index : state.activeBankIndex();
    const QRgb resolved_bg_rgb = (room_index >= 0)
        ? Palette::getColor(state.effectivePenColorForRoom(State::PEN_BACKGROUND, room_index)).rgb()
        : global_background_rgb;
    const bool use_per_char_def = (forced_foreground_color < 0)
        && (state.foregroundColorModeForBank(resolved_bank) == State::FOREGROUND_COLOR_PER_CHAR_DEF);
    const ResolvedCharColors shared_colors = use_per_char_def
        ? ResolvedCharColors { }
        : ResolveCharColors(
              state,
              -1,
              tile_index,
              false,
              forced_foreground_color,
              forced_screen_color,
              /*map_index=*/-1,
              room_index,
              resolved_bank);

    for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
        QRgb* const scanline = static_cast<QRgb*>(static_cast<void*>(micro_buffer.scanLine(sub_y)));
        for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
            const int char_index = state.getTileCharIndexForBank(resolved_bank, tile_index, sub_x, sub_y);
            const ResolvedCharColors colors = use_per_char_def
                ? ResolveCharColors(
                      state,
                      char_index,
                      tile_index,
                      false,
                      forced_foreground_color,
                      forced_screen_color,
                      /*map_index=*/-1,
                      room_index,
                      resolved_bank)
                : shared_colors;
            scanline[sub_x] = SampleCharCenterPixelWithColors(
                state,
                char_index,
                colors,
                resolved_bg_rgb,
                resolved_bank);
        }
    }
}
