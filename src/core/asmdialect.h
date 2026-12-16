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

#ifndef VCHAR64_CORE_ASMDIALECT_H_
#define VCHAR64_CORE_ASMDIALECT_H_

// 6502 assembler dialect presets, map export orderings, and 6502-friendly RLE
// compression helpers.

#include <cstddef>
#include <cstdint>
#include <vector>

#include <QSize>
#include <QString>

namespace vchar64 {

// Supported 6502 assembler syntax presets for ASM exports.
enum class AsmDialect : uint8_t {
    // 64tass (default): `.byte`/`.word`, `NAME = val`, `label`, `;` comments.
    k64tass = 0,
    // KickAssembler: `.byte`/`.word`, `.const NAME = val`, `label:`, `//` comments.
    kKickAssembler = 1,
    // cc65/ca65: `.byte`/`.word`, `NAME = val`, `label:`, `;` comments.
    kCa65 = 2,
    // ACME: `!byte`/`!word`, `NAME = val`, `label`, `;` comments.
    kAcme = 3,
    // DASM: `    dc.b`/`    dc.w`, `NAME = val`, `label:`, `;` comments.
    kDasm = 4,
};

// Cell serialization order for exported tile and color maps.
enum class MapExportOrder : uint8_t {
    // Standard left-to-right, top-to-bottom row-major order.
    kRowMajor = 0,
    // Top-to-bottom, left-to-right column-major order for horizontal scrollers.
    kColumnMajor = 1,
    // Grouped sequentially by Flexi-Grid rooms, each serialized row-major.
    kRoomSliced = 2,
};

// Formatting rules for a single 6502 assembler dialect.
struct AsmDialectSpec {
    const char* cliName = "64tass";
    const char* displayName = "64tass";
    const char* commentPrefix = "; ";
    const char* byteDirective = ".byte ";
    const char* wordDirective = ".word ";
    const char* constPrefix = "";
    bool labelColon = false;
};

// Returns the static syntax descriptor for `dialect`, falling back to `k64tass`.
[[nodiscard]] const AsmDialectSpec& GetAsmDialectSpec(AsmDialect dialect) noexcept;

// Parses a case-insensitive CLI dialect name (`64tass`, `kickasm`, `ca65`,
// `acme`, or `dasm`) into `outDialect`.
[[nodiscard]] bool ParseAsmDialectName(const QString& name, AsmDialect* outDialect) noexcept;

// Parses a case-insensitive CLI map order name (`row-major`, `column-major`,
// or `room-sliced`) into `outOrder`.
[[nodiscard]] bool ParseMapExportOrderName(const QString& name, MapExportOrder* outOrder) noexcept;

// Formats a hexadecimal constant assignment (`NAME = $XX` or
// `.const NAME = $XX`) for `dialect`.
[[nodiscard]] QString FormatAsmHexConst(AsmDialect dialect, const QString& name, uint32_t value, int hexDigits = 2);

// Formats a decimal constant assignment (`NAME = 256` or `.const NAME = 256`)
// for `dialect`.
[[nodiscard]] QString FormatAsmDecConst(AsmDialect dialect, const QString& name, size_t value);

// Formats a symbol label (`label:` or `label`) for `dialect`.
[[nodiscard]] QString FormatAsmLabel(AsmDialect dialect, const QString& label);

// Reorders a flat row-major map buffer (`mapSize.width() * mapSize.height()`)
// according to `order` and Flexi-Grid `roomSize`. When `order == kRoomSliced`
// and `roomSize` is invalid (<= 0), falls back to `kRowMajor`. Edge rooms on
// non-multiple maps include only the valid remaining cells.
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

    std::vector<CellT> reordered_cells;
    reordered_cells.reserve(rowMajor.size());

    if (order == MapExportOrder::kColumnMajor) {
        for (int column = 0; column < width; ++column) {
            for (int row = 0; row < height; ++row) {
                reordered_cells.push_back(
                    rowMajor[static_cast<size_t>(row) * static_cast<size_t>(width) + static_cast<size_t>(column)]);
            }
        }
        return reordered_cells;
    }

    // For kRoomSliced, iterate rooms left-to-right, top-to-bottom; each room is
    // serialized in row-major order.
    const int room_width = roomSize.width();
    const int room_height = roomSize.height();
    if (room_width <= 0 || room_height <= 0) {
        return rowMajor;
    }

    for (int room_top = 0; room_top < height; room_top += room_height) {
        const int room_bottom = (room_top + room_height < height) ? (room_top + room_height) : height;
        for (int room_left = 0; room_left < width; room_left += room_width) {
            const int room_right = (room_left + room_width < width) ? (room_left + room_width) : width;
            for (int row = room_top; row < room_bottom; ++row) {
                const size_t row_base = static_cast<size_t>(row) * static_cast<size_t>(width);
                for (int column = room_left; column < room_right; ++column) {
                    reordered_cells.push_back(rowMajor[row_base + static_cast<size_t>(column)]);
                }
            }
        }
    }
    return reordered_cells;
}

// Compresses `input` using a compact 6502-friendly signed-header RLE stream.
// Wire format (decodes in ~20 bytes of 6502 assembly with BPL/BMI/BEQ):
// - 0x00: end-of-stream sentinel.
// - 0x01..0x7F (n = hdr): followed by n literal bytes.
// - 0x81..0xFF (n = 256 - hdr, i.e., 1..127): followed by 1 byte repeated n times.
[[nodiscard]] std::vector<uint8_t> EncodeRle(const uint8_t* input, size_t size);
[[nodiscard]] std::vector<uint8_t> EncodeRle(const std::vector<uint8_t>& input);

// Decodes a byte stream produced by `EncodeRle()`, rejecting truncated or
// malformed input and outputs exceeding `maxOutputBytes`.
[[nodiscard]] bool DecodeRle(
    const uint8_t* input,
    size_t size,
    std::vector<uint8_t>* outDecoded,
    size_t maxOutputBytes = 4U * 1024U * 1024U);

} // namespace vchar64

#endif // VCHAR64_CORE_ASMDIALECT_H_
