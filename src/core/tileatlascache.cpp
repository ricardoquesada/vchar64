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

// CPU scanline rasterizer for the dirty-tracked VIC-II tile sheet cache.

#include "core/tileatlascache.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include <QColor>
#include <QRgb>

#include "palette.h"

// Checks the contiguous tile-sheet pixel count in 64-bit division form to prevent
// integer overflow while enforcing the 64 MiB base-atlas and 16 MiB color-layer caps.
bool TileAtlasCache::canCacheAtlas(const State& state, bool for_color_layer) noexcept
{
    const State::TileProperties tile_props = state.getTileProperties();
    const int tile_width = std::clamp(tile_props.size.width(), 1, State::MAX_TILE_WIDTH);
    const int tile_height = std::clamp(tile_props.size.height(), 1, State::MAX_TILE_HEIGHT);
    const int max_tiles = std::clamp(state.maxTiles(), 1, kMaxTiles);
    const int columns = (max_tiles > 1024) ? 64 : ((max_tiles > 256) ? 32 : 16);
    const int sheet_rows = std::max(1, (max_tiles + columns - 1) / columns);

    const uint64_t width_px = static_cast<uint64_t>(columns)
        * static_cast<uint64_t>(tile_width)
        * 8ULL;
    const uint64_t height_px = static_cast<uint64_t>(sheet_rows)
        * static_cast<uint64_t>(tile_height)
        * 8ULL;
    if (width_px == 0ULL || height_px == 0ULL) {
        return false;
    }

    const uint64_t limit_px = for_color_layer
        ? static_cast<uint64_t>(kMaxColorLayerPixels)
        : static_cast<uint64_t>(kMaxAtlasPixels);
    return width_px <= (limit_px / height_px);
}

void TileAtlasCache::markTileDirty(int tile_index) noexcept
{
    if (tile_index >= 0 && tile_index < kMaxTiles) {
        const size_t idx = static_cast<size_t>(tile_index);
        _dirtyTiles.set(idx);
        _tilesToExpandChars.set(idx);
    }
}

void TileAtlasCache::markCharDirty(int effective_char) noexcept
{
    if (_allDirty || effective_char < 0
        || static_cast<size_t>(effective_char) >= _charToTiles.size()) {
        return;
    }
    const std::vector<uint16_t>& referencing_tiles = _charToTiles[static_cast<size_t>(effective_char)];
    for (const uint16_t tile_id : referencing_tiles) {
        if (static_cast<int>(tile_id) < kMaxTiles) {
            _dirtyTiles.set(static_cast<size_t>(tile_id));
        }
    }
}

void TileAtlasCache::markTilesDirtyForChars(int first_char, int char_count, const State& state) noexcept
{
    if (_allDirty || _cachedContext.state != &state) {
        markAllDirty();
        return;
    }
    if (char_count <= 0 || !canCacheAtlas(state, false)) {
        return;
    }

    const State::TileProperties tile_props = state.getTileProperties();
    const int active_tile_count = std::clamp(state.maxTiles(), 1, kMaxTiles);
    const int active_char_count = std::clamp(state.activeCharCount(), 1, State::kMaxBitmapChars);
    if (_cachedTileTableRevision != state.tileTableRevision()
        || _cachedContext.characterMode != state.characterMode()
        || _cachedContext.layoutMode != tile_props.layoutMode
        || _cachedContext.tileCount != active_tile_count
        || _cachedContext.activeCharCount != active_char_count
        || _cachedContext.tileSize != tile_props.size
        || _cachedContext.interleaved != std::clamp(tile_props.interleaved, 1, State::kMaxBitmapChars)
        || _charToTiles.empty()) {
        rebuildReverseIndex(state);
    }

    std::bitset<State::kMaxBitmapChars> visited_chars { };
    for (int offset = 0; offset < char_count; ++offset) {
        const int raw_char = first_char + offset;
        if (raw_char < 0 || raw_char >= active_char_count) {
            continue;
        }
        const int effective_char = state.effectiveCharIndex(raw_char);
        if (effective_char < 0 || effective_char >= active_char_count) {
            continue;
        }
        const size_t effective_idx = static_cast<size_t>(effective_char);
        if (!visited_chars.test(effective_idx)) {
            visited_chars.set(effective_idx);
            markCharDirty(effective_char);
        }
    }
}

