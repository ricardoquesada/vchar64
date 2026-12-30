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

#include "core/tileatlascache.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <QImage>
#include <QRect>
#include <QSize>

#include "core/documentimagerenderer.h"
#include "palette.h"
#include "state.h"

namespace {

// 64-bit FNV-1a parameters used to hash each tile's sub-char indices when
// diffing tile-table revisions in `rebuildReverseIndex()`.
constexpr uint64_t kFnv1aOffsetBasis64 = 14695981039346656037ULL;
constexpr uint64_t kFnv1aPrime64 = 1099511628211ULL;

} // namespace

// Checks the contiguous tile-sheet pixel count in 64-bit division form to prevent
// integer overflow while enforcing the 64 MiB base-atlas and 16 MiB color-layer caps.
bool TileAtlasCache::canCacheAtlas(const State& state, bool for_color_layer, int bank_index) noexcept
{
    const int resolved_bank = (bank_index >= 0) ? bank_index : state.activeBankIndex();
    const State::TileProperties tile_properties = state.tilePropertiesForBank(resolved_bank);
    const int tile_width = std::clamp(tile_properties.size.width(), 1, State::MAX_TILE_WIDTH);
    const int tile_height = std::clamp(tile_properties.size.height(), 1, State::MAX_TILE_HEIGHT);
    const int max_tiles = std::clamp(state.maxTilesForBank(resolved_bank), 1, kMaxTiles);
    const int columns = (max_tiles > 1024) ? 64 : ((max_tiles > 256) ? 32 : 16);
    const int sheet_rows = std::max(1, (max_tiles + columns - 1) / columns);

    const uint64_t width_pixels = static_cast<uint64_t>(columns)
        * static_cast<uint64_t>(tile_width)
        * 8ULL;
    const uint64_t height_pixels = static_cast<uint64_t>(sheet_rows)
        * static_cast<uint64_t>(tile_height)
        * 8ULL;
    if (width_pixels == 0ULL || height_pixels == 0ULL) {
        return false;
    }

    const uint64_t limit_pixels = for_color_layer
        ? static_cast<uint64_t>(kMaxColorLayerPixels)
        : static_cast<uint64_t>(kMaxAtlasPixels);
    return width_pixels <= (limit_pixels / height_pixels);
}

void TileAtlasCache::markTileDirty(int tile_index) noexcept
{
    if (tile_index >= 0 && tile_index < kMaxTiles) {
        const size_t slot_index = static_cast<size_t>(tile_index);
        _dirtyTiles.set(slot_index);
        _tilesToExpandChars.set(slot_index);
    }
}

