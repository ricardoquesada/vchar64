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

// Headless VICE snapshot asset filtering, compatibility checks, cancelable RAM
// map candidate scanning, and atomic undoable incremental project merge engine.

#include "vice/vicemerge.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include <QImage>
#include <QPainter>
#include <QPoint>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QUndoStack>

#include "core/documentimagerenderer.h"
#include "core/entitylayer.h"
#include "core/result.h"
#include "core/spritebank.h"
#include "palette.h"
#include "state.h"
#include "vice/viceripper.h"

namespace {

// Mapping from VIC-II background/multicolor register slots ($D021..$D024) to
// VChar64 State::Pen indices (intentionally skipping State::PEN_FOREGROUND == 3).
constexpr std::array<int, 4> kVicBgPens {
    State::PEN_BACKGROUND,
    State::PEN_MULTICOLOR1,
    State::PEN_MULTICOLOR2,
    State::PEN_BACKGROUND3,
};

// Returns true when an optional cooperative cancellation flag has been raised.
[[nodiscard]] inline bool IsCanceled(const std::atomic<bool>* cancel_flag) noexcept
{
    return cancel_flag != nullptr && cancel_flag->load(std::memory_order_relaxed);
}

// RAII guard pairing QUndoStack::beginMacro() and endMacro() so an open macro
// can never leak even if an allocation fails mid-merge.
class ScopedUndoMacro {
public:
    ScopedUndoMacro(QUndoStack* stack, const QString& text)
        : _stack(stack)
    {
        if (_stack != nullptr) {
            _stack->beginMacro(text);
        }
    }

    ~ScopedUndoMacro()
    {
        if (_stack != nullptr) {
            _stack->endMacro();
        }
    }

    ScopedUndoMacro(const ScopedUndoMacro&) = delete;
    ScopedUndoMacro& operator=(const ScopedUndoMacro&) = delete;

private:
    QUndoStack* _stack = nullptr;
};

// Tracks how an incoming EntityType::typeId was remapped onto the destination
// project and retains its pre-offset source sprite index for ViceSpriteMeta
// coordinate lookup.
struct RemappedEntityTypeInfo {
    bool valid = false;
    uint8_t new_type_id = 0U;
    int source_sprite_index = -1;
};

// Sanitizes a raw incoming overlaySpriteIndex against the surviving appended
// range [0, appended_count) and self-links, then shifts valid links by
// base_offset. Returns -1 when the link is invalid, self-referential, or
// points to a sprite truncated by SpriteBank::kMaxSprites.
[[nodiscard]] int16_t SanitizeAndShiftOverlayIndex(
    int16_t raw_overlay,
    size_t local_index,
    size_t appended_count,
    size_t base_offset) noexcept
{
    const int overlay_index = static_cast<int>(raw_overlay);
    if (overlay_index < 0
        || static_cast<size_t>(overlay_index) >= appended_count
        || static_cast<size_t>(overlay_index) == local_index) {
        return int16_t { -1 };
    }
    return static_cast<int16_t>(base_offset + static_cast<size_t>(overlay_index));
}

// Finds and reserves the lowest unused 8-bit EntityType ID in [0, 255].
// Returns the allocated ID, or -1 if all 256 IDs are already occupied.
[[nodiscard]] int AllocateLowestUnusedTypeId(
    std::array<bool, vchar64::EntityType::kMaxTypes>& used_type_ids) noexcept
{
    for (int candidate = 0; candidate < vchar64::EntityType::kMaxTypes; ++candidate) {
        const size_t slot = static_cast<size_t>(candidate);
        if (!used_type_ids[slot]) {
            used_type_ids[slot] = true;
            return candidate;
        }
    }
    return -1;
}

// Validates all selection constraints, mode compatibility, buffer dimensions,
// and map capacity limits BEFORE opening a QUndoStack macro.
[[nodiscard]] vchar64::Result<void> ValidateMergeRequest(
    const State& target,
    const vchar64::ViceMergePayload& payload,
    const vchar64::ViceMergeSelection& selection,
    const vchar64::ViceMergeCompatibility& compatibility)
{
    const bool any_selected = selection.importCharset
        || selection.importTileset
        || selection.importMaterials
        || selection.importMap
        || selection.importVicColors
        || selection.importSprites
        || selection.importEntities;
    if (!any_selected) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::UnsupportedFormat,
            QStringLiteral("No assets selected to import from VICE snapshot."));
    }

    if (selection.importEntities && !selection.importSprites) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::UnsupportedFormat,
            QStringLiteral("Importing linked entities requires importing hardware sprites."));
    }

    if (selection.importCharset && !compatibility.canMergeCharset) {
        const QString reason = compatibility.incompatibilityReason.isEmpty()
            ? QStringLiteral("Charset cannot be merged into the current project mode.")
            : compatibility.incompatibilityReason;
        return vchar64::Result<void>::err(vchar64::ErrorCode::UnsupportedFormat, reason);
    }

    if (selection.importTileset && !compatibility.canMergeTileset) {
        const QString reason = compatibility.incompatibilityReason.isEmpty()
            ? QStringLiteral("Tileset cannot be merged into the current project mode.")
            : compatibility.incompatibilityReason;
        return vchar64::Result<void>::err(vchar64::ErrorCode::UnsupportedFormat, reason);
    }

    if (selection.importMaterials && !compatibility.canMergeMaterials) {
        const QString reason = compatibility.incompatibilityReason.isEmpty()
            ? QStringLiteral("Character materials cannot be merged into the current project mode.")
            : compatibility.incompatibilityReason;
        return vchar64::Result<void>::err(vchar64::ErrorCode::UnsupportedFormat, reason);
    }

    const bool map_compatible = compatibility.canMergeMap
        || (selection.importTileset && compatibility.canMergeTileset && compatibility.canMergeMapIfTilesetImported);
    if (selection.importMap && !map_compatible) {
        const QString reason = compatibility.incompatibilityReason.isEmpty()
            ? QStringLiteral("Map cannot be merged into the current project mode or tile layout.")
            : compatibility.incompatibilityReason;
        return vchar64::Result<void>::err(vchar64::ErrorCode::UnsupportedFormat, reason);
    }

    if (selection.importVicColors && !compatibility.canMergeVicColors) {
        const QString reason = compatibility.incompatibilityReason.isEmpty()
            ? QStringLiteral("VIC-II colors cannot be merged into the current project mode.")
            : compatibility.incompatibilityReason;
        return vchar64::Result<void>::err(vchar64::ErrorCode::UnsupportedFormat, reason);
    }

    if (selection.importCharset && payload.charset.size() != target.charset().size()) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("VICE charset buffer size (%1 bytes) does not match target project charset size (%2 bytes).")
                .arg(payload.charset.size())
                .arg(target.charset().size()));
    }

    if (selection.importTileset) {
        const State::TileProperties& props = payload.tileProperties;
        if (props.size.width() < 1 || props.size.width() > State::MAX_TILE_WIDTH
            || props.size.height() < 1 || props.size.height() > State::MAX_TILE_HEIGHT) {
            return vchar64::Result<void>::err(
                vchar64::ErrorCode::InvalidDimensions,
                QStringLiteral("VICE tileset dimensions (%1x%2) are out of valid bounds.")
                    .arg(props.size.width())
                    .arg(props.size.height()));
        }
        if (props.layoutMode == State::TILE_LAYOUT_ARBITRARY) {
            const int max_allowed = State::maxAllowedTiles(target.characterMode());
            const size_t expected_entries = static_cast<size_t>(props.tileCount)
                * static_cast<size_t>(props.size.width())
                * static_cast<size_t>(props.size.height());
            if (props.tileCount < 1 || props.tileCount > max_allowed
                || payload.tileTable.size() != expected_entries) {
                return vchar64::Result<void>::err(
                    vchar64::ErrorCode::InvalidDimensions,
                    QStringLiteral("VICE arbitrary tile table size (%1) does not match %2 tiles of %3x%4.")
                        .arg(payload.tileTable.size())
                        .arg(props.tileCount)
                        .arg(props.size.width())
                        .arg(props.size.height()));
            }
        }
    }

    if (selection.importMap) {
        const int map_width = payload.mapSize.width();
        const int map_height = payload.mapSize.height();
        if (map_width < 1 || map_width > State::kMaxMapDim
            || map_height < 1 || map_height > State::kMaxMapDim) {
            return vchar64::Result<void>::err(
                vchar64::ErrorCode::InvalidDimensions,
                QStringLiteral("VICE map dimensions (%1x%2) are out of valid bounds.")
                    .arg(map_width)
                    .arg(map_height));
        }

        const uint64_t expected_cells_u64 = static_cast<uint64_t>(map_width)
            * static_cast<uint64_t>(map_height);
        if (expected_cells_u64 > static_cast<uint64_t>(State::kMaxMapCells)
            || payload.mapCells.size() != static_cast<size_t>(expected_cells_u64)) {
            return vchar64::Result<void>::err(
                vchar64::ErrorCode::InvalidDimensions,
                QStringLiteral("VICE map cell buffer size (%1) does not match %2x%3 dimensions.")
                    .arg(payload.mapCells.size())
                    .arg(map_width)
                    .arg(map_height));
        }

        if (selection.mapMode == vchar64::ViceMapMergeMode::kAddNewMapTab) {
            if (!target.canAddMap(payload.mapSize)) {
                return vchar64::Result<void>::err(
                    vchar64::ErrorCode::InvalidDimensions,
                    QStringLiteral("Cannot add a new %1x%2 map tab: project map count or total cell limit reached.")
                        .arg(map_width)
                        .arg(map_height));
            }
        } else {
            if (!target.canResizeActiveMapTo(payload.mapSize)) {
                return vchar64::Result<void>::err(
                    vchar64::ErrorCode::InvalidDimensions,
                    QStringLiteral("Cannot resize active map to %1x%2: project total cell limit exceeded.")
                        .arg(map_width)
                        .arg(map_height));
            }
        }
    }

    return vchar64::Result<void>::ok();
}

