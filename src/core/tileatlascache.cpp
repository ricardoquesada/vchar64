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

// CPU scanline rasterizer for the dirty-tracked 16-column VIC-II tile sheet cache.

#include "core/tileatlascache.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include <QColor>
#include <QRgb>

#include "palette.h"

namespace {

struct AtlasContext {
    const State* state = nullptr;
    int palette_index = -1;
    QSize tile_size { 0, 0 };
    int interleaved = 0;
    State::CharacterMode character_mode = State::CHARACTER_MODE_HIRES;
    State::ForegroundColorMode fg_mode = State::FOREGROUND_COLOR_GLOBAL;
    int bg_color = -1;
    int mc1_color = -1;
    int mc2_color = -1;
    int bg3_color = -1;
    int global_fg_color = -1;
};

// Captures the clamped geometry and VIC-II color/mode snapshot from `state`
// and the active palette for atlas invalidation checks.
[[nodiscard]] AtlasContext CaptureAtlasContext(const State& state) noexcept
{
    const State::TileProperties tile_props = state.getTileProperties();
    const int tile_width = std::clamp(tile_props.size.width(), 1, State::MAX_TILE_WIDTH);
    const int tile_height = std::clamp(tile_props.size.height(), 1, State::MAX_TILE_HEIGHT);
    return AtlasContext {
        &state,
        Palette::activePalette(),
        QSize(tile_width, tile_height),
        std::clamp(tile_props.interleaved, 1, 256),
        state.characterMode(),
        state.getForegroundColorMode(),
        state.getGlobalColorForPen(State::PEN_BACKGROUND),
        state.getGlobalColorForPen(State::PEN_MULTICOLOR1),
        state.getGlobalColorForPen(State::PEN_MULTICOLOR2),
        state.getGlobalColorForPen(State::PEN_BACKGROUND3),
        state.getColorForPen(State::PEN_FOREGROUND),
    };
}

// Returns true when the bound document pointer, global palette, tile geometry,
// character/foreground mode, or shared background/multicolor pens changed.
[[nodiscard]] bool HasSharedContextChanged(
    const AtlasContext& cached,
    const AtlasContext& current) noexcept
{
    return (cached.state != current.state)
        || (cached.palette_index != current.palette_index)
        || (cached.tile_size != current.tile_size)
        || (cached.interleaved != current.interleaved)
        || (cached.character_mode != current.character_mode)
        || (cached.fg_mode != current.fg_mode)
        || (cached.bg_color != current.bg_color)
        || (cached.mc1_color != current.mc1_color)
        || (cached.mc2_color != current.mc2_color)
        || (cached.bg3_color != current.bg3_color);
}

// Returns true when the global foreground pen changed outside per-tile color
// mode. In `FOREGROUND_COLOR_GLOBAL` and `FOREGROUND_COLOR_PER_CHAR`, the base
// charset/tileset atlas displays `PEN_FOREGROUND`, whereas `PER_TILE` reads
// per-tile entries from `_tileColors`.
[[nodiscard]] bool HasGlobalForegroundChanged(
    const AtlasContext& cached,
    const AtlasContext& current) noexcept
{
    return (current.fg_mode != State::FOREGROUND_COLOR_PER_TILE)
        && (cached.global_fg_color != current.global_fg_color);
}

} // namespace

void TileAtlasCache::markTileDirty(int tile_index) noexcept
{
    if (tile_index >= 0 && tile_index < kMaxTiles) {
        _dirtyTiles.set(static_cast<size_t>(tile_index));
    }
}

void TileAtlasCache::markAllDirty() noexcept
{
    _allDirty = true;
    _dirtyTiles.set();
}

