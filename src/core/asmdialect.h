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

/**
 * @file asmdialect.h
 * @brief 6502 assembler dialect presets, map export orderings, and 6502-friendly RLE (`vchar64_core`).
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include <QSize>
#include <QString>

namespace vchar64 {

/** @brief Supported 6502 assembler syntax presets for ASM exports. */
enum class AsmDialect : uint8_t {
    kDefault = 0, /**< Generic `.byte`/`.word`, `NAME = val`, `label:`, `;` comments. */
    kKickAssembler = 1, /**< KickAssembler: `.byte`/`.word`, `.const NAME = val`, `label:`, `//` comments. */
    kCa65 = 2, /**< cc65/ca65: `.byte`/`.word`, `NAME = val`, `label:`, `;` comments. */
    kAcme = 3, /**< ACME: `!byte`/`!word`, `NAME = val`, `label`, `;` comments. */
    k64tass = 4, /**< 64tass: `.byte`/`.word`, `NAME = val`, `label`, `;` comments. */
    kDasm = 5, /**< DASM: `    dc.b`/`    dc.w`, `NAME = val`, `label:`, `;` comments. */
};

/** @brief Cell serialization order for exported tile/color maps. */
enum class MapExportOrder : uint8_t {
    kRowMajor = 0, /**< Standard left-to-right, top-to-bottom row-major order. */
    kColumnMajor = 1, /**< Top-to-bottom, left-to-right column-major order for horizontal scrollers. */
    kRoomSliced = 2, /**< Grouped sequentially by Flexi-Grid rooms (each room serialized row-major). */
};

/** @brief Formatting rules for a single 6502 assembler dialect. */
struct AsmDialectSpec {
    const char* cliName = "default";
    const char* displayName = "Default (ca65 / Generic)";
    const char* commentPrefix = "; ";
    const char* byteDirective = ".byte ";
    const char* wordDirective = ".word ";
    const char* constPrefix = "";
    bool labelColon = true;
};

/** @brief Returns the static syntax descriptor for `dialect` (falls back to `kDefault`). */
[[nodiscard]] const AsmDialectSpec& GetAsmDialectSpec(AsmDialect dialect) noexcept;

/** @brief Parses a case-insensitive CLI dialect name (`default`, `kickasm`, `ca65`, `acme`, `64tass`, `dasm`). */
[[nodiscard]] bool ParseAsmDialectName(const QString& name, AsmDialect* outDialect) noexcept;

/** @brief Parses a case-insensitive CLI map order name (`row-major`, `column-major`, `room-sliced`). */
[[nodiscard]] bool ParseMapExportOrderName(const QString& name, MapExportOrder* outOrder) noexcept;

/** @brief Formats a constant assignment (`NAME = $XX` or `.const NAME = $XX`) for `dialect`. */
[[nodiscard]] QString FormatAsmHexConst(AsmDialect dialect, const QString& name, uint32_t value, int hexDigits = 2);

/** @brief Formats a decimal constant assignment (`NAME = 256` or `.const NAME = 256`) for `dialect`. */
[[nodiscard]] QString FormatAsmDecConst(AsmDialect dialect, const QString& name, size_t value);

/** @brief Formats a symbol label (`label:` or `label`) for `dialect`. */
[[nodiscard]] QString FormatAsmLabel(AsmDialect dialect, const QString& label);

/**
 * @brief Reorders a flat row-major map buffer (`mapSize.width() * mapSize.height()`)
 *        according to `order` and Flexi-Grid `roomSize`.
 *
 * When `order == kRoomSliced` and `roomSize` is invalid (`<= 0`), falls back to `kRowMajor`.
 * Edge rooms on non-multiple maps include only the valid remaining cells.
 */
template <typename CellT>
[[nodiscard]] std::vector<CellT> ReorderMapCells(
    const std::vector<CellT>& rowMajor,
    const QSize& mapSize,
    MapExportOrder order,
    const QSize& roomSize)
{
    const int width = mapSize.width();
    const int height = mapSize.height();
    if (width <= 0 || height <= 0
        || rowMajor.size() != static_cast<size_t>(width) * static_cast<size_t>(height)) {
        return rowMajor;
    }

    if (order == MapExportOrder::kRowMajor) {
        return rowMajor;
    }

    std::vector<CellT> out;
    out.reserve(rowMajor.size());

    if (order == MapExportOrder::kColumnMajor) {
        for (int x = 0; x < width; ++x) {
            for (int y = 0; y < height; ++y) {
                out.push_back(rowMajor[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)]);
            }
        }
        return out;
    }

    // kRoomSliced: iterate rooms left-to-right, top-to-bottom; each room is row-major.
    const int room_w = roomSize.width();
    const int room_h = roomSize.height();
    if (room_w <= 0 || room_h <= 0) {
        return rowMajor;
    }

    for (int ry = 0; ry < height; ry += room_h) {
        const int y_end = (ry + room_h < height) ? (ry + room_h) : height;
        for (int rx = 0; rx < width; rx += room_w) {
            const int x_end = (rx + room_w < width) ? (rx + room_w) : width;
            for (int y = ry; y < y_end; ++y) {
                const size_t row_base = static_cast<size_t>(y) * static_cast<size_t>(width);
                for (int x = rx; x < x_end; ++x) {
                    out.push_back(rowMajor[row_base + static_cast<size_t>(x)]);
                }
            }
        }
    }
    return out;
}

/**
 * @brief Compresses `input` using a compact 6502-friendly signed-header RLE stream.
 *
 * Wire format (decodes in ~20 bytes of 6502 assembly with `BPL` / `BMI` / `BEQ`):
 * - `0x00`: end-of-stream sentinel.
 * - `0x01..0x7F` (`n = hdr`): followed by `n` literal bytes.
 * - `0x81..0xFF` (`n = 256 - hdr`, i.e. `1..127`): followed by 1 byte repeated `n` times.
 */
[[nodiscard]] std::vector<uint8_t> EncodeRle(const uint8_t* input, size_t size);
[[nodiscard]] std::vector<uint8_t> EncodeRle(const std::vector<uint8_t>& input);

/**
 * @brief Decodes a byte stream produced by `EncodeRle()`, rejecting truncated/malformed input
 *        or outputs exceeding `maxOutputBytes`.
 */
[[nodiscard]] bool DecodeRle(
    const uint8_t* input,
    size_t size,
    std::vector<uint8_t>* outDecoded,
    size_t maxOutputBytes = 4U * 1024U * 1024U);

} // namespace vchar64