// Applies the pre-validated map merge either by appending a new heterogeneous
// map tab or by resizing (if needed) and overwriting the active map's cells
// without altering target's foreground color mode.
void ApplyMapMerge(
    State& target,
    const vchar64::ViceMergePayload& payload,
    const vchar64::ViceMergeSelection& selection,
    vchar64::ImportReport& report)
{
    const int map_width = payload.mapSize.width();
    const int map_height = payload.mapSize.height();
    const size_t expected_cells = static_cast<size_t>(map_width)
        * static_cast<size_t>(map_height);
    const uint16_t max_tile = static_cast<uint16_t>(std::max(0, target.maxTiles() - 1));

    if (selection.mapMode == vchar64::ViceMapMergeMode::kAddNewMapTab) {
        State::MapBuffer clamped_cells(expected_cells, 0U);
        for (size_t cell_index = 0U; cell_index < expected_cells; ++cell_index) {
            clamped_cells[cell_index] = std::min<uint16_t>(payload.mapCells[cell_index], max_tile);
        }

        State::ColorMapBuffer staged_colors;
        if (!payload.colorCells.empty()) {
            staged_colors.assign(expected_cells, State::TILE_COLORS_DEFAULT);
            const size_t copy_count = std::min(expected_cells, payload.colorCells.size());
            for (size_t cell_index = 0U; cell_index < copy_count; ++cell_index) {
                staged_colors[cell_index] = static_cast<uint8_t>(payload.colorCells[cell_index] & 0x0FU);
            }
        }

        target.addImportedMap(
            payload.mapSize,
            std::move(clamped_cells),
            std::move(staged_colors),
            State::ScreenColorMapBuffer { },
            selection.newMapName);
    } else {
        if (target.getMapSize() != payload.mapSize) {
            target.setActiveMapSize(payload.mapSize);
        }

        std::vector<State::MapCellEdit> cell_edits;
        cell_edits.reserve(expected_cells);
        for (int row = 0; row < map_height; ++row) {
            for (int col = 0; col < map_width; ++col) {
                const size_t cell_index = static_cast<size_t>(row) * static_cast<size_t>(map_width)
                    + static_cast<size_t>(col);
                State::MapCellEdit edit;
                edit.coord = QPoint(col, row);
                edit.tile = std::min<uint16_t>(payload.mapCells[cell_index], max_tile);
                if (cell_index < payload.colorCells.size()) {
                    edit.applyColor = true;
                    edit.color = static_cast<uint8_t>(payload.colorCells[cell_index] & 0x0FU);
                }
                cell_edits.push_back(edit);
            }
        }
        // Disable undo-command merging so a VICE map replacement never coalesces
        // with an adjacent interactive brush stroke on the undo stack.
        const bool is_mergeable = false;
        target.mapPaintCells(
            cell_edits,
            is_mergeable,
            QStringLiteral("Replace Active Map from VICE"));
    }

    report.bytesRead += static_cast<qint64>(expected_cells);
}

// Normalizes raw 4-bit character materials to match State::replaceCharMaterials().
[[nodiscard]] std::vector<uint8_t> NormalizeCharMaterials(
    const std::vector<uint8_t>& raw_materials,
    size_t char_limit)
{
    std::vector<uint8_t> normalized;
    const size_t copy_count = std::min(raw_materials.size(), char_limit);
    bool any_non_zero = false;
    for (size_t i = 0U; i < copy_count; ++i) {
        if ((raw_materials[i] & State::kMaxCharMaterial) != 0U) {
            any_non_zero = true;
            break;
        }
    }
    if (!any_non_zero) {
        return normalized;
    }
    normalized.assign(char_limit, uint8_t { 0U });
    for (size_t i = 0U; i < copy_count; ++i) {
        normalized[i] = static_cast<uint8_t>(raw_materials[i] & State::kMaxCharMaterial);
    }
    return normalized;
}

// Returns true when replacing target's tileset with payload will push a command.
[[nodiscard]] bool WillTilesetMergeMutate(
    const State& target,
    const vchar64::ViceMergePayload& payload)
{
    if (target.getTileProperties() != payload.tileProperties) {
        return true;
    }
    const std::vector<uint16_t>& expected_table = (payload.tileProperties.layoutMode == State::TILE_LAYOUT_ARBITRARY)
        ? payload.tileTable
        : std::vector<uint16_t> { };
    if (target.tileTable() != expected_table) {
        return true;
    }
    if (payload.hasExplicitTileOrCharColors) {
        if (payload.foregroundColorMode == State::FOREGROUND_COLOR_PER_TILE
            || payload.foregroundColorMode == State::FOREGROUND_COLOR_PER_CHAR_DEF) {
            if (target.getForegroundColorMode() != payload.foregroundColorMode) {
                return true;
            }
        }
        if (!payload.tileColors.empty()) {
            const size_t copy_count = std::min(payload.tileColors.size(), target.tileColors().size());
            for (size_t i = 0U; i < copy_count; ++i) {
                if (target.tileColors()[i] != static_cast<uint8_t>(payload.tileColors[i] & 0x0FU)) {
                    return true;
                }
            }
        }
        if (!payload.charColors.empty()) {
            const size_t copy_count = std::min(payload.charColors.size(), target.charColors().size());
            for (size_t i = 0U; i < copy_count; ++i) {
                if (target.charColors()[i] != static_cast<uint8_t>(payload.charColors[i] & 0x0FU)) {
                    return true;
                }
            }
        }
    }
    return false;
}