void TileAtlasCache::sync(const State& state)
{
    const AtlasContext cached {
        _cachedState,
        _cachedPaletteIndex,
        _cachedTileSize,
        _cachedInterleaved,
        _cachedCharacterMode,
        _cachedFgMode,
        _cachedBgColor,
        _cachedMc1Color,
        _cachedMc2Color,
        _cachedBg3Color,
        _cachedGlobalFgColor,
    };
    const AtlasContext current = CaptureAtlasContext(state);
    const int tile_width = current.tile_size.width();
    const int tile_height = current.tile_size.height();
    const int interleaved = current.interleaved;
    const int max_tiles = std::max(1, 256 / (tile_width * tile_height));

    // Detect MDI active-document switches (`_cachedState != &state`), global VIC-II palette
    // switches (`_cachedPaletteIndex != active_palette`), and shared geometry/register changes
    // separately from global foreground pen changes so picking a foreground swatch in
    // PER_CHAR mode updates base `_atlas` without invalidating any of the 16 per-color layers.
    const bool shared_context_changed = HasSharedContextChanged(cached, current);
    const bool global_fg_changed = HasGlobalForegroundChanged(cached, current);

    _tilePixelWidth = tile_width * 8;
    _tilePixelHeight = tile_height * 8;
    _maxTiles = max_tiles;

    const int sheet_rows = std::max(1, (max_tiles + kColumns - 1) / kColumns);
    const QSize required_atlas_size(kColumns * _tilePixelWidth, sheet_rows * _tilePixelHeight);

    // Use Format_ARGB32_Premultiplied so Qt's raster paint engine blits sub-rectangles
    // directly without per-pixel format conversion during QPainter::drawImage().
    if (_atlas.size() != required_atlas_size || _atlas.format() != QImage::Format_ARGB32_Premultiplied) {
        _atlas = QImage(required_atlas_size, QImage::Format_ARGB32_Premultiplied);
        _atlas.fill(0U);
        _allDirty = true;
    }

    // 1. In ECM, tiles across all 4 background banks share the 64 physical glyphs (0..63), so
    // editing one tile invalidates every other tile referencing the same physical glyph(s).
    if (!_allDirty && !shared_context_changed && state.isExtendedColorMode() && _dirtyTiles.any()) {
        const int total_sub_chars = tile_width * tile_height;
        std::bitset<State::ECM_CHAR_COUNT> dirty_physical_chars { };
        for (int tile_index = 0; tile_index < max_tiles; ++tile_index) {
            if (!_dirtyTiles.test(static_cast<size_t>(tile_index))) {
                continue;
            }
            int raw_char = (interleaved == 1) ? (tile_index * total_sub_chars) : tile_index;
            for (int sub_index = 0; sub_index < total_sub_chars; ++sub_index) {
                if (raw_char >= 0 && raw_char < 256) {
                    const size_t physical_char = static_cast<size_t>(static_cast<unsigned int>(raw_char) & 0x3FU);
                    dirty_physical_chars.set(physical_char);
                }
                raw_char += interleaved;
            }
        }
        if (dirty_physical_chars.any()) {
            for (int tile_index = 0; tile_index < max_tiles; ++tile_index) {
                if (_dirtyTiles.test(static_cast<size_t>(tile_index))) {
                    continue;
                }
                int raw_char = (interleaved == 1) ? (tile_index * total_sub_chars) : tile_index;
                for (int sub_index = 0; sub_index < total_sub_chars; ++sub_index) {
                    if (raw_char >= 0 && raw_char < 256) {
                        const size_t physical_char = static_cast<size_t>(static_cast<unsigned int>(raw_char) & 0x3FU);
                        if (dirty_physical_chars.test(physical_char)) {
                            _dirtyTiles.set(static_cast<size_t>(tile_index));
                            break;
                        }
                    }
                    raw_char += interleaved;
                }
            }
        }
    }

    // 2. Propagate ECM-expanded partial _dirtyTiles (or shared context invalidation)
    // to initialized per-color layers BEFORE global_fg_changed sets all _dirtyTiles bits.
    if (_allDirty || shared_context_changed) {
        if (current.fg_mode != State::FOREGROUND_COLOR_PER_CHAR) {
            clearColorLayers();
        } else {
            for (ColorLayer& layer : _colorLayers) {
                if (layer.initialized) {
                    layer.dirty_tiles.set();
                }
            }
        }
    } else if (_dirtyTiles.any()) {
        for (ColorLayer& layer : _colorLayers) {
            if (layer.initialized) {
                layer.dirty_tiles |= _dirtyTiles;
            }
        }
    }

    // 3. Apply full or global-foreground invalidation to the base atlas.
    if (_allDirty || shared_context_changed || global_fg_changed) {
        _dirtyTiles.set();
        _allDirty = false;
        _cachedState = current.state;
        _cachedPaletteIndex = current.palette_index;
        _cachedTileSize = current.tile_size;
        _cachedInterleaved = current.interleaved;
        _cachedCharacterMode = current.character_mode;
        _cachedFgMode = current.fg_mode;
        _cachedBgColor = current.bg_color;
        _cachedMc1Color = current.mc1_color;
        _cachedMc2Color = current.mc2_color;
        _cachedBg3Color = current.bg3_color;
        _cachedGlobalFgColor = current.global_fg_color;
    }

    // 4. Rasterize dirty tiles into base _atlas (using forced_foreground_color = -1).
    int synced_count = 0;
    if (_dirtyTiles.any()) {
        for (int tile_index = 0; tile_index < max_tiles; ++tile_index) {
            if (!_dirtyTiles.test(static_cast<size_t>(tile_index))) {
                continue;
            }
            rasterizeTile(state, _atlas, tile_index, tile_width, tile_height, interleaved, -1);
            _dirtyTiles.reset(static_cast<size_t>(tile_index));
            ++synced_count;
        }
    }
    _dirtyTiles.reset();
    _lastSyncedTileCount = synced_count;
}