void TileAtlasCache::markAllDirty() noexcept
{
    _allDirty = true;
    _dirtyTiles.set();
    _tilesToExpandChars.reset();
}

void TileAtlasCache::clearColorLayers() noexcept
{
    for (ColorLayer& layer : _colorLayers) {
        layer.atlas = QImage { };
        layer.dirty_tiles.reset();
        layer.initialized = false;
    }
}

void TileAtlasCache::clear() noexcept
{
    _atlas = QImage { };
    clearColorLayers();
    std::vector<std::vector<uint16_t>>().swap(_charToTiles);
    _cachedContext = AtlasContext { };
    _cachedTileTableRevision = 0ULL;
    _allDirty = true;
    _dirtyTiles.set();
    _tilesToExpandChars.reset();
    _columns = 16;
    _maxTiles = kMaxTiles;
    _tilePixelWidth = 8;
    _tilePixelHeight = 8;
    _lastSyncedTileCount = 0;
}

void TileAtlasCache::sync(const State& state)
{
    const AtlasContext current = captureAtlasContext(state);
    const int tile_width = current.tileSize.width();
    const int tile_height = current.tileSize.height();
    const int max_tiles = current.tileCount;
    const int columns = (max_tiles > 1024) ? 64 : ((max_tiles > 256) ? 32 : 16);

    // Detect MDI active-document switches (`_cachedContext.state != &state`), global VIC-II
    // palette switches (`_cachedContext.paletteIndex != active_palette`), and shared geometry /
    // register changes separately from global foreground pen changes so picking a foreground
    // swatch in PER_CHAR mode updates base `_atlas` without invalidating any of the 16 per-color layers.
    const bool shared_context_changed = hasSharedContextChanged(_cachedContext, current);
    const bool global_fg_changed = hasGlobalForegroundChanged(_cachedContext, current);

    _columns = columns;
    _tilePixelWidth = tile_width * 8;
    _tilePixelHeight = tile_height * 8;
    _maxTiles = max_tiles;

    // Release cached sheets and skip `_charToTiles` before allocating when the tile sheet
    // exceeds the 64 MiB base-atlas cap (for example, 4,096 tiles at 32x32 characters).
    if (!canCacheAtlas(state, false)) {
        _atlas = QImage { };
        clearColorLayers();
        _charToTiles.clear();
        _cachedContext = current;
        _cachedTileTableRevision = state.tileTableRevision();
        _allDirty = false;
        _dirtyTiles.reset();
        _tilesToExpandChars.reset();
        _lastSyncedTileCount = 0;
        return;
    }

    const int sheet_rows = std::max(1, (max_tiles + _columns - 1) / _columns);
    const QSize required_atlas_size(_columns * _tilePixelWidth, sheet_rows * _tilePixelHeight);

    // Use Format_ARGB32_Premultiplied so Qt's raster paint engine blits sub-rectangles
    // directly without per-pixel format conversion during QPainter::drawImage().
    if (_atlas.size() != required_atlas_size || _atlas.format() != QImage::Format_ARGB32_Premultiplied) {
        _atlas = QImage(required_atlas_size, QImage::Format_ARGB32_Premultiplied);
        if (_atlas.isNull()) {
            // Reset cached context and revision on allocation failure so a later
            // successful sync() rebuilds `_charToTiles` and restores sibling-tile updates.
            clearColorLayers();
            _charToTiles.clear();
            _cachedContext = AtlasContext { };
            _cachedTileTableRevision = 0ULL;
            _allDirty = true;
            _dirtyTiles.set();
            _tilesToExpandChars.reset();
            _lastSyncedTileCount = 0;
            return;
        }
        _atlas.fill(0U);
        _allDirty = true;
    }

    if (_cachedContext.state != &state
        || shared_context_changed
        || _cachedTileTableRevision != state.tileTableRevision()
        || _charToTiles.empty()) {
        rebuildReverseIndex(state);
    }

    // 1. Expand per-tile dirty flags (`markTileDirty()`) across sibling tiles sharing any
    // referenced physical glyph in ECM or Arbitrary layout mode. `markTilesDirtyForChars()`
    // already resolves exact tiles via `_charToTiles` and leaves `_tilesToExpandChars` clear.
    if (!_allDirty && !shared_context_changed
        && (state.isExtendedColorMode() || state.isArbitraryTileLayout())
        && _tilesToExpandChars.any()) {
        const int active_chars = std::min(
            current.activeCharCount,
            static_cast<int>(_charToTiles.size()));
        std::bitset<State::kMaxBitmapChars> dirty_effective_chars { };
        for (int tile_index = 0; tile_index < max_tiles; ++tile_index) {
            if (!_tilesToExpandChars.test(static_cast<size_t>(tile_index))) {
                continue;
            }
            for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
                for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                    const int raw_char = state.getTileCharIndex(tile_index, sub_x, sub_y);
                    if (raw_char >= 0 && raw_char < active_chars) {
                        const int eff_char = state.effectiveCharIndex(raw_char);
                        if (eff_char >= 0 && eff_char < active_chars) {
                            dirty_effective_chars.set(static_cast<size_t>(eff_char));
                        }
                    }
                }
            }
        }
        if (dirty_effective_chars.any()) {
            for (size_t eff_char = 0U; eff_char < static_cast<size_t>(active_chars); ++eff_char) {
                if (!dirty_effective_chars.test(eff_char)) {
                    continue;
                }
                for (const uint16_t sibling_tile : _charToTiles[eff_char]) {
                    if (static_cast<int>(sibling_tile) < max_tiles) {
                        _dirtyTiles.set(static_cast<size_t>(sibling_tile));
                    }
                }
            }
        }
    }

    // 2. Propagate expanded partial _dirtyTiles (or shared context invalidation)
    // to initialized per-color layers BEFORE global_fg_changed sets all _dirtyTiles bits.
    // Bitmap modes, non-PER_CHAR modes, and over-budget sheets never retain _colorLayers
    // because callers use the base atlas or direct single-tile scratch buffers.
    if (state.isBitmapMode()
        || current.fgMode != State::FOREGROUND_COLOR_PER_CHAR
        || !canCacheAtlas(state, true)) {
        clearColorLayers();
    } else if (_allDirty || shared_context_changed) {
        for (ColorLayer& layer : _colorLayers) {
            if (layer.initialized) {
                layer.dirty_tiles.set();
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
        _cachedContext = current;
    }

    // 4. Rasterize dirty tiles into base _atlas (using forced_foreground_color = -1).
    int synced_count = 0;
    if (_dirtyTiles.any()) {
        for (int tile_index = 0; tile_index < max_tiles; ++tile_index) {
            if (!_dirtyTiles.test(static_cast<size_t>(tile_index))) {
                continue;
            }
            rasterizeTile(state, _atlas, tile_index, tile_width, tile_height, -1);
            _dirtyTiles.reset(static_cast<size_t>(tile_index));
            ++synced_count;
        }
    }
    _dirtyTiles.reset();
    _tilesToExpandChars.reset();
    _lastSyncedTileCount = synced_count;
}

const QImage& TileAtlasCache::atlasImageForColor(const State& state, int color)
{
    // Bail out before syncing base `_atlas` when per-color sheets exceed the
    // 16 MiB color-layer budget so callers fall back to single-tile rendering.
    if (!canCacheAtlas(state, true)) {
        clearColorLayers();
        return _nullAtlas;
    }

    // Mask to 4 bits and lazily allocate/rasterize only the requested C64 color
    // sheet so unused colors consume zero memory and foreground pen changes only
    // rebuild the base atlas.
    const size_t color_idx = static_cast<size_t>(static_cast<unsigned int>(color) & 0x0FU);
    if (_cachedContext.state != &state || _allDirty || _dirtyTiles.any()
        || _cachedTileTableRevision != state.tileTableRevision()
        || hasContextChanged(state)) {
        sync(state);
    }
    if (state.isBitmapMode()) {
        return _atlas;
    }

    const int sheet_rows = std::max(1, (_maxTiles + _columns - 1) / _columns);
    const QSize required_atlas_size(_columns * _tilePixelWidth, sheet_rows * _tilePixelHeight);

    ColorLayer& layer = _colorLayers[color_idx];
    if (!layer.initialized
        || layer.atlas.size() != required_atlas_size
        || layer.atlas.format() != QImage::Format_ARGB32_Premultiplied) {
        layer.atlas = QImage(required_atlas_size, QImage::Format_ARGB32_Premultiplied);
        if (layer.atlas.isNull()) {
            layer.dirty_tiles.reset();
            layer.initialized = false;
            return _nullAtlas;
        }
        layer.atlas.fill(0U);
        layer.dirty_tiles.set();
        layer.initialized = true;
    }

    if (layer.dirty_tiles.any()) {
        const State::TileProperties tile_props = state.getTileProperties();
        const int tile_width = std::clamp(tile_props.size.width(), 1, State::MAX_TILE_WIDTH);
        const int tile_height = std::clamp(tile_props.size.height(), 1, State::MAX_TILE_HEIGHT);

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
    const int column = clamped_tile_index % _columns;
    const int row = clamped_tile_index / _columns;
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

TileAtlasCache::AtlasContext TileAtlasCache::captureAtlasContext(const State& state) noexcept
{
    const State::TileProperties tile_props = state.getTileProperties();
    const int tile_width = std::clamp(tile_props.size.width(), 1, State::MAX_TILE_WIDTH);
    const int tile_height = std::clamp(tile_props.size.height(), 1, State::MAX_TILE_HEIGHT);
    const int active_tile_count = std::clamp(state.maxTiles(), 1, kMaxTiles);
    const int active_char_count = std::clamp(state.activeCharCount(), 1, State::kMaxBitmapChars);
    return AtlasContext {
        &state,
        Palette::activePalette(),
        QSize(tile_width, tile_height),
        std::clamp(tile_props.interleaved, 1, State::kMaxBitmapChars),
        tile_props.layoutMode,
        active_tile_count,
        active_char_count,
        state.characterMode(),
        state.getForegroundColorMode(),
        state.getGlobalColorForPen(State::PEN_BACKGROUND),
        state.getGlobalColorForPen(State::PEN_MULTICOLOR1),
        state.getGlobalColorForPen(State::PEN_MULTICOLOR2),
        state.getGlobalColorForPen(State::PEN_BACKGROUND3),
        state.getGlobalColorForPen(State::PEN_FOREGROUND),
    };
}

bool TileAtlasCache::hasSharedContextChanged(
    const AtlasContext& cached,
    const AtlasContext& current) noexcept
{
    return (cached.state != current.state)
        || (cached.paletteIndex != current.paletteIndex)
        || (cached.tileSize != current.tileSize)
        || (cached.interleaved != current.interleaved)
        || (cached.layoutMode != current.layoutMode)
        || (cached.tileCount != current.tileCount)
        || (cached.activeCharCount != current.activeCharCount)
        || (cached.characterMode != current.characterMode)
        || (cached.fgMode != current.fgMode)
        || (cached.bgColor != current.bgColor)
        || (cached.mc1Color != current.mc1Color)
        || (cached.mc2Color != current.mc2Color)
        || (cached.bg3Color != current.bg3Color);
}

bool TileAtlasCache::hasGlobalForegroundChanged(
    const AtlasContext& cached,
    const AtlasContext& current) noexcept
{
    return (current.fgMode != State::FOREGROUND_COLOR_PER_TILE)
        && (current.fgMode != State::FOREGROUND_COLOR_PER_CHAR_DEF)
        && (cached.globalFgColor != current.globalFgColor);
}

bool TileAtlasCache::hasContextChanged(const State& state) const noexcept
{
    const AtlasContext current = captureAtlasContext(state);
    return hasSharedContextChanged(_cachedContext, current)
        || hasGlobalForegroundChanged(_cachedContext, current);
}

void TileAtlasCache::rebuildReverseIndex(const State& state)
{
    const int active_chars = std::clamp(state.activeCharCount(), 1, State::kMaxBitmapChars);
    _charToTiles.resize(static_cast<size_t>(active_chars));
    for (std::vector<uint16_t>& bucket : _charToTiles) {
        bucket.clear();
    }

    const State::TileProperties tile_props = state.getTileProperties();
    const int tile_width = std::clamp(tile_props.size.width(), 1, State::MAX_TILE_WIDTH);
    const int tile_height = std::clamp(tile_props.size.height(), 1, State::MAX_TILE_HEIGHT);
    const int max_tiles = std::clamp(state.maxTiles(), 1, kMaxTiles);

    for (int tile_index = 0; tile_index < max_tiles; ++tile_index) {
        const uint16_t tile_u16 = static_cast<uint16_t>(tile_index);
        for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
            for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                const int raw_char = state.getTileCharIndex(tile_index, sub_x, sub_y);
                if (raw_char < 0 || raw_char >= active_chars) {
                    continue;
                }
                const int eff_char = state.effectiveCharIndex(raw_char);
                if (eff_char < 0 || eff_char >= active_chars) {
                    continue;
                }
                std::vector<uint16_t>& bucket = _charToTiles[static_cast<size_t>(eff_char)];
                if (bucket.empty() || bucket.back() != tile_u16) {
                    bucket.push_back(tile_u16);
                }
            }
        }
    }

    _cachedTileTableRevision = state.tileTableRevision();
}

void TileAtlasCache::rasterizeTile(
    const State& state,
    QImage& target_atlas,
    int tile_index,
    int tile_width,
    int tile_height,
    int forced_foreground_color)
{
    if (target_atlas.isNull()) {
        return;
    }

    const State::CharsetBuffer& charset = state.charset();
    const int active_chars = state.activeCharCount();
    const bool is_ecm = state.isExtendedColorMode();
    const bool is_bitmap_hires = state.isBitmapHiResMode();
    const bool is_bitmap_multicolor = state.isBitmapMulticolorMode();
    const bool use_per_char_def = (forced_foreground_color < 0)
        && (state.getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF);

    const QRgb global_bg_rgb = qPremultiply(
        Palette::getColor(state.getGlobalColorForPen(State::PEN_BACKGROUND)).rgba());
    const QRgb multicolor1_rgb = qPremultiply(
        Palette::getColor(state.getGlobalColorForPen(State::PEN_MULTICOLOR1)).rgba());
    const QRgb multicolor2_rgb = qPremultiply(
        Palette::getColor(state.getGlobalColorForPen(State::PEN_MULTICOLOR2)).rgba());
    const QRgb background3_rgb = qPremultiply(
        Palette::getColor(state.getGlobalColorForPen(State::PEN_BACKGROUND3)).rgba());
    const std::array<QRgb, 4> ecm_backgrounds = {
        global_bg_rgb,
        multicolor1_rgb,
        multicolor2_rgb,
        background3_rgb,
    };

    bool is_multicolor = false;
    QRgb background_rgb = global_bg_rgb;
    QRgb foreground_hires_rgb = qPremultiply(Palette::getColor(0).rgba());
    std::array<QRgb, 4> multicolor_palette { };

    if (!use_per_char_def) {
        if (is_bitmap_hires) {
            const int vmx_hi = state.getColorForPen(State::PEN_MULTICOLOR1, tile_index);
            const int vmx_lo = state.getColorForPen(State::PEN_MULTICOLOR2, tile_index);
            background_rgb = qPremultiply(Palette::getColor(vmx_lo).rgba());
            foreground_hires_rgb = qPremultiply(Palette::getColor(vmx_hi).rgba());
        } else if (is_bitmap_multicolor) {
            is_multicolor = true;
            const int vmx_hi = state.getColorForPen(State::PEN_MULTICOLOR1, tile_index);
            const int vmx_lo = state.getColorForPen(State::PEN_MULTICOLOR2, tile_index);
            // Bitmap Multicolor uses full 4-bit Color RAM (0..15) with no bit-3 gating.
            const int cmx_lo = (forced_foreground_color >= 0)
                ? static_cast<int>(static_cast<unsigned int>(forced_foreground_color) & 0x0FU)
                : state.getColorForPen(State::PEN_FOREGROUND, tile_index);
            multicolor_palette = {
                global_bg_rgb,
                qPremultiply(Palette::getColor(vmx_hi).rgba()),
                qPremultiply(Palette::getColor(vmx_lo).rgba()),
                qPremultiply(Palette::getColor(cmx_lo).rgba()),
            };
        } else {
            // When `forced_foreground_color >= 0`, override both the foreground color and
            // the VIC-II Multicolor bit-3 check (`raw_foreground >= 8`) for per-cell
            // rendering; otherwise read `PEN_FOREGROUND` / `_tileColors` for the base atlas.
            const int raw_foreground = (forced_foreground_color >= 0)
                ? static_cast<int>(static_cast<unsigned int>(forced_foreground_color) & 0x0FU)
                : state.getColorForPen(State::PEN_FOREGROUND, tile_index);
            is_multicolor = (forced_foreground_color >= 0)
                ? (state.isMulticolorMode() && (raw_foreground >= 8))
                : state.shouldBeDisplayedInMulticolor2(tile_index);

            foreground_hires_rgb = qPremultiply(Palette::getColor(raw_foreground).rgba());
            // In VIC-II multicolor character mode ($D016 bit 4 == 1 and Color RAM bit 3 == 1),
            // bits 0..2 of Color RAM select one of the lower 8 foreground colors (0..7).
            const QRgb foreground_multicolor_rgb = qPremultiply(
                Palette::getColor(static_cast<int>(static_cast<unsigned int>(raw_foreground) & 0x07U)).rgba());
            multicolor_palette = {
                global_bg_rgb,
                multicolor1_rgb,
                multicolor2_rgb,
                foreground_multicolor_rgb,
            };
        }
    }

    const int base_origin_x = (tile_index % _columns) * _tilePixelWidth;
    const int base_origin_y = (tile_index / _columns) * _tilePixelHeight;

    for (int sub_y_idx = 0; sub_y_idx < tile_height; ++sub_y_idx) {
        for (int sub_x_idx = 0; sub_x_idx < tile_width; ++sub_x_idx) {
            const int char_index = state.getTileCharIndex(tile_index, sub_x_idx, sub_y_idx);
            const int sub_x = sub_x_idx * 8;
            const int sub_y = sub_y_idx * 8;
            if (char_index < 0 || char_index >= active_chars) {
                // Fill Formulaic overflow sub-cells with background so reused atlas
                // slots never leak stale pixels from previous tiles.
                for (int row = 0; row < 8; ++row) {
                    QRgb* const scanline = static_cast<QRgb*>(
                        static_cast<void*>(target_atlas.scanLine(base_origin_y + sub_y + row)));
                    std::fill_n(scanline + base_origin_x + sub_x, 8, background_rgb);
                }
                continue;
            }

            const int physical_char = is_ecm
                ? static_cast<int>(static_cast<unsigned int>(char_index) & 0x3FU)
                : char_index;
            const size_t char_byte_base = static_cast<size_t>(physical_char) * 8U;
            if (char_byte_base + 8U > charset.size()) {
                for (int row = 0; row < 8; ++row) {
                    QRgb* const scanline = static_cast<QRgb*>(
                        static_cast<void*>(target_atlas.scanLine(base_origin_y + sub_y + row)));
                    std::fill_n(scanline + base_origin_x + sub_x, 8, background_rgb);
                }
                continue;
            }

            bool sub_is_multicolor = is_multicolor;
            QRgb sub_bg_rgb = is_ecm
                ? ecm_backgrounds[static_cast<size_t>((static_cast<unsigned int>(char_index) >> 6U) & 0x03U)]
                : background_rgb;
            QRgb sub_fg_hires_rgb = foreground_hires_rgb;
            std::array<QRgb, 4> sub_mc_palette = multicolor_palette;

            if (use_per_char_def) {
                if (is_bitmap_hires) {
                    sub_is_multicolor = false;
                    const uint8_t screen = state.getScreenColorForChar(char_index);
                    const int vmx_hi = static_cast<int>((static_cast<unsigned int>(screen) >> 4U) & 0x0FU);
                    const int vmx_lo = static_cast<int>(static_cast<unsigned int>(screen) & 0x0FU);
                    sub_bg_rgb = qPremultiply(Palette::getColor(vmx_lo).rgba());
                    sub_fg_hires_rgb = qPremultiply(Palette::getColor(vmx_hi).rgba());
                } else if (is_bitmap_multicolor) {
                    sub_is_multicolor = true;
                    const uint8_t screen = state.getScreenColorForChar(char_index);
                    const int vmx_hi = static_cast<int>((static_cast<unsigned int>(screen) >> 4U) & 0x0FU);
                    const int vmx_lo = static_cast<int>(static_cast<unsigned int>(screen) & 0x0FU);
                    const int cmx_lo = state.getColorForPenForChar(State::PEN_FOREGROUND, char_index);
                    sub_mc_palette = {
                        global_bg_rgb,
                        qPremultiply(Palette::getColor(vmx_hi).rgba()),
                        qPremultiply(Palette::getColor(vmx_lo).rgba()),
                        qPremultiply(Palette::getColor(cmx_lo).rgba()),
                    };
                } else {
                    const int raw_foreground = state.getColorForPenForChar(State::PEN_FOREGROUND, char_index);
                    sub_is_multicolor = state.shouldBeDisplayedInMulticolorForChar(char_index);
                    sub_fg_hires_rgb = qPremultiply(Palette::getColor(raw_foreground).rgba());
                    const QRgb fg_mc_rgb = qPremultiply(
                        Palette::getColor(static_cast<int>(static_cast<unsigned int>(raw_foreground) & 0x07U)).rgba());
                    sub_mc_palette = {
                        sub_bg_rgb,
                        multicolor1_rgb,
                        multicolor2_rgb,
                        fg_mc_rgb,
                    };
                }
            }

            for (int row = 0; row < 8; ++row) {
                const uint8_t row_byte = charset[char_byte_base + static_cast<size_t>(row)];
                QRgb* const scanline = static_cast<QRgb*>(
                    static_cast<void*>(target_atlas.scanLine(base_origin_y + sub_y + row)));
                QRgb* dest_pixels = scanline + base_origin_x + sub_x;

                if (sub_is_multicolor) {
                    // Multicolor row: 4 double-wide 2-bit pixels [b7b6 | b5b4 | b3b2 | b1b0].
                    for (unsigned int pair_index = 0; pair_index < 4U; ++pair_index) {
                        const unsigned int shift = 6U - (pair_index * 2U);
                        const size_t pen_bits = static_cast<size_t>((row_byte >> shift) & 0x03U);
                        const QRgb pixel_rgb = sub_mc_palette[pen_bits];
                        dest_pixels[pair_index * 2U] = pixel_rgb;
                        dest_pixels[pair_index * 2U + 1U] = pixel_rgb;
                    }
                } else {
                    // Hi-Res / ECM / Bitmap Hi-Res row: 8 single-wide 1-bit pixels [b7 .. b0].
                    for (unsigned int bit = 0; bit < 8U; ++bit) {
                        const bool is_pixel_set = ((row_byte >> (7U - bit)) & 0x01U) != 0U;
                        dest_pixels[bit] = is_pixel_set ? sub_fg_hires_rgb : sub_bg_rgb;
                    }
                }
            }
        }
    }
}