void TileAtlasCache::markTilesDirtyForChars(int first_char, int char_count, const State& state)
{
    if (_allDirty || _cachedContext.state != &state) {
        markAllDirty();
        return;
    }
    if (char_count <= 0 || !canCacheAtlas(state, false, _cachedContext.bankIndex)) {
        return;
    }

    const int cached_bank = _cachedContext.bankIndex;
    const State::TileProperties tile_properties = state.tilePropertiesForBank(cached_bank);
    const int active_tile_count = std::clamp(state.maxTilesForBank(cached_bank), 1, kMaxTiles);
    const int active_char_count = std::clamp(state.activeCharCountForBank(cached_bank), 1, State::kMaxBitmapChars);
    const bool tile_table_changed = (_cachedTileTableRevision != state.tileTableRevision());
    if (tile_table_changed
        || _cachedContext.characterMode != state.characterModeForBank(cached_bank)
        || _cachedContext.layoutMode != tile_properties.layoutMode
        || _cachedContext.tileCount != active_tile_count
        || _cachedContext.activeCharCount != active_char_count
        || _cachedContext.tileSize != tile_properties.size
        || _cachedContext.interleaved != std::clamp(tile_properties.interleaved, 1, State::kMaxBitmapChars)
        || _charToTiles.empty()) {
        // Pending per-tile expansion (`_tilesToExpandChars`) resolves sibling tiles
        // against the current tile table in `sync()`, so a topology change would lose
        // any old char referenced by a marked tile; fall back to full invalidation.
        const bool had_pending_tile_expansion = _tilesToExpandChars.any();
        const bool diffed_signatures = rebuildReverseIndex(state, cached_bank);
        if (!diffed_signatures || (tile_table_changed && had_pending_tile_expansion)) {
            markAllDirty();
            return;
        }
    }

    std::bitset<State::kMaxBitmapChars> visited_chars { };
    for (int offset = 0; offset < char_count; ++offset) {
        const int raw_char = first_char + offset;
        if (raw_char < 0 || raw_char >= active_char_count) {
            continue;
        }
        const int effective_char = state.effectiveCharIndexForBank(cached_bank, raw_char);
        if (effective_char < 0 || effective_char >= active_char_count) {
            continue;
        }
        const size_t effective_char_index = static_cast<size_t>(effective_char);
        if (visited_chars.test(effective_char_index) || effective_char_index >= _charToTiles.size()) {
            continue;
        }
        visited_chars.set(effective_char_index);
        for (const uint16_t tile_id : _charToTiles[effective_char_index]) {
            if (static_cast<int>(tile_id) < kMaxTiles) {
                _dirtyTiles.set(static_cast<size_t>(tile_id));
            }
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
        layer.dirtyTiles.reset();
        layer.initialized = false;
    }
}

void TileAtlasCache::clear() noexcept
{
    _atlas = QImage { };
    clearColorLayers();
    std::vector<std::vector<uint16_t>>().swap(_charToTiles);
    _hasTileSignatures = false;
    _cachedContext = AtlasContext { };
    _hasExplicitBank = false;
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

void TileAtlasCache::sync(const State& state, int room_index, int bank_index)
{
    const AtlasContext current = captureAtlasContext(state, room_index, bank_index);
    const int resolved_bank = current.bankIndex;
    const int tile_width = current.tileSize.width();
    const int tile_height = current.tileSize.height();
    const int max_tiles = current.tileCount;
    const int columns = (max_tiles > 1024) ? 64 : ((max_tiles > 256) ? 32 : 16);

    // Detect MDI active-document switches (`_cachedContext.state != &state`), global VIC-II
    // palette switches (`_cachedContext.paletteIndex != active_palette`), and shared geometry /
    // register changes separately from global foreground pen changes so picking a foreground
    // swatch in PER_CHAR mode updates base `_atlas` without invalidating any of the 16 per-color layers.
    const bool shared_context_changed = hasSharedContextChanged(_cachedContext, current);
    const bool global_foreground_changed = hasGlobalForegroundChanged(_cachedContext, current);

    _columns = columns;
    _tilePixelWidth = tile_width * 8;
    _tilePixelHeight = tile_height * 8;
    _maxTiles = max_tiles;

    // Release cached sheets and skip `_charToTiles` before allocating when the tile sheet
    // exceeds the 64 MiB base-atlas cap (for example, 4,096 tiles at 32x32 characters).
    if (!canCacheAtlas(state, false, resolved_bank)) {
        _atlas = QImage { };
        clearColorLayers();
        _charToTiles.clear();
        _hasTileSignatures = false;
        _cachedContext = current;
        _hasExplicitBank = (bank_index >= 0);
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
            _hasTileSignatures = false;
            _cachedContext = AtlasContext { };
            _hasExplicitBank = false;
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

    const bool tile_table_changed = (_cachedTileTableRevision != state.tileTableRevision());
    const bool context_or_state_changed = (_cachedContext.state != &state) || shared_context_changed;
    if (context_or_state_changed) {
        _hasTileSignatures = false;
    }
    if (context_or_state_changed
        || tile_table_changed
        || _charToTiles.empty()) {
        const bool diffed_signatures = rebuildReverseIndex(state, resolved_bank);
        if (tile_table_changed && (!diffed_signatures || _tilesToExpandChars.any())) {
            _allDirty = true;
        }
    }

    // 1. Expand per-tile dirty flags (`markTileDirty()`) across sibling tiles sharing any
    // referenced physical glyph in ECM, Arbitrary layout, or overlapping Formulaic interleave
    // modes (`interleaved < max_tiles`). `markTilesDirtyForChars()` already resolves exact
    // tiles via `_charToTiles` and leaves `_tilesToExpandChars` clear.
    const bool has_shared_chars = (current.characterMode == State::CHARACTER_MODE_EXTENDED_COLOR)
        || state.isArbitraryTileLayoutForBank(resolved_bank)
        || ((current.layoutMode == State::TILE_LAYOUT_FORMULA)
            && (tile_width * tile_height > 1)
            && (current.interleaved > 1)
            && (current.interleaved < max_tiles));
    if (!_allDirty && !shared_context_changed
        && has_shared_chars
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
                    const int raw_char = state.getTileCharIndexForBank(resolved_bank, tile_index, sub_x, sub_y);
                    if (raw_char >= 0 && raw_char < active_chars) {
                        const int effective_char = state.effectiveCharIndexForBank(resolved_bank, raw_char);
                        if (effective_char >= 0 && effective_char < active_chars) {
                            dirty_effective_chars.set(static_cast<size_t>(effective_char));
                        }
                    }
                }
            }
        }
        if (dirty_effective_chars.any()) {
            for (size_t effective_char_index = 0U; effective_char_index < static_cast<size_t>(active_chars); ++effective_char_index) {
                if (!dirty_effective_chars.test(effective_char_index)) {
                    continue;
                }
                for (const uint16_t sibling_tile : _charToTiles[effective_char_index]) {
                    if (static_cast<int>(sibling_tile) < max_tiles) {
                        _dirtyTiles.set(static_cast<size_t>(sibling_tile));
                    }
                }
            }
        }
    }

    // 2. Propagate expanded partial _dirtyTiles (or shared context invalidation)
    // to initialized per-color layers BEFORE global_foreground_changed sets all _dirtyTiles bits.
    // Bitmap modes, non-PER_CHAR modes, and over-budget sheets never retain _colorLayers
    // because callers use the base atlas or direct single-tile scratch buffers.
    if (state.isBitmapModeForBank(resolved_bank)
        || current.fgMode != State::FOREGROUND_COLOR_PER_CHAR
        || !canCacheAtlas(state, true, resolved_bank)) {
        clearColorLayers();
    } else if (_allDirty || shared_context_changed) {
        for (ColorLayer& layer : _colorLayers) {
            if (layer.initialized) {
                layer.dirtyTiles.set();
            }
        }
    } else if (_dirtyTiles.any()) {
        for (ColorLayer& layer : _colorLayers) {
            if (layer.initialized) {
                layer.dirtyTiles |= _dirtyTiles;
            }
        }
    }

    // 3. Apply full or global-foreground invalidation to the base atlas.
    if (_allDirty || shared_context_changed || global_foreground_changed) {
        _dirtyTiles.set();
        _allDirty = false;
        _cachedContext = current;
    } else {
        _cachedContext.roomIndex = current.roomIndex;
    }
    _hasExplicitBank = (bank_index >= 0);

    // 4. Rasterize dirty tiles into base _atlas (using forced_foreground_color = -1).
    int synced_count = 0;
    if (_dirtyTiles.any()) {
        for (int tile_index = 0; tile_index < max_tiles; ++tile_index) {
            if (!_dirtyTiles.test(static_cast<size_t>(tile_index))) {
                continue;
            }
            rasterizeTile(state, _atlas, tile_index, tile_width, tile_height, -1, room_index, resolved_bank);
            _dirtyTiles.reset(static_cast<size_t>(tile_index));
            ++synced_count;
        }
    }
    _dirtyTiles.reset();
    _tilesToExpandChars.reset();
    _lastSyncedTileCount = synced_count;
}