// Returns true when ApplyVicColorMerge() will change at least one pen on target.
[[nodiscard]] bool WillVicColorMergeMutate(
    const State& target,
    const vchar64::ViceMergePayload& payload,
    const vchar64::ViceMergeCompatibility& compatibility)
{
    if (compatibility.vicColorsBgOnly) {
        return target.getColorForPen(State::PEN_BACKGROUND)
            != static_cast<int>(payload.vicBgColors[0] & 0x0FU);
    }

    for (size_t slot = 0U; slot < kVicBgPens.size(); ++slot) {
        if (target.getColorForPen(kVicBgPens[slot])
            != static_cast<int>(payload.vicBgColors[slot] & 0x0FU)) {
            return true;
        }
    }
    return false;
}

// Applies VIC-II background/multicolor register colors ($D021..$D024), limited
// strictly to $D021 when merging into a Bitmap Multicolor project.
void ApplyVicColorMerge(
    State& target,
    const vchar64::ViceMergePayload& payload,
    const vchar64::ViceMergeCompatibility& compatibility)
{
    if (compatibility.vicColorsBgOnly) {
        target.setColorForPen(
            State::PEN_BACKGROUND,
            static_cast<int>(payload.vicBgColors[0] & 0x0FU));
        return;
    }

    for (size_t slot = 0U; slot < kVicBgPens.size(); ++slot) {
        target.setColorForPen(
            kVicBgPens[slot],
            static_cast<int>(payload.vicBgColors[slot] & 0x0FU));
    }
}

// Holds precomputed entity merge outputs and warnings so callers can check
// whether any entity state mutates before opening a QUndoStack macro.
struct PreparedEntityMerge {
    int dest_map_index = 0;
    std::vector<vchar64::EntityType> merged_types;
    vchar64::MapEntityLayer merged_layer;
    QStringList warnings;
};

// Computes merged entity types and destination map placements without mutating
// target, allocating lowest unused uint8_t type IDs across all maps, skipping
// sprites truncated by the 256-sprite bank cap, projecting coordinates against
// the destination tile pixel size (unless preservePreprojectedEntityCoords is
// set), clamping onto the map, and preserving existing entities and trigger zones.
[[nodiscard]] PreparedEntityMerge PrepareEntityMerge(
    const State& target,
    const vchar64::ViceMergePayload& payload,
    size_t base_offset,
    size_t appended_count)
{
    PreparedEntityMerge prepared;
    prepared.dest_map_index = target.getMapIndex();
    const QSize dest_map_size = target.getMapSize(prepared.dest_map_index);
    const int dest_width = std::max(1, dest_map_size.width());
    const int dest_height = std::max(1, dest_map_size.height());
    const QSize dest_tile_chars = target.getTileProperties().size;
    const int tile_pixel_width = std::max(1, dest_tile_chars.width()) * 8;
    const int tile_pixel_height = std::max(1, dest_tile_chars.height()) * 8;

    prepared.merged_types = target.entityTypes();
    prepared.merged_layer = target.entityLayer(prepared.dest_map_index);

    // Reserve IDs from both registered EntityTypes and placements across ALL maps
    // (not just the destination map) so orphan placements on earlier maps whose
    // type definition was deleted cannot silently collide with a newly allocated ID.
    std::array<bool, vchar64::EntityType::kMaxTypes> used_type_ids { };
    for (const vchar64::EntityType& existing_type : prepared.merged_types) {
        used_type_ids[static_cast<size_t>(existing_type.typeId)] = true;
    }
    for (int map_idx = 0; map_idx < target.getMapCount(); ++map_idx) {
        for (const vchar64::MapEntity& existing_entity : target.entityLayer(map_idx).entities) {
            used_type_ids[static_cast<size_t>(existing_entity.typeId)] = true;
        }
    }

    std::array<RemappedEntityTypeInfo, vchar64::EntityType::kMaxTypes> type_id_map { };
    size_t skipped_truncated_types = 0U;
    size_t skipped_full_type_ids = 0U;

    for (const vchar64::EntityType& incoming_type : payload.entityTypes) {
        const int source_sprite_index = static_cast<int>(incoming_type.spriteIndex);
        if (source_sprite_index >= 0 && static_cast<size_t>(source_sprite_index) >= appended_count) {
            ++skipped_truncated_types;
            continue;
        }

        const int allocated_id = AllocateLowestUnusedTypeId(used_type_ids);
        if (allocated_id < 0) {
            ++skipped_full_type_ids;
            continue;
        }

        vchar64::EntityType remapped_type = incoming_type;
        remapped_type.typeId = static_cast<uint8_t>(allocated_id);
        if (source_sprite_index >= 0) {
            remapped_type.spriteIndex = static_cast<int16_t>(
                base_offset + static_cast<size_t>(source_sprite_index));
        }

        const size_t incoming_slot = static_cast<size_t>(incoming_type.typeId);
        if (!type_id_map[incoming_slot].valid) {
            type_id_map[incoming_slot] = RemappedEntityTypeInfo {
                true,
                remapped_type.typeId,
                source_sprite_index,
            };
        }
        prepared.merged_types.push_back(std::move(remapped_type));
    }

    size_t skipped_entity_cap = 0U;
    for (const vchar64::MapEntity& incoming_entity : payload.entityLayer.entities) {
        const RemappedEntityTypeInfo& mapped_info = type_id_map[static_cast<size_t>(incoming_entity.typeId)];
        if (!mapped_info.valid) {
            continue;
        }
        if (prepared.merged_layer.entities.size() >= vchar64::MapEntityLayer::kMaxEntitiesPerMap) {
            ++skipped_entity_cap;
            continue;
        }

        vchar64::MapEntity placed_entity = incoming_entity;
        placed_entity.typeId = mapped_info.new_type_id;

        // Re-project VIC-II pixel coordinates against the destination tile pitch when
        // active hardware metadata is present and coordinates were not pre-projected
        // (such as cropped map sub-region finalization); otherwise clamp precomputed
        // cell coordinates directly into destination map bounds.
        const bool has_vic_meta = mapped_info.source_sprite_index >= 0
            && static_cast<size_t>(mapped_info.source_sprite_index) < payload.spriteMeta.size()
            && payload.spriteMeta[static_cast<size_t>(mapped_info.source_sprite_index)].hwIndex >= 0;
        if (has_vic_meta && !payload.preservePreprojectedEntityCoords) {
            const vchar64::vice::ViceSpriteMeta& sprite_meta = payload.spriteMeta[static_cast<size_t>(mapped_info.source_sprite_index)];
            placed_entity.x = static_cast<uint16_t>(vchar64::ProjectVicCoordToCell(
                sprite_meta.vicX,
                vchar64::kVicBorderOriginX,
                vchar64::kVicSpriteCenterOffsetX,
                tile_pixel_width,
                dest_width));
            placed_entity.y = static_cast<uint16_t>(vchar64::ProjectVicCoordToCell(
                sprite_meta.vicY,
                vchar64::kVicBorderOriginY,
                vchar64::kVicSpriteCenterOffsetY,
                tile_pixel_height,
                dest_height));
        } else {
            placed_entity.x = static_cast<uint16_t>(
                std::clamp(static_cast<int>(incoming_entity.x), 0, dest_width - 1));
            placed_entity.y = static_cast<uint16_t>(
                std::clamp(static_cast<int>(incoming_entity.y), 0, dest_height - 1));
        }
        prepared.merged_layer.entities.push_back(placed_entity);
    }

    prepared.merged_layer.clampToMapSize(dest_map_size);

    if (skipped_truncated_types > 0U) {
        prepared.warnings.append(
            QStringLiteral("Skipped %1 entity type(s) linked to truncated sprites.")
                .arg(skipped_truncated_types));
    }
    if (skipped_full_type_ids > 0U) {
        prepared.warnings.append(
            QStringLiteral("Entity type limit (%1) reached; skipped %2 incoming entity type(s).")
                .arg(vchar64::EntityType::kMaxTypes)
                .arg(skipped_full_type_ids));
    }
    if (skipped_entity_cap > 0U) {
        prepared.warnings.append(
            QStringLiteral("Map entity limit (%1) reached; skipped %2 incoming entity placement(s).")
                .arg(vchar64::MapEntityLayer::kMaxEntitiesPerMap)
                .arg(skipped_entity_cap));
    }

    return prepared;
}

} // namespace