const QImage& TileAtlasCache::atlasImageForColor(const State& state, int color)
{
    // Mask to 4 bits and lazily allocate/rasterize only the requested C64 color
    // sheet so unused colors consume zero memory and foreground pen changes only
    // rebuild the base atlas.
    const size_t color_idx = static_cast<size_t>(static_cast<unsigned int>(color) & 0x0FU);
    if (_cachedState != &state || _allDirty || _dirtyTiles.any() || hasContextChanged(state)) {
        sync(state);
    }

    const int sheet_rows = std::max(1, (_maxTiles + kColumns - 1) / kColumns);
    const QSize required_atlas_size(kColumns * _tilePixelWidth, sheet_rows * _tilePixelHeight);

    ColorLayer& layer = _colorLayers[color_idx];
    if (!layer.initialized
        || layer.atlas.size() != required_atlas_size
        || layer.atlas.format() != QImage::Format_ARGB32_Premultiplied) {
        layer.atlas = QImage(required_atlas_size, QImage::Format_ARGB32_Premultiplied);
        layer.atlas.fill(0U);
        layer.dirty_tiles.set();
        layer.initialized = true;
    }

    if (layer.dirty_tiles.any()) {
        const State::TileProperties tile_props = state.getTileProperties();
        const int tile_width = std::clamp(tile_props.size.width(), 1, State::MAX_TILE_WIDTH);
        const int tile_height = std::clamp(tile_props.size.height(), 1, State::MAX_TILE_HEIGHT);
        const int interleaved = std::clamp(tile_props.interleaved, 1, 256);

        for (int tile_index = 0; tile_index < _maxTiles; ++tile_index) {
            if (!layer.dirty_tiles.test(static_cast<size_t>(tile_index))) {
                continue;
            }
            rasterizeTile(
                state,
                layer.atlas,
                tile_index,
                tile_width,
                tile_height,
                interleaved,
                static_cast<int>(color_idx));
        }
        layer.dirty_tiles.reset();
    }

    return layer.atlas;
}

QRect TileAtlasCache::sourceRectForTile(int tile_index) const noexcept
{
    const int safe_max_tiles = std::max(1, _maxTiles);
    const int clamped_tile_index = std::clamp(tile_index, 0, safe_max_tiles - 1);
    const int column = clamped_tile_index % kColumns;
    const int row = clamped_tile_index / kColumns;
    return QRect(column * _tilePixelWidth, row * _tilePixelHeight, _tilePixelWidth, _tilePixelHeight);
}

bool TileAtlasCache::isTileDirty(int tile_index) const noexcept
{
    if (_allDirty) {
        return true;
    }
    if (tile_index < 0 || tile_index >= kMaxTiles) {
        return false;
    }
    return _dirtyTiles.test(static_cast<size_t>(tile_index));
}

bool TileAtlasCache::isColorLayerInitialized(int color) const noexcept
{
    const size_t color_idx = static_cast<size_t>(static_cast<unsigned int>(color) & 0x0FU);
    return _colorLayers[color_idx].initialized;
}

bool TileAtlasCache::hasContextChanged(const State& state) const noexcept
{
    const AtlasContext cached {
        _cachedState,
        _cachedPaletteIndex,
        _cachedTileSize,
        _cachedInterleaved,
        _cachedCharacterMode,
        _cachedFgMode,
        _cachedBgColor,
        _cachedMc1Color,
        _cachedMc2Color,
        _cachedBg3Color,
        _cachedGlobalFgColor,
    };
    const AtlasContext current = CaptureAtlasContext(state);
    return HasSharedContextChanged(cached, current) || HasGlobalForegroundChanged(cached, current);
}

void TileAtlasCache::clearColorLayers() noexcept
{
    for (ColorLayer& layer : _colorLayers) {
        layer.atlas = QImage { };
        layer.dirty_tiles.reset();
        layer.initialized = false;
    }
}