const QImage& TileAtlasCache::atlasImageForColor(
    const State& state,
    int color,
    int room_index,
    int bank_index)
{
    const bool same_state = (_cachedContext.state == &state);
    const int effective_room = (room_index >= 0)
        ? room_index
        : (same_state ? _cachedContext.roomIndex : -1);
    const int effective_bank = (bank_index >= 0)
        ? bank_index
        : ((same_state && _hasExplicitBank) ? _cachedContext.bankIndex : state.activeBankIndex());
    const int sync_bank_arg = (bank_index >= 0)
        ? bank_index
        : ((same_state && _hasExplicitBank) ? _cachedContext.bankIndex : -1);

    // Bail out before syncing base `_atlas` when per-color sheets exceed the
    // 16 MiB color-layer budget so callers fall back to single-tile rendering.
    if (!canCacheAtlas(state, true, effective_bank)) {
        clearColorLayers();
        return _nullAtlas;
    }

    // Mask to 4 bits and lazily allocate/rasterize only the requested C64 color
    // sheet so unused colors consume zero memory and foreground pen changes only
    // rebuild the base atlas.
    const size_t color_index = static_cast<size_t>(static_cast<unsigned int>(color) & 0x0FU);
    if (!same_state || _allDirty || _dirtyTiles.any()
        || _cachedTileTableRevision != state.tileTableRevision()
        || hasContextChanged(state, effective_room, effective_bank)) {
        sync(state, effective_room, sync_bank_arg);
    }
    if (state.isBitmapModeForBank(_cachedContext.bankIndex)) {
        return _atlas;
    }

    const int sheet_rows = std::max(1, (_maxTiles + _columns - 1) / _columns);
    const QSize required_atlas_size(_columns * _tilePixelWidth, sheet_rows * _tilePixelHeight);

    ColorLayer& layer = _colorLayers[color_index];
    if (!layer.initialized
        || layer.atlas.size() != required_atlas_size
        || layer.atlas.format() != QImage::Format_ARGB32_Premultiplied) {
        layer.atlas = QImage(required_atlas_size, QImage::Format_ARGB32_Premultiplied);
        if (layer.atlas.isNull()) {
            layer.dirtyTiles.reset();
            layer.initialized = false;
            return _nullAtlas;
        }
        layer.atlas.fill(0U);
        layer.dirtyTiles.set();
        layer.initialized = true;
    }

    if (layer.dirtyTiles.any()) {
        const State::TileProperties tile_properties = state.tilePropertiesForBank(_cachedContext.bankIndex);
        const int tile_width = std::clamp(tile_properties.size.width(), 1, State::MAX_TILE_WIDTH);
        const int tile_height = std::clamp(tile_properties.size.height(), 1, State::MAX_TILE_HEIGHT);

        for (int tile_index = 0; tile_index < _maxTiles; ++tile_index) {
            if (!layer.dirtyTiles.test(static_cast<size_t>(tile_index))) {
                continue;
            }
            rasterizeTile(
                state,
                layer.atlas,
                tile_index,
                tile_width,
                tile_height,
                static_cast<int>(color_index),
                effective_room,
                _cachedContext.bankIndex);
        }
        layer.dirtyTiles.reset();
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
    const size_t color_index = static_cast<size_t>(static_cast<unsigned int>(color) & 0x0FU);
    return _colorLayers[color_index].initialized;
}

TileAtlasCache::AtlasContext TileAtlasCache::captureAtlasContext(
    const State& state,
    int room_index,
    int bank_index) noexcept
{
    const int resolved_bank = (bank_index >= 0) ? bank_index : state.activeBankIndex();
    const State::TileProperties tile_properties = state.tilePropertiesForBank(resolved_bank);
    const int tile_width = std::clamp(tile_properties.size.width(), 1, State::MAX_TILE_WIDTH);
    const int tile_height = std::clamp(tile_properties.size.height(), 1, State::MAX_TILE_HEIGHT);
    const int active_tile_count = std::clamp(state.maxTilesForBank(resolved_bank), 1, kMaxTiles);
    const int active_char_count = std::clamp(state.activeCharCountForBank(resolved_bank), 1, State::kMaxBitmapChars);
    const auto resolve_pen = [&](int pen) noexcept -> int {
        return (room_index >= 0)
            ? static_cast<int>(state.effectivePenColorForRoom(pen, room_index))
            : state.getGlobalColorForPen(pen);
    };
    return AtlasContext {
        &state,
        room_index,
        resolved_bank,
        Palette::activePalette(),
        QSize(tile_width, tile_height),
        std::clamp(tile_properties.interleaved, 1, State::kMaxBitmapChars),
        tile_properties.layoutMode,
        active_tile_count,
        active_char_count,
        state.characterModeForBank(resolved_bank),
        state.foregroundColorModeForBank(resolved_bank),
        resolve_pen(State::PEN_BACKGROUND),
        resolve_pen(State::PEN_MULTICOLOR1),
        resolve_pen(State::PEN_MULTICOLOR2),
        resolve_pen(State::PEN_BACKGROUND3),
        resolve_pen(State::PEN_FOREGROUND),
    };
}

bool TileAtlasCache::hasSharedContextChanged(
    const AtlasContext& cached,
    const AtlasContext& current) noexcept
{
    return (cached.state != current.state)
        || (cached.bankIndex != current.bankIndex)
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

bool TileAtlasCache::hasContextChanged(const State& state, int room_index, int bank_index) const noexcept
{
    const AtlasContext current = captureAtlasContext(state, room_index, bank_index);
    return hasSharedContextChanged(_cachedContext, current)
        || hasGlobalForegroundChanged(_cachedContext, current);
}

bool TileAtlasCache::rebuildReverseIndex(const State& state, int bank_index)
{
    const int resolved_bank = (bank_index >= 0) ? bank_index : state.activeBankIndex();
    const int active_chars = std::clamp(state.activeCharCountForBank(resolved_bank), 1, State::kMaxBitmapChars);
    _charToTiles.resize(static_cast<size_t>(active_chars));
    for (std::vector<uint16_t>& bucket : _charToTiles) {
        bucket.clear();
    }

    const State::TileProperties tile_properties = state.tilePropertiesForBank(resolved_bank);
    const int tile_width = std::clamp(tile_properties.size.width(), 1, State::MAX_TILE_WIDTH);
    const int tile_height = std::clamp(tile_properties.size.height(), 1, State::MAX_TILE_HEIGHT);
    const int max_tiles = std::clamp(state.maxTilesForBank(resolved_bank), 1, kMaxTiles);

    const bool diff_existing_signatures = _hasTileSignatures
        && (_cachedContext.state == &state)
        && (_cachedContext.bankIndex == resolved_bank)
        && (_cachedContext.tileCount == max_tiles)
        && (_cachedContext.tileSize == QSize(tile_width, tile_height));

    for (int tile_index = 0; tile_index < max_tiles; ++tile_index) {
        const uint16_t tile_id = static_cast<uint16_t>(tile_index);
        uint64_t signature = kFnv1aOffsetBasis64;
        for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
            for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                const int raw_char = state.getTileCharIndexForBank(resolved_bank, tile_index, sub_x, sub_y);
                signature ^= static_cast<uint64_t>(static_cast<uint32_t>(raw_char) + 1U);
                signature *= kFnv1aPrime64;
                if (raw_char < 0 || raw_char >= active_chars) {
                    continue;
                }
                const int effective_char = state.effectiveCharIndexForBank(resolved_bank, raw_char);
                if (effective_char < 0 || effective_char >= active_chars) {
                    continue;
                }
                std::vector<uint16_t>& bucket = _charToTiles[static_cast<size_t>(effective_char)];
                if (bucket.empty() || bucket.back() != tile_id) {
                    bucket.push_back(tile_id);
                }
            }
        }
        if (diff_existing_signatures && _tileSignatures[static_cast<size_t>(tile_index)] != signature) {
            _dirtyTiles.set(static_cast<size_t>(tile_index));
        }
        _tileSignatures[static_cast<size_t>(tile_index)] = signature;
    }

    _hasTileSignatures = true;
    _cachedTileTableRevision = state.tileTableRevision();
    return diff_existing_signatures;
}

void TileAtlasCache::rasterizeTile(
    const State& state,
    QImage& target_atlas,
    int tile_index,
    int tile_width,
    int tile_height,
    int forced_foreground_color,
    int room_index,
    int bank_index)
{
    if (target_atlas.isNull()) {
        return;
    }
    const int base_origin_x = (tile_index % _columns) * _tilePixelWidth;
    const int base_origin_y = (tile_index / _columns) * _tilePixelHeight;
    DocumentImageRenderer::drawTileToImage(
        state,
        target_atlas,
        base_origin_x,
        base_origin_y,
        tile_index,
        tile_width,
        tile_height,
        false,
        forced_foreground_color,
        -1,
        room_index,
        bank_index);
}
