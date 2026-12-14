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

#pragma once

/**
 * @file clipboardcodec.h
 * @brief Endian-safe, bounds-validated clipboard serialization for charset, tile, and map selections.
 *
 * Replaces raw `reinterpret_cast<State::CopyRange*>` MIME dumps with a versioned
 * `"VC64CLIP"` v5 little-endian `QDataStream` envelope (`application/x-vchar64-clip-v2`)
 * (read-compatible with v2, v3, and v4) so untrusted or malformed system clipboard bytes
 * cannot trigger out-of-bounds reads.
 */

#include <cstdint>
#include <vector>

#include <QByteArray>

#include "core/result.h"
#include "state.h"

/**
 * @brief Versioned, architecture-independent clipboard payload for `CHARS`, `TILES`, and `MAP` ranges.
 *
 * For `CHARS` and `TILES`, `charset` (`2,048`..`32,768` bytes), `tileColors` (`256`..`4,096` 4-bit entries),
 * and optional `tileScreenColors` carry a full document snapshot indexed by `offset`, `blockSize`,
 * `skip`, and `count` (plus optional `charColors`, `charScreenColors`, and `charMaterials` for
 * `CHARS`, and 16-bit `tileTable` for `TILES` when `layoutMode == TILE_LAYOUT_ARBITRARY`).
 * For `MAP`, `mapCells` stores 16-bit tile indices (`0..4,095`) as either a tight
 * `blockSize * count` subgrid (`offset == 0`, `skip == 0`) or a strided slice bounded by
 * `State::kMaxMapCells`, while `mapColors` and `mapScreenColors` store optional per-cell `$D800`
 * and Screen RAM colors when copied from `State::FOREGROUND_COLOR_PER_CHAR` mode.
 */
struct ClipboardPayload {
    State::CopyRange::BufferType type = State::CopyRange::CHARS;
    int offset = 0;
    int blockSize = 0;
    int skip = 0;
    int count = 0;
    int sourceRowWidth = 0;
    State::TileProperties tileProperties { { 1, 1 }, 1 };

    State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
    State::TileColorsBuffer tileColors = State::makeDefaultTileColorsBuffer();
    State::TileScreenColorsBuffer tileScreenColors;
    State::CharColorsBuffer charColors;
    State::CharScreenColorsBuffer charScreenColors;
    std::vector<uint8_t> charMaterials;
    std::vector<uint16_t> tileTable;
    State::MapBuffer mapCells;
    State::ColorMapBuffer mapColors;
    State::ScreenColorMapBuffer mapScreenColors;

    /**
     * @brief Reconstructs a `State::CopyRange` descriptor matching this payload's buffer layout.
     */
    [[nodiscard]] State::CopyRange toCopyRange() const noexcept;
};

/**
 * @brief Bounds-checked little-endian `QDataStream` serializer and deserializer for clipboard MIME data.
 */
class ClipboardCodec {
public:
    static constexpr const char* kMimeType = "application/x-vchar64-clip-v2";
    static constexpr uint32_t kFormatVersion = 5U;

    /**
     * @brief Encodes `payload` into a `"VC64CLIP"` v5 little-endian byte stream.
     * @param payload Validated selection data to write to `QMimeData`.
     * @return Serialized byte buffer (64-byte v5 header plus payload and optional color-map trailers).
     */
    [[nodiscard]] static QByteArray serialize(const ClipboardPayload& payload);

    /**
     * @brief Parses and validates untrusted system clipboard bytes from `kMimeType`.
     *
     * Verifies the 8-byte `"VC64CLIP"` magic, format version `2`, `3`, `4`, or `5`, exact byte length,
     * 64-bit overflow-checked selection spans, `1 <= tw, th <= 32` tile geometry, Arbitrary tile
     * composition bounds, and `& 0x0FU` 4-bit C64 Color RAM masking before returning a `ClipboardPayload`.
     *
     * @param rawData Raw MIME payload retrieved from `QClipboard`.
     * @return Validated `ClipboardPayload` on success, or a structured `ErrorCode` on any format/bounds violation.
     */
    [[nodiscard]] static vchar64::Result<ClipboardPayload> deserialize(const QByteArray& rawData);

    /**
     * @brief Extracts a self-contained `ClipboardPayload` from `state` for `copyRange`.
     *
     * For `CHARS` and `TILES`, also captures `tileScreenColors` when `state.isBitmapMode()`,
     * and for `CHARS` captures `charColors` (plus `charScreenColors` in Bitmap modes) when
     * `FOREGROUND_COLOR_PER_CHAR_DEF` or non-default per-char colors exist, and `charMaterials`
     * when non-default materials exist. For `MAP` selections, packs the selected rectangle into
     * a tight `blockSize * count` row-major subgrid (`offset = 0`, `skip = 0`) so cross-document
     * pastes into maps of different widths use clean destination-stride addressing. Populates
     * `mapColors` (and `mapScreenColors` in Bitmap modes) only when
     * `state.getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR`,
     * leaving them empty in `GLOBAL`, `PER_TILE`, and `PER_CHAR_DEF` modes.
     */
    [[nodiscard]] static ClipboardPayload fromStateSelection(
        const State& state,
        const State::CopyRange& copyRange);
};

namespace vchar64 {
using ::ClipboardCodec;
using ::ClipboardPayload;
} // namespace vchar64