void TileAtlasCache::rasterizeTile(
    const State& state,
    QImage& target_atlas,
    int tile_index,
    int tile_width,
    int tile_height,
    int interleaved,
    int forced_foreground_color)
{
    const State::CharsetBuffer& charset = state.charset();
    const bool is_ecm = state.isExtendedColorMode();
    // When `forced_foreground_color >= 0`, override both the foreground color and
    // the VIC-II Multicolor bit-3 check (`raw_foreground >= 8`) for per-cell
    // rendering; otherwise read `PEN_FOREGROUND` / `_tileColors` for the base atlas.
    const int raw_foreground = (forced_foreground_color >= 0)
        ? static_cast<int>(static_cast<unsigned int>(forced_foreground_color) & 0x0FU)
        : state.getColorForPen(State::PEN_FOREGROUND, tile_index);
    const bool is_multicolor = (forced_foreground_color >= 0)
        ? (state.isMulticolorMode() && (raw_foreground >= 8))
        : state.shouldBeDisplayedInMulticolor2(tile_index);

    const QRgb background_rgb = qPremultiply(
        Palette::getColor(state.getGlobalColorForPen(State::PEN_BACKGROUND)).rgba());
    const QRgb multicolor1_rgb = qPremultiply(
        Palette::getColor(state.getGlobalColorForPen(State::PEN_MULTICOLOR1)).rgba());
    const QRgb multicolor2_rgb = qPremultiply(
        Palette::getColor(state.getGlobalColorForPen(State::PEN_MULTICOLOR2)).rgba());
    const QRgb background3_rgb = qPremultiply(
        Palette::getColor(state.getGlobalColorForPen(State::PEN_BACKGROUND3)).rgba());
    const QRgb foreground_hires_rgb = qPremultiply(Palette::getColor(raw_foreground).rgba());
    // In VIC-II multicolor character mode ($D016 bit 4 == 1 and Color RAM bit 3 == 1),
    // bits 0..2 of Color RAM select one of the lower 8 foreground colors (0..7).
    const QRgb foreground_multicolor_rgb = qPremultiply(
        Palette::getColor(static_cast<int>(static_cast<unsigned int>(raw_foreground) & 0x07U)).rgba());
    const std::array<QRgb, 4> multicolor_palette = {
        background_rgb,
        multicolor1_rgb,
        multicolor2_rgb,
        foreground_multicolor_rgb,
    };
    const std::array<QRgb, 4> ecm_backgrounds = {
        background_rgb,
        multicolor1_rgb,
        multicolor2_rgb,
        background3_rgb,
    };

    const int base_origin_x = (tile_index % kColumns) * _tilePixelWidth;
    const int base_origin_y = (tile_index / kColumns) * _tilePixelHeight;

    int char_index = (interleaved == 1) ? (tile_index * tile_width * tile_height) : tile_index;
    const int total_sub_chars = tile_width * tile_height;

    for (int sub_index = 0; sub_index < total_sub_chars; ++sub_index) {
        if (char_index < 0 || char_index >= 256) {
            char_index += interleaved;
            continue;
        }

        const int physical_char = is_ecm
            ? static_cast<int>(static_cast<unsigned int>(char_index) & 0x3FU)
            : char_index;
        const QRgb sub_bg_rgb = is_ecm
            ? ecm_backgrounds[static_cast<size_t>((static_cast<unsigned int>(char_index) >> 6U) & 0x03U)]
            : background_rgb;

        const int sub_x = (sub_index % tile_width) * 8;
        const int sub_y = (sub_index / tile_width) * 8;
        const size_t char_byte_base = static_cast<size_t>(physical_char) * 8U;

        for (int row = 0; row < 8; ++row) {
            const uint8_t row_byte = charset[char_byte_base + static_cast<size_t>(row)];
            QRgb* const scanline = static_cast<QRgb*>(
                static_cast<void*>(target_atlas.scanLine(base_origin_y + sub_y + row)));
            QRgb* dest_pixels = scanline + base_origin_x + sub_x;

            if (is_multicolor) {
                // Multicolor row: 4 double-wide 2-bit pixels [b7b6 | b5b4 | b3b2 | b1b0].
                for (unsigned int pair_index = 0; pair_index < 4U; ++pair_index) {
                    const unsigned int shift = 6U - (pair_index * 2U);
                    const size_t pen_bits = static_cast<size_t>((row_byte >> shift) & 0x03U);
                    const QRgb pixel_rgb = multicolor_palette[pen_bits];
                    dest_pixels[pair_index * 2U] = pixel_rgb;
                    dest_pixels[pair_index * 2U + 1U] = pixel_rgb;
                }
            } else {
                // Hi-Res / ECM row: 8 single-wide 1-bit pixels [b7 .. b0].
                for (unsigned int bit = 0; bit < 8U; ++bit) {
                    const bool is_pixel_set = ((row_byte >> (7U - bit)) & 0x01U) != 0U;
                    dest_pixels[bit] = is_pixel_set ? foreground_hires_rgb : sub_bg_rgb;
                }
            }
        }

        char_index += interleaved;
    }
}