namespace vchar64 {

int ProjectVicCoordToCell(
    int vic_coord,
    int border_origin,
    int sprite_half_extent,
    int cell_px,
    int map_extent) noexcept
{
    const int safe_cell_px = std::max(1, cell_px);
    const int safe_map_extent = std::max(1, map_extent);
    // Clamp sprites positioned left/above the visible VIC-II border directly to
    // cell 0 before dividing so negative offsets never map to negative cells.
    const int shifted = vic_coord - border_origin + sprite_half_extent;
    const int raw_cell = (shifted <= 0) ? 0 : (shifted / safe_cell_px);
    return std::clamp(raw_cell, 0, safe_map_extent - 1);
}

SpriteBank FilterSelectedSprites(
    const SpriteBank& source_bank,
    const std::vector<bool>& selected_mask,
    const std::vector<vice::ViceSpriteMeta>* source_meta,
    const std::vector<EntityType>* source_entity_types,
    const MapEntityLayer* source_entity_layer,
    std::vector<vice::ViceSpriteMeta>* out_filtered_meta,
    std::vector<EntityType>* out_filtered_types,
    MapEntityLayer* out_filtered_layer)
{
    SpriteBank filtered_bank;
    filtered_bank.multicolor0 = static_cast<uint8_t>(source_bank.multicolor0 & 0x0FU);
    filtered_bank.multicolor1 = static_cast<uint8_t>(source_bank.multicolor1 & 0x0FU);

    // Stage optional outputs in local containers before moving into caller out-pointers
    // so aliasing input and output pointers (e.g. filtering in place) remains safe.
    std::vector<vice::ViceSpriteMeta> filtered_meta;
    std::vector<EntityType> filtered_types;
    MapEntityLayer filtered_layer;

    const size_t source_count = source_bank.sprites.size();
    const size_t mask_count = std::min(source_count, selected_mask.size());
    std::vector<int16_t> old_to_new(source_count, int16_t { -1 });

    filtered_bank.sprites.reserve(std::min(mask_count, SpriteBank::kMaxSprites));
    if (out_filtered_meta != nullptr && source_meta != nullptr) {
        filtered_meta.reserve(std::min(mask_count, source_meta->size()));
    }

    for (size_t old_index = 0U; old_index < mask_count; ++old_index) {
        if (!selected_mask[old_index]) {
            continue;
        }
        if (filtered_bank.sprites.size() >= SpriteBank::kMaxSprites) {
            break;
        }
        const int16_t new_index = static_cast<int16_t>(filtered_bank.sprites.size());
        old_to_new[old_index] = new_index;
        filtered_bank.sprites.push_back(source_bank.sprites[old_index]);
        if (out_filtered_meta != nullptr
            && source_meta != nullptr
            && old_index < source_meta->size()) {
            filtered_meta.push_back((*source_meta)[old_index]);
        }
    }

    // Remap surviving overlaySpriteIndex links and sanitize broken, self, or
    // out-of-bounds references to -1.
    for (size_t new_index = 0U; new_index < filtered_bank.sprites.size(); ++new_index) {
        HardwareSprite& sprite = filtered_bank.sprites[new_index];
        const int old_overlay = static_cast<int>(sprite.overlaySpriteIndex);
        if (old_overlay < 0 || static_cast<size_t>(old_overlay) >= old_to_new.size()) {
            sprite.overlaySpriteIndex = -1;
            continue;
        }
        const int16_t mapped_overlay = old_to_new[static_cast<size_t>(old_overlay)];
        if (mapped_overlay < 0 || static_cast<size_t>(mapped_overlay) == new_index) {
            sprite.overlaySpriteIndex = -1;
        } else {
            sprite.overlaySpriteIndex = mapped_overlay;
        }
    }

    if (source_entity_types != nullptr) {
        std::array<bool, EntityType::kMaxTypes> surviving_type_ids { };
        for (const EntityType& source_type : *source_entity_types) {
            const int old_sprite_index = static_cast<int>(source_type.spriteIndex);
            if (old_sprite_index < 0
                || static_cast<size_t>(old_sprite_index) >= old_to_new.size()) {
                continue;
            }
            const int16_t mapped_sprite = old_to_new[static_cast<size_t>(old_sprite_index)];
            if (mapped_sprite < 0) {
                continue;
            }
            surviving_type_ids[static_cast<size_t>(source_type.typeId)] = true;
            if (out_filtered_types != nullptr) {
                EntityType remapped_type = source_type;
                remapped_type.spriteIndex = mapped_sprite;
                filtered_types.push_back(std::move(remapped_type));
            }
        }

        if (out_filtered_layer != nullptr && source_entity_layer != nullptr) {
            for (const MapEntity& entity : source_entity_layer->entities) {
                if (surviving_type_ids[static_cast<size_t>(entity.typeId)]) {
                    filtered_layer.entities.push_back(entity);
                }
            }
            if (!filtered_bank.sprites.empty()) {
                filtered_layer.zones = source_entity_layer->zones;
            }
        }
    }

    if (out_filtered_meta != nullptr) {
        *out_filtered_meta = std::move(filtered_meta);
    }
    if (out_filtered_types != nullptr) {
        *out_filtered_types = std::move(filtered_types);
    }
    if (out_filtered_layer != nullptr) {
        *out_filtered_layer = std::move(filtered_layer);
    }
    return filtered_bank;
}

SpriteBank MergeSpriteBanks(
    const SpriteBank& existing,
    const SpriteBank& incoming,
    ViceSpriteMergeMode mode,
    bool update_shared_colors,
    size_t* out_base_offset,
    size_t* out_appended_count)
{
    SpriteBank merged;
    size_t base_offset = 0U;
    size_t appended_count = 0U;

    if (mode == ViceSpriteMergeMode::kReplace) {
        merged.multicolor0 = static_cast<uint8_t>(incoming.multicolor0 & 0x0FU);
        merged.multicolor1 = static_cast<uint8_t>(incoming.multicolor1 & 0x0FU);
        appended_count = std::min(incoming.sprites.size(), SpriteBank::kMaxSprites);
    } else {
        merged = existing;
        if (merged.sprites.size() > SpriteBank::kMaxSprites) {
            merged.sprites.resize(SpriteBank::kMaxSprites);
        }
        base_offset = merged.sprites.size();
        const size_t remaining_capacity = SpriteBank::kMaxSprites - base_offset;
        appended_count = std::min(incoming.sprites.size(), remaining_capacity);

        if (update_shared_colors || existing.sprites.empty()) {
            merged.multicolor0 = static_cast<uint8_t>(incoming.multicolor0 & 0x0FU);
            merged.multicolor1 = static_cast<uint8_t>(incoming.multicolor1 & 0x0FU);
        }
    }

    merged.sprites.reserve(base_offset + appended_count);
    for (size_t local_index = 0U; local_index < appended_count; ++local_index) {
        HardwareSprite sprite = incoming.sprites[local_index];
        sprite.overlaySpriteIndex = SanitizeAndShiftOverlayIndex(
            sprite.overlaySpriteIndex,
            local_index,
            appended_count,
            base_offset);
        merged.sprites.push_back(std::move(sprite));
    }

    if (out_base_offset != nullptr) {
        *out_base_offset = base_offset;
    }
    if (out_appended_count != nullptr) {
        *out_appended_count = appended_count;
    }
    return merged;
}

ViceMergeCompatibility CheckViceMergeCompatibility(
    const State& target,
    const ViceMergePayload& payload)
{
    ViceMergeCompatibility compatibility;

    if (target.isBitmapMode()) {
        compatibility.canMergeCharset = false;
        compatibility.canMergeTileset = false;
        compatibility.canMergeMaterials = false;
        compatibility.canMergeMap = false;
        compatibility.canMergeMapIfTilesetImported = false;
        if (target.isBitmapHiResMode()) {
            compatibility.canMergeVicColors = false;
            compatibility.vicColorsBgOnly = false;
            compatibility.incompatibilityReason = QStringLiteral(
                "Bitmap Hi-Res projects cannot merge charsets, tilesets, materials, maps, or VIC-II background registers ($D021-$D024); sprites can still be merged.");
        } else {
            compatibility.canMergeVicColors = true;
            compatibility.vicColorsBgOnly = true;
            compatibility.incompatibilityReason = QStringLiteral(
                "Bitmap Multicolor projects cannot merge charsets, tilesets, materials, or maps; only $D021 background color and sprites can be merged.");
        }
        return compatibility;
    }

    if (payload.isBitmapSource) {
        compatibility.canMergeCharset = false;
        compatibility.canMergeTileset = false;
        compatibility.canMergeMaterials = false;
        compatibility.canMergeMap = false;
        compatibility.canMergeMapIfTilesetImported = false;
        compatibility.canMergeVicColors = true;
        compatibility.vicColorsBgOnly = false;
        compatibility.incompatibilityReason = QStringLiteral(
            "40x25 Bitmap Picture Rip cannot merge its bitmap or map into a Text/ECM project; use Create New Project or merge only VIC colors and sprites.");
        return compatibility;
    }

    const State::TileProperties target_tile_props = target.getTileProperties();
    const State::TileProperties& source_tile_props = payload.tileProperties;
    if (source_tile_props.size.width() < 1
        || source_tile_props.size.height() < 1
        || source_tile_props.size.width() > State::MAX_TILE_WIDTH
        || source_tile_props.size.height() > State::MAX_TILE_HEIGHT) {
        compatibility.canMergeTileset = false;
        compatibility.canMergeMap = false;
        compatibility.canMergeMapIfTilesetImported = false;
        compatibility.incompatibilityReason = QStringLiteral(
            "Snapshot tile dimensions (%1x%2) are out of valid bounds.")
                                                  .arg(source_tile_props.size.width())
                                                  .arg(source_tile_props.size.height());
        return compatibility;
    }

    if (target_tile_props.size != source_tile_props.size) {
        compatibility.canMergeMap = false;
        compatibility.canMergeMapIfTilesetImported = true;
        compatibility.incompatibilityReason = QStringLiteral(
            "Map tile size mismatch: snapshot map uses %1x%2 tiles while the current project uses %3x%4 tiles (check Tileset too to replace the project tileset).")
                                                  .arg(source_tile_props.size.width())
                                                  .arg(source_tile_props.size.height())
                                                  .arg(target_tile_props.size.width())
                                                  .arg(target_tile_props.size.height());
        return compatibility;
    }

    const bool is_source_multi_char_arbitrary = (source_tile_props.layoutMode == State::TILE_LAYOUT_ARBITRARY)
        && (source_tile_props.size.width() * source_tile_props.size.height() > 1);
    if (is_source_multi_char_arbitrary && !target.isArbitraryTileLayout()) {
        compatibility.canMergeMap = false;
        compatibility.canMergeMapIfTilesetImported = true;
        compatibility.incompatibilityReason = QStringLiteral(
            "Multi-character (%1x%2) Arbitrary Tile Table maps require an Arbitrary tileset project (check Tileset too to replace the project tileset).")
                                                  .arg(source_tile_props.size.width())
                                                  .arg(source_tile_props.size.height());
        return compatibility;
    }

    return compatibility;
}

Result<ImportReport> ApplyViceMergeToState(
    State& target,
    const ViceMergePayload& payload,
    const ViceMergeSelection& selection)
{
    const ViceMergeCompatibility compatibility = CheckViceMergeCompatibility(target, payload);
    const Result<void> validation = ValidateMergeRequest(target, payload, selection, compatibility);
    if (!validation.isOk()) {
        return Result<ImportReport>::err(validation.error().code, validation.error().detail);
    }

    ImportReport report;

    // Pre-check whether any selected section will actually push a QUndoCommand
    // onto target BEFORE opening ScopedUndoMacro, preventing empty Qt 6 undo
    // entries that dirty clean documents and wipe Redo history. When map_mutates
    // or tileset_mutates is true, downstream checks defer to execution time
    // because map/tileset updates change active overrides and destination bounds.
    const bool charset_mutates = selection.importCharset && (payload.charset != target.charset());
    const bool tileset_mutates = selection.importTileset && WillTilesetMergeMutate(target, payload);
    const std::vector<uint8_t> normalized_materials = selection.importMaterials
        ? NormalizeCharMaterials(payload.charMaterials, static_cast<size_t>(target.activeCharCount()))
        : std::vector<uint8_t> { };
    const bool materials_mutates = selection.importMaterials && (normalized_materials != target.charMaterials());
    const bool map_mutates = selection.importMap;
    const bool vic_colors_mutates = selection.importVicColors
        && (map_mutates || WillVicColorMergeMutate(target, payload, compatibility));

    SpriteBank merged_bank;
    size_t base_offset = 0U;
    size_t appended_count = 0U;
    bool sprites_mutates = false;
    if (selection.importSprites) {
        merged_bank = MergeSpriteBanks(
            target.spriteBank(),
            payload.sprites,
            selection.spriteMode,
            selection.updateSharedSpriteColors,
            &base_offset,
            &appended_count);
        sprites_mutates = (merged_bank != target.spriteBank());
        if (appended_count < payload.sprites.sprites.size()) {
            const size_t dropped_sprites = payload.sprites.sprites.size() - appended_count;
            report.warnings.append(
                QStringLiteral("Sprite bank reached the %1-sprite limit; truncated %2 incoming sprite(s).")
                    .arg(SpriteBank::kMaxSprites)
                    .arg(dropped_sprites));
        }
    }

    std::optional<PreparedEntityMerge> precomputed_entities;
    bool entities_mutates = false;
    if (selection.importEntities && !map_mutates && !tileset_mutates) {
        precomputed_entities = PrepareEntityMerge(target, payload, base_offset, appended_count);
        const bool types_differ = (precomputed_entities->merged_types != target.entityTypes());
        const bool layer_differs = (precomputed_entities->merged_layer
            != target.entityLayer(precomputed_entities->dest_map_index));
        entities_mutates = types_differ || layer_differs;
    }

    const bool will_mutate = charset_mutates
        || tileset_mutates
        || materials_mutates
        || map_mutates
        || vic_colors_mutates
        || sprites_mutates
        || entities_mutates;
    if (!will_mutate) {
        if (precomputed_entities.has_value()) {
            report.warnings.append(precomputed_entities->warnings);
        }
        return Result<ImportReport>::ok(std::move(report));
    }

    ScopedUndoMacro undo_macro(target.undoStack(), QStringLiteral("Import from VICE Snapshot"));

    // 1. Charset replacement (preserves materials, tile tags/names, terrains, maps, and sprites).
    if (charset_mutates) {
        target.replaceCharset(payload.charset);
        report.bytesRead += static_cast<qint64>(payload.charset.size());
    }

    // 2. Tileset replacement (runs BEFORE map merge so newly imported maps target
    //    the incoming tile geometry and tile count).
    if (tileset_mutates) {
        const State::TileColorsBuffer* tile_colors_ptr = (payload.hasExplicitTileOrCharColors && !payload.tileColors.empty())
            ? &payload.tileColors
            : nullptr;
        const State::CharColorsBuffer* char_colors_ptr = (payload.hasExplicitTileOrCharColors && !payload.charColors.empty())
            ? &payload.charColors
            : nullptr;
        const bool apply_fg_mode = payload.hasExplicitTileOrCharColors
            && (payload.foregroundColorMode == State::FOREGROUND_COLOR_PER_TILE
                || payload.foregroundColorMode == State::FOREGROUND_COLOR_PER_CHAR_DEF);
        const State::ForegroundColorMode* fg_mode_ptr = apply_fg_mode ? &payload.foregroundColorMode : nullptr;
        target.replaceTileset(
            payload.tileProperties,
            payload.tileTable,
            tile_colors_ptr,
            char_colors_ptr,
            fg_mode_ptr);
        report.bytesRead += static_cast<qint64>(payload.tileTable.size());
    }

    // 3. Character materials replacement (4-bit per-char collision/property tags).
    if (materials_mutates) {
        target.replaceCharMaterials(normalized_materials);
        report.bytesRead += static_cast<qint64>(normalized_materials.size());
    }

    // 4. Map merge (runs BEFORE VIC colors so newly added tabs update base project pens
    //    instead of mutating a previous map's MapColorOverride).
    if (selection.importMap) {
        ApplyMapMerge(target, payload, selection, report);
    }

    // 5. VIC-II background/multicolor registers ($D021..$D024, or $D021 only in Bitmap Multicolor).
    if (selection.importVicColors) {
        ApplyVicColorMerge(target, payload, compatibility);
    }

    // 6. Hardware sprites merge (Append or Replace, capped at SpriteBank::kMaxSprites).
    if (selection.importSprites) {
        if (sprites_mutates) {
            target.setSpriteBank(merged_bank);
        }
        report.bytesRead += static_cast<qint64>(appended_count * HardwareSprite::kAlignedBytes);
    }

    // 7. Linked map entities (runs AFTER importTileset, importMap, and importSprites so
    //    placements project onto the final tile dimensions, map bounds, and sprite indices).
    if (selection.importEntities) {
        PreparedEntityMerge prepared_entities = precomputed_entities.has_value()
            ? std::move(*precomputed_entities)
            : PrepareEntityMerge(target, payload, base_offset, appended_count);
        report.warnings.append(prepared_entities.warnings);
        target.setEntityTypes(prepared_entities.merged_types);
        target.setMapEntityLayer(
            prepared_entities.dest_map_index,
            prepared_entities.merged_layer,
            QStringLiteral("Import VICE Sprite Entities"));
    }

    return Result<ImportReport>::ok(std::move(report));
}

std::vector<ViceMapCandidate> ScanViceMapCandidates(
    const uint8_t* ram_64k,
    int max_tile_index,
    const std::vector<std::pair<int, int>>& exclude_ranges,
    int max_candidates,
    const std::atomic<bool>* cancel_flag)
{
    std::vector<ViceMapCandidate> candidates;
    if (ram_64k == nullptr || max_tile_index < 2 || max_candidates <= 0 || IsCanceled(cancel_flag)) {
        return candidates;
    }

    constexpr int kRamBytes = 65536;
    constexpr int kMinRunBytes = 64;
    constexpr int kZeroGapSplitThreshold = 64;
    constexpr int kMaxCandidateHeight = 512;
    constexpr std::array<int, 23> kStandardWidths {
        8, 10, 12, 14, 15, 16, 18, 20, 24, 25, 28, 30, 32, 36, 40, 48, 50, 60, 64, 80, 96, 100, 128
    };

    const uint8_t max_valid_byte = static_cast<uint8_t>(std::clamp(max_tile_index, 0, 255));

    // Mark excluded RAM ranges (such as known Charset and Tile Table buffers)
    // so the scanner focuses on genuine map regions.
    std::array<bool, kRamBytes> excluded { };
    for (const std::pair<int, int>& range : exclude_ranges) {
        if (range.second <= 0) {
            continue;
        }
        const int clamped_len = std::min(range.second, kRamBytes);
        for (int offset = 0; offset < clamped_len; ++offset) {
            const int addr = (range.first + offset) & 0xFFFF;
            excluded[static_cast<size_t>(addr)] = true;
        }
    }

    struct RawRun {
        int start = 0;
        int length = 0;
        int distinct = 0;
        uint8_t dominant = 0U;
        double baseline = 0.0;
    };
    std::vector<RawRun> runs;

    // Collect contiguous runs of valid tile indices, splitting on interior
    // zero-filled gaps (>= 64 zero bytes) and trimming leading/trailing zeros.
    auto emit_trimmed_run = [&](int seg_start, int seg_end) {
        while (seg_start < seg_end && ram_64k[seg_start] == 0U) {
            ++seg_start;
        }
        while (seg_end > seg_start && ram_64k[seg_end - 1] == 0U) {
            --seg_end;
        }
        const int len = seg_end - seg_start;
        if (len < kMinRunBytes) {
            return;
        }

        std::array<int, 256> freq { };
        int distinct = 0;
        int max_freq = 0;
        uint8_t dominant = 0U;
        for (int i = seg_start; i < seg_end; ++i) {
            const uint8_t value = ram_64k[i];
            if (freq[value] == 0) {
                ++distinct;
            }
            ++freq[value];
            if (freq[value] > max_freq) {
                max_freq = freq[value];
                dominant = value;
            }
        }
        // Reject constant or near-constant fills (e.g., blank screen buffers).
        if (distinct < 3 || max_freq > (len * 97) / 100) {
            return;
        }

        double baseline = 0.0;
        const double inv_len = 1.0 / static_cast<double>(len);
        for (int count : freq) {
            if (count > 0) {
                const double p = static_cast<double>(count) * inv_len;
                baseline += p * p;
            }
        }
        runs.push_back(RawRun { seg_start, len, distinct, dominant, baseline });
    };

    int pos = 0;
    while (pos < kRamBytes) {
        if (IsCanceled(cancel_flag)) {
            return { };
        }
        if (excluded[static_cast<size_t>(pos)] || ram_64k[pos] > max_valid_byte) {
            ++pos;
            continue;
        }
        const int run_start = pos;
        int zero_streak = 0;
        int sub_start = run_start;
        while (pos < kRamBytes && !excluded[static_cast<size_t>(pos)] && ram_64k[pos] <= max_valid_byte) {
            if (ram_64k[pos] == 0U) {
                ++zero_streak;
                if (zero_streak == kZeroGapSplitThreshold) {
                    emit_trimmed_run(sub_start, pos - zero_streak + 1);
                    sub_start = pos + 1;
                }
            } else {
                if (zero_streak >= kZeroGapSplitThreshold) {
                    sub_start = pos;
                }
                zero_streak = 0;
            }
            ++pos;
        }
        emit_trimmed_run(sub_start, pos);
    }

    // Score width hypotheses per run using excess vertical correlation above the
    // random independence baseline plus non-background vertical alignment so
    // rivers, roads, walls, and fences snap into alignment at the true width.
    for (const RawRun& run : runs) {
        if (IsCanceled(cancel_flag)) {
            return { };
        }
        std::vector<int> widths_to_test(kStandardWidths.begin(), kStandardWidths.end());
        for (int d = 8; d <= 128; ++d) {
            if ((run.length % d) == 0 && (run.length / d) >= 4) {
                if (std::find(widths_to_test.begin(), widths_to_test.end(), d) == widths_to_test.end()) {
                    widths_to_test.push_back(d);
                }
            }
        }

        std::vector<ViceMapCandidate> run_candidates;
        const double size_weight = std::log2(static_cast<double>(std::min(run.length, 16384)));

        for (int width : widths_to_test) {
            if (IsCanceled(cancel_flag)) {
                return { };
            }
            const int height = std::min(run.length / width, kMaxCandidateHeight);
            if (height < 4) {
                continue;
            }
            const int eval_len = width * height;
            const int pair_count = eval_len - width;
            if (pair_count <= 0) {
                continue;
            }

            int vert_matches = 0;
            int non_bg_pairs = 0;
            int non_bg_matches = 0;
            for (int i = 0; i < pair_count; ++i) {
                const uint8_t a = ram_64k[run.start + i];
                const uint8_t b = ram_64k[run.start + i + width];
                if (a == b) {
                    ++vert_matches;
                }
                if (a != run.dominant && b != run.dominant) {
                    ++non_bg_pairs;
                    if (a == b) {
                        ++non_bg_matches;
                    }
                }
            }

            const double vert_rate = static_cast<double>(vert_matches) / static_cast<double>(pair_count);
            const double excess_vert = vert_rate - run.baseline;
            const double non_bg_rate = (non_bg_pairs >= 8)
                ? (static_cast<double>(non_bg_matches) / static_cast<double>(non_bg_pairs))
                : 0.0;
            const bool exact_divisor = (run.length % width) == 0;
            const bool canonical_width = (width == 16 || width == 20 || width == 32 || width == 40 || width == 64);

            const double coherence = std::max(0.0, excess_vert) * 2.4
                + non_bg_rate * 0.9
                + (exact_divisor ? 0.14 : 0.0)
                + (canonical_width ? 0.06 : 0.0);
            const double score = size_weight * (0.25 + coherence);

            ViceMapCandidate cand;
            cand.address = static_cast<uint16_t>(run.start);
            cand.width = width;
            cand.height = height;
            cand.byteLength = run.length;
            cand.distinctValues = run.distinct;
            cand.score = score;
            run_candidates.push_back(cand);
        }

        std::sort(
            run_candidates.begin(),
            run_candidates.end(),
            [](const ViceMapCandidate& a, const ViceMapCandidate& b) {
                if (a.score != b.score) {
                    return a.score > b.score;
                }
                return a.width < b.width;
            });

        // Keep up to 3 distinct width hypotheses per strong run so the user can
        // visually compare alternative strides side-by-side in the thumbnail strip.
        const size_t keep_per_run = (run.length >= 512) ? 3U : 1U;
        for (size_t i = 0U; i < std::min(run_candidates.size(), keep_per_run); ++i) {
            candidates.push_back(run_candidates[i]);
        }
    }

    std::sort(
        candidates.begin(),
        candidates.end(),
        [](const ViceMapCandidate& a, const ViceMapCandidate& b) {
            if (a.score != b.score) {
                return a.score > b.score;
            }
            if (a.address != b.address) {
                return a.address < b.address;
            }
            return a.width < b.width;
        });

    if (static_cast<int>(candidates.size()) > max_candidates) {
        candidates.resize(static_cast<size_t>(max_candidates));
    }
    return candidates;
}

int EstimateViceMapHeight(
    const uint8_t* ram_64k,
    uint16_t map_address,
    int map_width,
    int max_tile_index,
    bool map_16bit_le)
{
    constexpr int kMaxAutoHeight = 512;
    if (ram_64k == nullptr || map_width < 1 || max_tile_index < 0) {
        return 1;
    }
    const int bytes_per_cell = map_16bit_le ? 2 : 1;
    const int max_cells_in_ram = (65536 - static_cast<int>(map_address)) / bytes_per_cell;
    const int max_cells = std::min(max_cells_in_ram, map_width * kMaxAutoHeight);
    if (max_cells <= 0) {
        return 1;
    }

    int valid_cells = 0;
    int trailing_zeros = 0;
    for (int cell = 0; cell < max_cells; ++cell) {
        const uint32_t byte_addr = static_cast<uint32_t>(map_address)
            + static_cast<uint32_t>(cell * bytes_per_cell);
        uint16_t value = 0U;
        if (map_16bit_le) {
            value = static_cast<uint16_t>(
                ram_64k[byte_addr & 0xFFFFU]
                | static_cast<uint16_t>(ram_64k[(byte_addr + 1U) & 0xFFFFU] << 8U));
        } else {
            value = static_cast<uint16_t>(ram_64k[byte_addr & 0xFFFFU]);
        }
        if (static_cast<int>(value) > max_tile_index) {
            break;
        }
        ++valid_cells;
        if (value == 0U) {
            ++trailing_zeros;
            // Stop at a large trailing zero-filled RAM gap (at least 64 cells
            // and at least 2 full rows).
            if (trailing_zeros >= std::max(64, map_width * 2)) {
                valid_cells -= trailing_zeros;
                break;
            }
        } else {
            trailing_zeros = 0;
        }
    }

    const int rows = valid_cells / map_width;
    return std::clamp(rows, 1, kMaxAutoHeight);
}

ViceTileMicroAtlas BuildViceTileMicroAtlas(const State& state)
{
    ViceTileMicroAtlas atlas;
    const State::TileProperties props = state.getTileProperties();
    atlas.tileWidth = std::clamp(props.size.width(), 1, State::MAX_TILE_WIDTH);
    atlas.tileHeight = std::clamp(props.size.height(), 1, State::MAX_TILE_HEIGHT);
    atlas.backgroundRgb = Palette::getColor(state.getColorForPen(State::PEN_BACKGROUND)).rgba();

    const int tile_count = std::max(1, state.maxTiles());
    atlas.tiles.resize(static_cast<size_t>(tile_count));
    for (int tile_index = 0; tile_index < tile_count; ++tile_index) {
        QImage micro(atlas.tileWidth, atlas.tileHeight, QImage::Format_ARGB32);
        // Pass -1 for forced foreground and screen colors so each tile uses its own state colors.
        DocumentImageRenderer::rasterizeTileMicroThumbnail(
            state,
            micro,
            tile_index,
            atlas.tileWidth,
            atlas.tileHeight,
            -1,
            -1,
            atlas.backgroundRgb);
        atlas.tiles[static_cast<size_t>(tile_index)] = std::move(micro);
    }
    return atlas;
}

QImage RenderViceMapOverview(
    const State& state,
    int max_pixels_per_char,
    int max_output_dim)
{
    const QSize map_size = state.getMapSize();
    const int map_w = std::max(1, map_size.width());
    const int map_h = std::max(1, map_size.height());
    const State::TileProperties props = state.getTileProperties();
    const int tile_w = std::clamp(props.size.width(), 1, State::MAX_TILE_WIDTH);
    const int tile_h = std::clamp(props.size.height(), 1, State::MAX_TILE_HEIGHT);

    const uint64_t full_w = static_cast<uint64_t>(map_w) * static_cast<uint64_t>(tile_w) * 8ULL;
    const uint64_t full_h = static_cast<uint64_t>(map_h) * static_cast<uint64_t>(tile_h) * 8ULL;
    // Small maps (e.g., standard 40x25 screens) render pixel-exact directly with opaque background.
    if (full_w <= 1024ULL && full_h <= 1024ULL && (full_w * full_h) <= (1024ULL * 1024ULL)) {
        return DocumentImageRenderer::renderMap(state, false);
    }

    const ViceTileMicroAtlas atlas = BuildViceTileMicroAtlas(state);
    const int total_chars_w = map_w * tile_w;
    const int total_chars_h = map_h * tile_h;
    const int capped_dim = std::max(64, max_output_dim);

    int px_per_char = std::clamp(max_pixels_per_char, 1, 4);
    while (px_per_char > 1
        && (total_chars_w * px_per_char > capped_dim || total_chars_h * px_per_char > capped_dim)) {
        --px_per_char;
    }

    const int raw_w = total_chars_w;
    const int raw_h = total_chars_h;
    QImage raw_overview(raw_w, raw_h, QImage::Format_ARGB32);
    if (raw_overview.isNull()) {
        return QImage { };
    }
    raw_overview.fill(atlas.backgroundRgb);

    const bool use_per_cell_color = (state.getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR);
    QImage scratch_tile(tile_w, tile_h, QImage::Format_ARGB32);
    const int tile_limit = static_cast<int>(atlas.tiles.size());

    for (int my = 0; my < map_h; ++my) {
        for (int mx = 0; mx < map_w; ++mx) {
            const QPoint coord(mx, my);
            const int tile_idx = std::clamp(state.getTileIndexFromMap(coord), 0, std::max(0, tile_limit - 1));
            const QImage* src_tile = &atlas.tiles[static_cast<size_t>(tile_idx)];
            if (use_per_cell_color) {
                DocumentImageRenderer::rasterizeTileMicroThumbnail(
                    state,
                    scratch_tile,
                    tile_idx,
                    tile_w,
                    tile_h,
                    state.getColorFromMap(coord),
                    -1,
                    atlas.backgroundRgb);
                src_tile = &scratch_tile;
            }
            for (int ty = 0; ty < tile_h; ++ty) {
                const QRgb* const src_line = static_cast<const QRgb*>(
                    static_cast<const void*>(src_tile->constScanLine(ty)));
                QRgb* const dst_line = static_cast<QRgb*>(
                    static_cast<void*>(raw_overview.scanLine(my * tile_h + ty)));
                std::copy_n(src_line, tile_w, dst_line + mx * tile_w);
            }
        }
    }

    if (px_per_char > 1) {
        return raw_overview.scaled(
            raw_w * px_per_char,
            raw_h * px_per_char,
            Qt::IgnoreAspectRatio,
            Qt::FastTransformation);
    }
    if (raw_w > capped_dim || raw_h > capped_dim) {
        return raw_overview.scaled(
            capped_dim,
            capped_dim,
            Qt::KeepAspectRatio,
            Qt::FastTransformation);
    }
    return raw_overview;
}

QImage RenderViceMapCandidateThumbnail(
    const ViceTileMicroAtlas& atlas,
    const uint8_t* ram_64k,
    uint16_t map_address,
    int map_width,
    int map_height,
    vice::ViceMapLayout layout,
    bool map_16bit_le,
    int max_thumb_width,
    int max_thumb_height)
{
    if (ram_64k == nullptr || atlas.tiles.empty() || map_width < 1 || map_height < 1) {
        return QImage { };
    }
    const int tile_w = std::max(1, atlas.tileWidth);
    const int tile_h = std::max(1, atlas.tileHeight);
    const int tile_limit = static_cast<int>(atlas.tiles.size());
    const int thumb_cap_w = std::max(16, max_thumb_width);
    const int thumb_cap_h = std::max(16, max_thumb_height);

    // Compute a readable preview window so extreme aspect ratios (such as Rambo's
    // 16x238 tall vertical scroller or a 256x12 horizontal scroller) fill the
    // candidate thumbnail crisply instead of collapsing into a narrow sliver.
    const int full_src_w = map_width * tile_w;
    const int full_src_h = map_height * tile_h;
    const int window_src_w = (full_src_w > full_src_h * 2)
        ? std::min(full_src_w, std::max(tile_w, (full_src_h * thumb_cap_w) / thumb_cap_h))
        : full_src_w;
    const int window_src_h = (full_src_h > full_src_w * 2)
        ? std::min(full_src_h, std::max(tile_h, (full_src_w * thumb_cap_h) / thumb_cap_w))
        : full_src_h;

    int dst_w = thumb_cap_w;
    int dst_h = thumb_cap_h;
    if (window_src_w * thumb_cap_h >= window_src_h * thumb_cap_w) {
        dst_w = thumb_cap_w;
        dst_h = std::clamp((window_src_h * thumb_cap_w) / std::max(1, window_src_w), 24, thumb_cap_h);
    } else {
        dst_h = thumb_cap_h;
        dst_w = std::clamp((window_src_w * thumb_cap_h) / std::max(1, window_src_h), 24, thumb_cap_w);
    }

    QImage thumb(dst_w, dst_h, QImage::Format_ARGB32);
    if (thumb.isNull()) {
        return QImage { };
    }
    thumb.fill(atlas.backgroundRgb);

    const uint32_t map_base = static_cast<uint32_t>(map_address);
    for (int py = 0; py < dst_h; ++py) {
        const int src_y = static_cast<int>((static_cast<int64_t>(py) * window_src_h) / dst_h);
        const int my = std::clamp(src_y / tile_h, 0, map_height - 1);
        const int ty = src_y % tile_h;
        QRgb* const dst_line = static_cast<QRgb*>(static_cast<void*>(thumb.scanLine(py)));

        for (int px = 0; px < dst_w; ++px) {
            const int src_x = static_cast<int>((static_cast<int64_t>(px) * window_src_w) / dst_w);
            const int mx = std::clamp(src_x / tile_w, 0, map_width - 1);
            const int tx = src_x % tile_w;

            const size_t src_idx = vice::MapSourceCellIndex(mx, my, map_width, map_height, layout);

            uint16_t raw_tile = 0U;
            if (map_16bit_le) {
                const uint32_t addr = map_base + static_cast<uint32_t>(src_idx) * 2U;
                raw_tile = static_cast<uint16_t>(
                    ram_64k[addr & 0xFFFFU]
                    | static_cast<uint16_t>(ram_64k[(addr + 1U) & 0xFFFFU] << 8U));
            } else {
                raw_tile = static_cast<uint16_t>(ram_64k[(map_base + static_cast<uint32_t>(src_idx)) & 0xFFFFU]);
            }
            const int tile_idx = (static_cast<int>(raw_tile) < tile_limit) ? static_cast<int>(raw_tile) : 0;
            const QRgb* const tile_line = static_cast<const QRgb*>(
                static_cast<const void*>(atlas.tiles[static_cast<size_t>(tile_idx)].constScanLine(ty)));
            dst_line[px] = tile_line[tx];
        }
    }
    return thumb;
}

} // namespace vchar64
