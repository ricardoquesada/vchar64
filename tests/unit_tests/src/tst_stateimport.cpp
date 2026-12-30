/****************************************************************************
Copyright 2016-2026 Ricardo Quesada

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

// Headless QTest suite verifying StateImport golden corpora and adversarial
// binary hardening.
//
// Validates lossless round-tripping across all 17 .vchar64proj repository
// fixtures, CharPad .ctm v4-v9 streams, Koala .koa/.kla bitmaps (10002 and
// 10003 bytes), and raw .bin/.prg dumps, plus regression defenses against CTM
// v5 num_tiles == 65535 heap overflows, num_chars > 256 stream misalignment,
// CTM v6-v9 $DA $Bn block-marker/Bitmap-mode/tile-name hardening, and unmasked
// 0xFF color nibbles.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#include <QBuffer>
#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QIODevice>
#include <QObject>
#include <QPoint>
#include <QSize>
#include <QString>
#include <QTemporaryDir>
#include <QUndoStack>
#include <QtEndian>
#include <QtGlobal>
#include <QtTest>

#include "core/animation.h"
#include "core/documentimagerenderer.h"
#include "core/entitylayer.h"
#include "core/result.h"
#include "palette.h"
#include "state.h"
#include "stateexport.h"
#include "stateimport.h"
#include "test_helpers.h"

namespace {

using ::vchar64::test::SourcePath;

// Sequential (non-seekable) QIODevice backed by an in-memory QByteArray used
// to exercise streaming EOF paths where total size is unknown up front.
class SequentialBufferDevice final : public QIODevice {
public:
    explicit SequentialBufferDevice(QByteArray data)
        : data_(std::move(data))
    {
    }

    bool isSequential() const override { return true; }
    qint64 bytesAvailable() const override
    {
        return (data_.size() - offset_) + QIODevice::bytesAvailable();
    }

protected:
    qint64 readData(char* dest, qint64 max_length) override
    {
        const qint64 available_bytes = data_.size() - offset_;
        if (available_bytes <= 0 || max_length <= 0) {
            return 0;
        }
        const qint64 bytes_to_read = std::min(available_bytes, max_length);
        std::memcpy(dest, data_.constData() + offset_, static_cast<size_t>(bytes_to_read));
        offset_ += bytes_to_read;
        return bytes_to_read;
    }

    qint64 writeData(const char*, qint64) override { return -1; }

private:
    QByteArray data_;
    qsizetype offset_ = 0;
};

// Random-access QIODevice backed by a QByteArray that counts exact bytes read so
// pre-allocation rejection tests stay deterministic regardless of CI CPU jitter.
class CountingBufferDevice final : public QIODevice {
public:
    explicit CountingBufferDevice(const QByteArray& data)
        : data_(data)
    {
    }

    bool isSequential() const override { return false; }
    qint64 size() const override { return data_.size(); }
    [[nodiscard]] qint64 bytes_read() const noexcept { return bytes_read_; }

protected:
    qint64 readData(char* dest, qint64 max_length) override
    {
        const qint64 current_pos = pos();
        if (current_pos >= data_.size() || max_length <= 0) {
            return 0;
        }
        const qint64 bytes_to_read = std::min(data_.size() - current_pos, max_length);
        std::memcpy(dest, data_.constData() + current_pos, static_cast<size_t>(bytes_to_read));
        bytes_read_ += bytes_to_read;
        return bytes_to_read;
    }

    qint64 writeData(const char*, qint64) override { return -1; }

private:
    QByteArray data_;
    qint64 bytes_read_ = 0;
};

// Builds and returns a synthetic CharPad CTM v4 binary stream with the given
// header parameters and fill bytes for charset, attribute, and map payloads.
[[nodiscard]] QByteArray BuildSyntheticCtm4(
    uint8_t expanded,
    uint8_t color_mode,
    uint8_t vic_res,
    const std::array<uint8_t, 4>& colors,
    uint16_t num_chars_minus_one,
    uint8_t num_tiles_minus_one,
    uint8_t tile_width,
    uint8_t tile_height,
    uint16_t map_width,
    uint16_t map_height,
    uint8_t first_256_char_fill,
    uint8_t excess_char_fill,
    uint8_t attribute_fill,
    uint8_t map_fill)
{
    StateImport::CTMHeader4 header { };
    std::memcpy(header.id, "CTM", 3);
    header.version = 4U;
    for (size_t i = 0; i < 4U; ++i) {
        header.colors[i] = colors[i];
    }
    header.color_mode = color_mode;
    header.vic_res = vic_res;
    header.num_chars = qToLittleEndian<quint16>(num_chars_minus_one);
    header.num_tiles = num_tiles_minus_one;
    header.tile_width = tile_width;
    header.tile_height = tile_height;
    header.map_width = qToLittleEndian<quint16>(map_width);
    header.map_height = qToLittleEndian<quint16>(map_height);
    header.expanded = expanded;

    QByteArray output;
    output.append(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));

    const int num_chars = static_cast<int>(num_chars_minus_one) + 1;
    const int num_tiles = static_cast<int>(num_tiles_minus_one) + 1;
    const int stored_chars = std::min(num_chars, 256);
    output.append(stored_chars * 8, static_cast<char>(first_256_char_fill));
    if (num_chars > stored_chars) {
        output.append((num_chars - stored_chars) * 8, static_cast<char>(excess_char_fill));
    }

    // Char attributes (num_chars bytes).
    output.append(num_chars, static_cast<char>(attribute_fill));

    // Cell attributes (num_tiles * tile_width * tile_height bytes).
    const int cell_attributes = num_tiles * static_cast<int>(tile_width) * static_cast<int>(tile_height);
    if (cell_attributes > 0) {
        output.append(cell_attributes, static_cast<char>(0x77U));
    }

    // In color_mode == 1, CTM v4 includes an additional per-tile attribute block (num_tiles bytes).
    if (color_mode == 1U) {
        output.append(num_tiles, static_cast<char>(attribute_fill));
    }

    const int map_cells = static_cast<int>(map_width) * static_cast<int>(map_height);
    if (map_cells > 0) {
        output.append(map_cells, static_cast<char>(map_fill));
    }
    return output;
}

// Builds and returns a synthetic CharPad CTM v5 binary stream with the given
// header parameters, fill bytes, and 16-bit little-endian map cells.
[[nodiscard]] QByteArray BuildSyntheticCtm5(
    uint8_t flags,
    uint8_t color_mode,
    const std::array<uint8_t, 4>& colors,
    uint16_t num_chars_minus_one,
    uint16_t num_tiles_minus_one,
    uint8_t tile_width,
    uint8_t tile_height,
    uint16_t map_width,
    uint16_t map_height,
    uint8_t first_256_char_fill,
    uint8_t excess_char_fill,
    uint8_t attribute_fill,
    const std::vector<uint16_t>& map_cells)
{
    StateImport::CTMHeader5 header { };
    std::memcpy(header.id, "CTM", 3);
    header.version = 5U;
    for (size_t i = 0; i < 4U; ++i) {
        header.colors[i] = colors[i];
    }
    header.color_mode = color_mode;
    header.flags = flags;
    header.num_chars = qToLittleEndian<quint16>(num_chars_minus_one);
    header.num_tiles = qToLittleEndian<quint16>(num_tiles_minus_one);
    header.tile_width = tile_width;
    header.tile_height = tile_height;
    header.map_width = qToLittleEndian<quint16>(map_width);
    header.map_height = qToLittleEndian<quint16>(map_height);

    QByteArray output;
    output.append(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));

    const int num_chars = static_cast<int>(num_chars_minus_one) + 1;
    const int num_tiles = static_cast<int>(num_tiles_minus_one) + 1;
    const int stored_chars = std::min(num_chars, 256);
    output.append(stored_chars * 8, static_cast<char>(first_256_char_fill));
    if (num_chars > stored_chars) {
        output.append((num_chars - stored_chars) * 8, static_cast<char>(excess_char_fill));
    }

    // Char attributes block (num_chars bytes) is always present in CTM v5.
    output.append(num_chars, static_cast<char>(attribute_fill));

    // In color_mode == 1, CTM v5 follows char attributes with num_tiles per-tile color bytes.
    if (color_mode == 1U) {
        output.append(num_tiles, static_cast<char>(attribute_fill));
    }

    for (const uint16_t cell : map_cells) {
        uint8_t le_bytes[2] { };
        qToLittleEndian<quint16>(cell, le_bytes);
        output.append(reinterpret_cast<const char*>(le_bytes), 2);
    }

    return output;
}

// Constructs and returns a little-endian encoded VChar64V5ExtHeader.
[[nodiscard]] StateImport::VChar64V5ExtHeader MakeV5ExtHeader(
    uint8_t tile_layout_mode,
    uint8_t map_cell_width,
    uint16_t num_tiles,
    uint16_t colors_count,
    uint16_t address_tiles = 0x4800U,
    uint8_t map_export_width = 0U)
{
    StateImport::VChar64V5ExtHeader ext_header { };
    ext_header.tile_layout_mode = tile_layout_mode;
    ext_header.map_cell_width = map_cell_width;
    ext_header.num_tiles = qToLittleEndian<quint16>(num_tiles);
    ext_header.colors_count = qToLittleEndian<quint16>(colors_count);
    ext_header.address_tiles = qToLittleEndian<quint16>(address_tiles);
    ext_header.map_export_width = map_export_width;
    return ext_header;
}

// Appends a serialized 16-byte VChar64V5ExtHeader to `output`.
void AppendV5ExtHeader(
    QByteArray& output,
    uint8_t tile_layout_mode,
    uint8_t map_cell_width,
    uint16_t num_tiles,
    uint16_t colors_count,
    uint16_t address_tiles = 0x4800U,
    uint8_t map_export_width = 0U)
{
    const StateImport::VChar64V5ExtHeader ext_header = MakeV5ExtHeader(
        tile_layout_mode,
        map_cell_width,
        num_tiles,
        colors_count,
        address_tiles,
        map_export_width);
    output.append(reinterpret_cast<const char*>(&ext_header), static_cast<qsizetype>(sizeof(ext_header)));
}

// Appends `value` as a 2-byte little-endian integer to `output`.
void AppendCtm9Le16(QByteArray& output, uint16_t value)
{
    std::array<uint8_t, 2> raw { };
    qToLittleEndian<quint16>(value, raw.data());
    output.append(reinterpret_cast<const char*>(raw.data()), 2);
}

// Appends a CTM v6..v9 block marker ($DA, $B0 | next_block_index) to `output`
// and increments `next_block_index`.
void AppendCtm9BlockMarker(QByteArray& output, uint8_t& next_block_index)
{
    output.append(static_cast<char>(0xDAU));
    output.append(static_cast<char>(static_cast<uint8_t>(0xB0U | next_block_index)));
    ++next_block_index;
}

// Shared block-framed payload inputs across CharPad CTM v6, v7, v8, and v9.
struct SyntheticCtmBlockPayloadOptions {
    uint8_t color_method = 0U;
    bool has_tile_system = false;
    uint16_t num_chars = 16U;
    std::vector<uint8_t> charset_bytes;
    uint16_t num_tiles = 4U;
    uint8_t tile_width = 2U;
    uint8_t tile_height = 2U;
    std::vector<uint16_t> tile_data;
    std::vector<uint8_t> tile_colors;
    std::vector<uint8_t> tile_tags;
    std::vector<QByteArray> tile_names;
    uint16_t map_width = 4U;
    uint16_t map_height = 2U;
    std::vector<uint16_t> map_cells;
};

// Shared payload inputs for CTM v6 and v7 (combined CHARATTS block).
struct SyntheticCtm67OptionsBase : SyntheticCtmBlockPayloadOptions {
    uint8_t char_color = 14U;
    std::vector<uint8_t> char_attribs;
};

// Shared payload inputs for CharPad Pro CTM v8 and v9 (separate CHARMATRS and
// display-mode-strided colour blocks).
struct SyntheticCtm89OptionsBase : SyntheticCtmBlockPayloadOptions {
    uint8_t display_mode = 0U;
    std::array<uint8_t, 4> bg_colors { 0U, 1U, 2U, 3U };
    std::array<uint8_t, 3> proj_colors { 14U, 0U, 0U };
    std::vector<uint8_t> char_materials;
    std::vector<uint8_t> char_colors;
};

// Appends Block 0 (Charset data) to `output` and advances `block_index`.
void AppendSyntheticCtmCharsetBlock(
    QByteArray& output,
    uint8_t& block_index,
    const SyntheticCtmBlockPayloadOptions& options)
{
    AppendCtm9BlockMarker(output, block_index);
    AppendCtm9Le16(output, static_cast<uint16_t>(options.num_chars - 1U));
    const size_t expected_charset_bytes = static_cast<size_t>(options.num_chars) * 8U;
    if (options.charset_bytes.size() == expected_charset_bytes) {
        output.append(
            reinterpret_cast<const char*>(options.charset_bytes.data()),
            static_cast<qsizetype>(options.charset_bytes.size()));
    } else {
        output.append(static_cast<qsizetype>(expected_charset_bytes), static_cast<char>(0xAAU));
    }
}

// Appends the optional Tile System blocks (tile data, optional per-tile
// colours strided by `color_stride`, tile tags, and NUL-terminated tile names)
// followed by the final Map data block to `output`.
void AppendSyntheticCtmTileSystemAndMapBlocks(
    QByteArray& output,
    uint8_t& block_index,
    const SyntheticCtmBlockPayloadOptions& options,
    size_t color_stride)
{
    if (options.has_tile_system) {
        // Tile data.
        AppendCtm9BlockMarker(output, block_index);
        AppendCtm9Le16(output, static_cast<uint16_t>(options.num_tiles - 1U));
        output.append(static_cast<char>(options.tile_width));
        output.append(static_cast<char>(options.tile_height));
        const size_t total_tile_cells = static_cast<size_t>(options.num_tiles)
            * static_cast<size_t>(options.tile_width)
            * static_cast<size_t>(options.tile_height);
        if (options.tile_data.size() == total_tile_cells) {
            for (const uint16_t cell : options.tile_data) {
                AppendCtm9Le16(output, cell);
            }
        } else {
            for (size_t cell_index = 0U; cell_index < total_tile_cells; ++cell_index) {
                AppendCtm9Le16(output, static_cast<uint16_t>(cell_index % options.num_chars));
            }
        }

        // Optional tile colours (color_method == 1).
        if (options.color_method == 1U) {
            AppendCtm9BlockMarker(output, block_index);
            const size_t expected_tile_color_bytes = static_cast<size_t>(options.num_tiles) * color_stride;
            if (options.tile_colors.size() == expected_tile_color_bytes) {
                output.append(
                    reinterpret_cast<const char*>(options.tile_colors.data()),
                    static_cast<qsizetype>(options.tile_colors.size()));
            } else {
                output.append(static_cast<qsizetype>(expected_tile_color_bytes), static_cast<char>(0x07U));
            }
        }

        // Tile tags.
        AppendCtm9BlockMarker(output, block_index);
        if (options.tile_tags.size() == static_cast<size_t>(options.num_tiles)) {
            output.append(
                reinterpret_cast<const char*>(options.tile_tags.data()),
                static_cast<qsizetype>(options.tile_tags.size()));
        } else {
            output.append(static_cast<qsizetype>(options.num_tiles), static_cast<char>(0x00U));
        }

        // Tile names (NUL-terminated ASCII).
        AppendCtm9BlockMarker(output, block_index);
        for (uint16_t tile_index = 0U; tile_index < options.num_tiles; ++tile_index) {
            if (static_cast<size_t>(tile_index) < options.tile_names.size()) {
                output.append(options.tile_names[static_cast<size_t>(tile_index)]);
            }
            output.append('\0');
        }
    }

    // Final Block: Map data.
    AppendCtm9BlockMarker(output, block_index);
    AppendCtm9Le16(output, options.map_width);
    AppendCtm9Le16(output, options.map_height);
    const size_t total_map_cells = static_cast<size_t>(options.map_width)
        * static_cast<size_t>(options.map_height);
    if (options.map_cells.size() == total_map_cells) {
        for (const uint16_t cell : options.map_cells) {
            AppendCtm9Le16(output, cell);
        }
    } else {
        for (size_t cell_index = 0U; cell_index < total_map_cells; ++cell_index) {
            AppendCtm9Le16(output, 0U);
        }
    }
}

// Appends the block-framed payload shared by CTM v6 and CTM v7:
// Block 0 charset, Block 1 combined CHARATTS, optional Tile System blocks,
// and final Map data block.
void AppendSyntheticCtm67Blocks(
    QByteArray& output,
    const SyntheticCtm67OptionsBase& options)
{
    uint8_t block_index = 0U;
    AppendSyntheticCtmCharsetBlock(output, block_index, options);

    // Block 1: Combined CHARATTS (MMMMCCCC: high = material, low = colour).
    AppendCtm9BlockMarker(output, block_index);
    if (options.char_attribs.size() == static_cast<size_t>(options.num_chars)) {
        output.append(
            reinterpret_cast<const char*>(options.char_attribs.data()),
            static_cast<qsizetype>(options.char_attribs.size()));
    } else {
        output.append(static_cast<qsizetype>(options.num_chars), static_cast<char>(0x05U));
    }

    AppendSyntheticCtmTileSystemAndMapBlocks(output, block_index, options, /*color_stride=*/1U);
}

// Appends the block-framed payload shared by CTM v8 and CTM v9:
// Block 0 charset, Block 1 CHARMATRS, optional per-char colour block,
// optional Tile System blocks, and final Map data block.
void AppendSyntheticCtm89Blocks(
    QByteArray& output,
    const SyntheticCtm89OptionsBase& options)
{
    uint8_t block_index = 0U;
    AppendSyntheticCtmCharsetBlock(output, block_index, options);

    // Block 1: Charset materials (low nybble = material 0-15).
    AppendCtm9BlockMarker(output, block_index);
    if (options.char_materials.size() == static_cast<size_t>(options.num_chars)) {
        output.append(
            reinterpret_cast<const char*>(options.char_materials.data()),
            static_cast<qsizetype>(options.char_materials.size()));
    } else {
        output.append(static_cast<qsizetype>(options.num_chars), static_cast<char>(0x00U));
    }

    // Optional Block: Charset colours (color_method == 2).
    const size_t color_stride = (options.display_mode == 3U) ? 2U : ((options.display_mode == 4U) ? 3U : 1U);
    if (options.color_method == 2U) {
        AppendCtm9BlockMarker(output, block_index);
        const size_t expected_char_color_bytes = static_cast<size_t>(options.num_chars) * color_stride;
        if (options.char_colors.size() == expected_char_color_bytes) {
            output.append(
                reinterpret_cast<const char*>(options.char_colors.data()),
                static_cast<qsizetype>(options.char_colors.size()));
        } else {
            output.append(static_cast<qsizetype>(expected_char_color_bytes), static_cast<char>(0x05U));
        }
    }

    AppendSyntheticCtmTileSystemAndMapBlocks(output, block_index, options, color_stride);
}

// Configurable inputs for BuildSyntheticCtm6().
struct SyntheticCtm6Options : SyntheticCtm67OptionsBase {
    bool is_multicolor = false;
    std::array<uint8_t, 3> bg_colors { 0U, 1U, 2U };
};

// Builds and returns a synthetic block-framed CharPad CTM v6 binary stream.
[[nodiscard]] QByteArray BuildSyntheticCtm6(const SyntheticCtm6Options& options)
{
    StateImport::CTMHeader6 header { };
    std::memcpy(header.id, "CTM", 3);
    header.version = 6U;
    for (size_t color_index = 0U; color_index < 3U; ++color_index) {
        header.bg_colors[color_index] = options.bg_colors[color_index];
    }
    header.char_color = options.char_color;
    header.color_method = options.color_method;
    header.flags = static_cast<uint8_t>(
        (options.is_multicolor ? 0x01U : 0x00U) | (options.has_tile_system ? 0x02U : 0x00U));

    QByteArray output(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
    AppendSyntheticCtm67Blocks(output, options);
    return output;
}

// Configurable inputs for BuildSyntheticCtm7().
struct SyntheticCtm7Options : SyntheticCtm67OptionsBase {
    uint8_t display_mode = 0U;
    std::array<uint8_t, 4> bg_colors { 0U, 1U, 2U, 3U };
};

// Builds and returns a synthetic block-framed CharPad CTM v7 binary stream.
[[nodiscard]] QByteArray BuildSyntheticCtm7(const SyntheticCtm7Options& options)
{
    StateImport::CTMHeader7 header { };
    std::memcpy(header.id, "CTM", 3);
    header.version = 7U;
    for (size_t color_index = 0U; color_index < 4U; ++color_index) {
        header.bg_colors[color_index] = options.bg_colors[color_index];
    }
    header.char_color = options.char_color;
    header.color_method = options.color_method;
    header.display_mode = options.display_mode;
    header.flags = options.has_tile_system ? 0x01U : 0x00U;

    QByteArray output(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
    AppendSyntheticCtm67Blocks(output, options);
    return output;
}

// Configurable inputs for BuildSyntheticCtm8() (supports version 8 and 82).
struct SyntheticCtm8Options : SyntheticCtm89OptionsBase {
    uint8_t version = 8U;
};

// Builds and returns a synthetic block-framed CharPad Pro CTM v8 binary stream.
[[nodiscard]] QByteArray BuildSyntheticCtm8(const SyntheticCtm8Options& options)
{
    StateImport::CTMHeader8 header { };
    std::memcpy(header.id, "CTM", 3);
    header.version = options.version;
    header.display_mode = options.display_mode;
    header.color_method = options.color_method;
    header.flags = options.has_tile_system ? 0x01U : 0x00U;
    for (size_t color_index = 0U; color_index < 4U; ++color_index) {
        header.bg_colors[color_index] = options.bg_colors[color_index];
    }
    for (size_t color_index = 0U; color_index < 3U; ++color_index) {
        header.proj_colors[color_index] = options.proj_colors[color_index];
    }

    QByteArray output(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
    AppendSyntheticCtm89Blocks(output, options);
    return output;
}

// Configurable inputs for BuildSyntheticCtm9().
struct SyntheticCtm9Options : SyntheticCtm89OptionsBase {
    uint8_t keymap = 0U;
};

// Builds and returns a synthetic block-framed CharPad Pro CTM v9 binary stream
// configured by `options`.
[[nodiscard]] QByteArray BuildSyntheticCtm9(const SyntheticCtm9Options& options)
{
    StateImport::CTMHeader9 header { };
    std::memcpy(header.id, "CTM", 3);
    header.version = 9U;
    header.display_mode = options.display_mode;
    header.color_method = options.color_method;
    header.keymap_and_flags = static_cast<uint8_t>(
        ((options.keymap & 0x0FU) << 4U) | (options.has_tile_system ? 0x01U : 0x00U));
    for (size_t color_index = 0U; color_index < 4U; ++color_index) {
        header.bg_colors[color_index] = options.bg_colors[color_index];
    }
    for (size_t color_index = 0U; color_index < 3U; ++color_index) {
        header.proj_colors[color_index] = options.proj_colors[color_index];
    }

    QByteArray output(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
    AppendSyntheticCtm89Blocks(output, options);
    return output;
}

// Seeds `state` with a deterministic Arbitrary 2x2 layout and 4x3 map so
// adversarial rejection tests can verify transactional state isolation.
// Returns true when both mutations succeed.
[[nodiscard]] bool SeedIsolationState(State& state)
{
    return state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 10 })
        && state.replaceMap(QSize(4, 3), State::MapBuffer(12U, uint16_t { 7U }));
}

// Returns an empty string when `state` still matches the sentinel established
// by SeedIsolationState(), or a human-readable diagnostic describing the first
// mismatch.
[[nodiscard]] QString DescribeIsolationStateMismatch(const State& state)
{
    if (!state.isArbitraryTileLayout()) {
        return QStringLiteral("Expected seeded Arbitrary tile layout to remain intact");
    }
    if (state.maxTiles() != 10) {
        return QStringLiteral("Expected seeded maxTiles == 10, got %1").arg(state.maxTiles());
    }
    if (state.mapSize() != QSize(4, 3)) {
        return QStringLiteral("Expected seeded mapSize 4x3, got %1x%2")
            .arg(state.mapSize().width())
            .arg(state.mapSize().height());
    }
    const State::MapBuffer expected_map(12U, uint16_t { 7U });
    if (state.map() != expected_map) {
        return QStringLiteral("Expected seeded map buffer contents to remain unchanged");
    }
    return { };
}

} // namespace

class StateImportTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();

    // A. Real Repository Golden Corpus
    void testGoldenVChar64ExamplesCorpus();
    void testGoldenCtmV4AndV5Corpus();
    void testGoldenKoala10002And10003Corpus();
    void testGoldenRawBinAndPrgCorpus();

    // B. Adversarial Malformed Binary Corpus
    void testCtm4AndCtm5NumChars4096StreamAlignment();
    void testCtm5NumTiles65535HeapOverflowRegression();
    void testCtm4ZeroTileDimensionsAndEndianness();
    void testCtm5ZeroTileWidthClampAndMapCellOver255Warning();
    void testColorNibbleMasking0xFFAcrossAllImporters();
    void testVChar64InvalidHeadersAndMapDimensionOverflow();
    void testVChar64ColorModeAndVersionBoundaryRejections();
    void testVChar64V4EcmImportAndValidation();
    void testVChar64V5MultiMapImportHiResMulticolorAndEcm();
    void testVChar64V5PerCharImportAndNonDestructiveColorMaps();
    void testVChar64V5ErrorHandlingOomBombAndTruncation();
    void testVChar64V5ColorTailOomAndTruncation();
    void testLoadingSingleMapFormatResetsMultiMapState();
    void testKoalaBoundaryLengthsRejection();
    void testCtm5UnexpandedColorMode2AndClampWarnings();
    void testVChar64V5ArbitraryRoundTripAndLegacyIsolation();
    void testVChar64V5ExtHeaderAdversarialRejection();
    void testVChar64V6BitmapImportValidationAndAdversarialRejection();
    void testCtm4AndCtm5IntoReusedBitmapStateClearsScreenColorMapsAndSavesV5();

    // C. CharPad CTM v6, v7, v8, and v9 Suite
    void testCtm6ModesMetadataAndClamping();
    void testCtm7ModesEcmMetadataAndClamping();
    void testCtm8TextBitmapAndPrototype82();
    void testCtm678AdversarialRejectionAndStateIsolation();
    void testCtm9TextModesAndEcm();
    void testCtm9BitmapModesNative();
    void testCtm9ClampingAndTileNames();
    void testCtm9AdversarialAndMalformedStreams();
    void testCtm9LocalCorpusIfConfigured();
    void testCtm9DominantColorOver64DistinctColorsIn16x16BitmapTile();
    void testVChar64V6RoundTrip16x25And32x32Tiles();
    void testCtm9MetadataImportAndCtm4Ctm5MaterialExtraction();
    void testVChar64V6PerCharDefAndMetadataChunksValidationAndRejection();
    void testCtm4AndCtm5MultiCharColorMode2PerCharDef();
    void testPreAllocationEofGuardsRejectHugeTruncatedHeaders();
    void testVChar64V6VariableMapSizesMap0LargerAndOomGuard();
    void testRawAndPrgBoundaryAndWarningCases();
    void testVChar64V6EntityChunkOver1MiBRoundTripAndBounds();
    void testWave3V5Formulaic16BitClampV6ChclTextAndMnamTrailing();
    void testPonytailAuditWave1And2ImportHardening();
    void testVChar64V6RoomColorOverridesRoundTripAndRendering();
    void testVChar64V6CharsetBanksRoundTripAndMultiBankRendering();
    void testWave1MultiBankTerrainAndFontKerningRoundTrip();
    void testWave3V6BankChunksAdversarialRejection();
    void testPonytailAuditV6AnimClampingAndLargeBnksBudget();
    void testPerBankV6BnksV2AndMscrRoundTripBothOrderings();
    void testPerBankV6PreBnksKernTrrnAnimBounds();
    void testPerBankBnksV2MscrAndRbnkAdversarialRejection();
    void testV6NonBitmapWithScreenColorsReconcilesAndResaves();
    void testV6MultiBankInPlaceClampingAndWarnings();
};

void StateImportTest::initTestCase()
{
    QVERIFY(QCoreApplication::instance() != nullptr);
    QCOMPARE(qobject_cast<QGuiApplication*>(QCoreApplication::instance()), nullptr);
    QVERIFY(QDir(QStringLiteral(SOURCE_DIR)).exists());
}

void StateImportTest::testGoldenVChar64ExamplesCorpus()
{
    const std::array<QString, 17> fixtures = {
        QStringLiteral("examples/font_astra_2x2.vchar64proj"),
        QStringLiteral("examples/font_boulderdash_1x2.vchar64proj"),
        QStringLiteral("examples/font_broadway_2x2.vchar64proj"),
        QStringLiteral("examples/font_caren_1x2.vchar64proj"),
        QStringLiteral("examples/font_cuneiform_2x2.vchar64proj"),
        QStringLiteral("examples/font_doppel_2x2.vchar64proj"),
        QStringLiteral("examples/font_hero_atari_1x1.vchar64proj"),
        QStringLiteral("examples/font_ianmic02_2x2.vchar64proj"),
        QStringLiteral("examples/font_rambo_2x2.vchar64proj"),
        QStringLiteral("examples/font_reset04_2x3.vchar64proj"),
        QStringLiteral("examples/font_reset06_3x3.vchar64proj"),
        QStringLiteral("examples/font_reset07_2x2.vchar64proj"),
        QStringLiteral("examples/font_subchrist_chrome_2x2.vchar64proj"),
        QStringLiteral("examples/font_unknown_2x2.vchar64proj"),
        QStringLiteral("examples/game_commando_multi_charset_multimap.vchar64proj"),
        QStringLiteral("examples/c64_loader/pvm_logo.vchar64proj"),
        QStringLiteral("tests/caren_1x2_v1.vchar64proj"),
    };

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    int fixture_index = 0;
    for (const QString& relative_path : fixtures) {
        const QString full_path = SourcePath(relative_path);
        QVERIFY2(QFileInfo::exists(full_path), qPrintable(full_path));

        State loaded;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(loaded, full_path);
        QVERIFY2(
            load_result.isOk(),
            qPrintable(QStringLiteral("%1: %2").arg(relative_path, load_result.isOk() ? QString() : load_result.error().detail)));

        const State::TileProperties tile_properties = loaded.tileProperties();
        QVERIFY(tile_properties.size.width() >= 1 && tile_properties.size.width() <= State::MAX_TILE_WIDTH);
        QVERIFY(tile_properties.size.height() >= 1 && tile_properties.size.height() <= State::MAX_TILE_HEIGHT);
        QVERIFY(tile_properties.size.width() * tile_properties.size.height() <= 256);
        QVERIFY(loaded.getMapCount() >= 1);
        QCOMPARE(loaded.getMapIndex(), 0);
        QCOMPARE(
            loaded.map().size(),
            static_cast<size_t>(loaded.mapSize().width()) * static_cast<size_t>(loaded.mapSize().height()));
        QCOMPARE(loaded.colorMaps().size(), static_cast<size_t>(loaded.getMapCount()));
        QCOMPARE(loaded.colorMap().size(), loaded.map().size());
        for (const uint8_t color : loaded.colorMap()) {
            QCOMPARE(color, State::TILE_COLORS_DEFAULT);
        }
        for (const uint8_t color : loaded.tileColors()) {
            QVERIFY(color <= 0x0FU);
        }
        QCOMPARE(loaded.getUndoStack()->count(), 0);
        QVERIFY(loaded.getUndoStack()->isClean());

        // Round-trip saveVChar64 -> loadVChar64 must preserve all buffers & metadata bit-identically.
        const QString round_trip_path = temp_dir.filePath(QStringLiteral("rt_%1.vchar64proj").arg(fixture_index++));
        const vchar64::Result<qint64> save_result = StateExport::saveVChar64(loaded, round_trip_path);
        QVERIFY(save_result.isOk());

        State reloaded;
        const vchar64::Result<vchar64::ImportReport> reload_result = StateImport::loadVChar64(reloaded, round_trip_path);
        QVERIFY(reload_result.isOk());

        QCOMPARE(reloaded.getMapCount(), loaded.getMapCount());
        QCOMPARE(reloaded.bankCount(), loaded.bankCount());
        QCOMPARE(reloaded.getMapIndex(), 0);
        QCOMPARE(reloaded.charset(), loaded.charset());
        QCOMPARE(reloaded.tileColors(), loaded.tileColors());
        QCOMPARE(reloaded.mapSize(), loaded.mapSize());
        QCOMPARE(reloaded.map(), loaded.map());
        QCOMPARE(reloaded.colorMaps(), loaded.colorMaps());
        QCOMPARE(reloaded.tileProperties(), loaded.tileProperties());
        QCOMPARE(reloaded.isMulticolorMode(), loaded.isMulticolorMode());
        QCOMPARE(reloaded.getForegroundColorMode(), loaded.getForegroundColorMode());
        QCOMPARE(reloaded.exportProperties(), loaded.exportProperties());
        QCOMPARE(reloaded.getKeyboardMapping(), loaded.getKeyboardMapping());
        for (int pen = 0; pen < 4; ++pen) {
            QCOMPARE(reloaded.getGlobalColorForPen(pen), loaded.getGlobalColorForPen(pen));
        }
    }
}

void StateImportTest::testGoldenCtmV4AndV5Corpus()
{
    const std::array<QString, 8> expanded_fixtures = {
        QStringLiteral("tests/Commando L1_v4.ctm"),
        QStringLiteral("tests/Subchrist - Demo - Gothic Bakery - 3x3_v4.ctm"),
        QStringLiteral("tests/Subchrist - Demo - Gothic Bakery - 3x3_v5.ctm"),
        QStringLiteral("tests/Subchrist - Demo - Parklife - 4x4_v5.ctm"),
        QStringLiteral("tests/Subchrist - Font - Chrome - 2x2_v4.ctm"),
        QStringLiteral("tests/Subchrist - Game - Cactus - 4x4_v4.ctm"),
        QStringLiteral("tests/Uridium L01 Zinc_v4.ctm"),
        QStringLiteral("tests/pvm_logo_blue_v5.ctm"),
    };

    for (const QString& relative_path : expanded_fixtures) {
        const QString full_path = SourcePath(relative_path);
        QVERIFY2(QFileInfo::exists(full_path), qPrintable(full_path));

        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, full_path);
        QVERIFY2(
            load_result.isOk(),
            qPrintable(QStringLiteral("%1: %2").arg(relative_path, load_result.isOk() ? QString() : load_result.error().detail)));
        QCOMPARE(state.getUndoStack()->count(), 0);
        for (const uint8_t color : state.tileColors()) {
            QVERIFY(color <= 0x0FU);
        }
        QCOMPARE(
            state.map().size(),
            static_cast<size_t>(state.mapSize().width()) * static_cast<size_t>(state.mapSize().height()));
    }

    // Verify decoded header & payload properties of Gothic Bakery 3x3_v4.ctm (25x8) and 3x3_v5.ctm (25x6).
    State gothic_v4;
    State gothic_v5;
    QVERIFY(StateImport::loadCTM(gothic_v4, SourcePath(QStringLiteral("tests/Subchrist - Demo - Gothic Bakery - 3x3_v4.ctm"))).isOk());
    QVERIFY(StateImport::loadCTM(gothic_v5, SourcePath(QStringLiteral("tests/Subchrist - Demo - Gothic Bakery - 3x3_v5.ctm"))).isOk());
    QCOMPARE(gothic_v4.tileProperties().size, QSize(3, 3));
    QCOMPARE(gothic_v5.tileProperties().size, QSize(3, 3));
    QVERIFY(gothic_v4.isMulticolorMode());
    QVERIFY(gothic_v5.isMulticolorMode());
    QCOMPARE(gothic_v4.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
    QCOMPARE(gothic_v5.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
    QCOMPARE(gothic_v4.getGlobalColorForPen(0), 12);
    QCOMPARE(gothic_v5.getGlobalColorForPen(0), 12);
    QCOMPARE(gothic_v4.mapSize(), QSize(25, 8));
    QCOMPARE(gothic_v5.mapSize(), QSize(25, 6));
    // Both fixtures store 252 characters (2,016 bytes), leaving trailing 32 bytes [2016..2047] zero-padded.
    for (size_t i = 2016U; i < State::CHAR_BUFFER_SIZE; ++i) {
        QCOMPARE(gothic_v4.charset()[i], static_cast<uint8_t>(0U));
        QCOMPARE(gothic_v5.charset()[i], static_cast<uint8_t>(0U));
    }

    // Unexpanded CTM v5 (`tests/Armalyte L1-unsuppported.ctm`, flags == 0x05) imports as Arbitrary 5x5 (194 tiles).
    {
        State armalyte;
        const vchar64::Result<vchar64::ImportReport> armalyte_result = StateImport::loadCTM(
            armalyte,
            SourcePath(QStringLiteral("tests/Armalyte L1-unsuppported.ctm")));
        QVERIFY2(armalyte_result.isOk(), qPrintable(armalyte_result.isOk() ? QString() : armalyte_result.error().detail));
        QVERIFY(armalyte_result.value().warnings.isEmpty());
        QVERIFY(armalyte.isArbitraryTileLayout());
        QCOMPARE(armalyte.tileProperties().size, QSize(5, 5));
        QCOMPARE(armalyte.tileProperties().interleaved, 1);
        QCOMPARE(armalyte.maxTiles(), 194);
        QCOMPARE(armalyte.mapSize(), QSize(232, 5));
        QVERIFY(armalyte.isMulticolorMode());
        QCOMPARE(armalyte.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
        QCOMPARE(armalyte.getTileCharIndex(1, 0, 4), 0);
        QCOMPARE(armalyte.getTileCharIndex(1, 1, 4), 1);
        QCOMPARE(armalyte.getTileCharIndex(1, 4, 4), 4);
        QCOMPARE(armalyte.getTileIndexFromMap(QPoint(5, 0)), 75);
    }

    // Unexpanded CTM v4 (expanded == 0) must still return UnexpandedCtmUnsupported without mutating State.
    {
        State untouched;
        const State::CharsetBuffer before_charset = untouched.charset();
        const State::MapBuffer before_map = untouched.map();
        QByteArray raw_ctm4 = BuildSyntheticCtm4(
            /*expanded=*/0U,
            /*color_mode=*/0U,
            /*vic_res=*/0U,
            { 0U, 1U, 2U, 3U },
            /*num_chars_minus_one=*/15U,
            /*num_tiles_minus_one=*/3U,
            /*tile_width=*/2U,
            /*tile_height=*/2U,
            /*map_width=*/4U,
            /*map_height=*/2U,
            /*first_256_char_fill=*/0x11U,
            /*excess_char_fill=*/0x00U,
            /*attribute_fill=*/0x05U,
            /*map_fill=*/0x01U);
        QBuffer input_buffer(&raw_ctm4);
        const vchar64::Result<vchar64::ImportReport> unexpanded_result = StateImport::loadCTM(untouched, input_buffer);
        QVERIFY(!unexpanded_result.isOk());
        QCOMPARE(unexpanded_result.error().code, vchar64::ErrorCode::UnexpandedCtmUnsupported);
        QCOMPARE(untouched.charset(), before_charset);
        QCOMPARE(untouched.map(), before_map);
        QCOMPARE(untouched.getUndoStack()->count(), 0);
    }
}

void StateImportTest::testGoldenKoala10002And10003Corpus()
{
    const std::array<QString, 6> koala_10003_fixtures = {
        QStringLiteral("tests/athena-tob.koa"),
        QStringLiteral("tests/bcs_quest_for_tires.koa"),
        QStringLiteral("tests/creature.koa"),
        QStringLiteral("tests/pvm_logo_blue.koa"),
        QStringLiteral("tests/rambo-title.koa"),
        QStringLiteral("tests/the-muni-race.kla"),
    };

    const std::array<QString, 3> koala_10002_fixtures = {
        QStringLiteral("tests/pvm_logo_gray.koa"),
        QStringLiteral("tests/pvm_logo_green.koa"),
        QStringLiteral("tests/pvm_logo_pink.koa"),
    };

    for (const QString& relative_path : koala_10003_fixtures) {
        const QString full_path = SourcePath(relative_path);
        QFile raw_file(full_path);
        QVERIFY(raw_file.open(QIODevice::ReadOnly));
        const QByteArray raw_bytes = raw_file.readAll();
        QCOMPARE(raw_bytes.size(), static_cast<qsizetype>(10003));

        const vchar64::Result<KoalaBitmapData> load_result = StateImport::loadKoala(full_path);
        QVERIFY2(load_result.isOk(), qPrintable(relative_path));
        const KoalaBitmapData& koala = load_result.value();
        QCOMPARE(koala.backgroundColor, static_cast<uint8_t>(static_cast<uint8_t>(raw_bytes[10002]) & 0x0FU));
        for (const uint8_t color : koala.colorRam) {
            QVERIFY(color <= 0x0FU);
        }
    }

    for (const QString& relative_path : koala_10002_fixtures) {
        const QString full_path = SourcePath(relative_path);
        QCOMPARE(QFileInfo(full_path).size(), 10002LL);

        const vchar64::Result<KoalaBitmapData> load_result = StateImport::loadKoala(full_path);
        QVERIFY2(load_result.isOk(), qPrintable(relative_path));
        QCOMPARE(load_result.value().backgroundColor, static_cast<uint8_t>(0U));
        for (const uint8_t color : load_result.value().colorRam) {
            QVERIFY(color <= 0x0FU);
        }
    }
}

void StateImportTest::testGoldenRawBinAndPrgCorpus()
{
    // 1. 2,048-byte C64 ROM charsets.
    for (const QString& relative_path : {
             QStringLiteral("src/res/c64-chargen-uppercase.bin"),
             QStringLiteral("src/res/c64-chargen-lowercase.bin") }) {
        const QString full_path = SourcePath(relative_path);
        QFile file(full_path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray expected = file.readAll();
        QCOMPARE(expected.size(), static_cast<qsizetype>(State::CHAR_BUFFER_SIZE));

        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadRaw(state, full_path);
        QVERIFY(load_result.isOk());
        QCOMPARE(load_result.value().bytesRead, 2048LL);
        QVERIFY(std::memcmp(state.charset().data(), expected.constData(), State::CHAR_BUFFER_SIZE) == 0);
    }

    // 2. Short PRG: tests/issue_24.PRG (482 bytes = 2-byte address + 480-byte payload, trailing 1,568 bytes zeroed).
    {
        const QString prg_path = SourcePath(QStringLiteral("tests/issue_24.PRG"));
        QFile file(prg_path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray raw = file.readAll();
        QCOMPARE(raw.size(), static_cast<qsizetype>(482));

        State state;
        State::CharsetBuffer dirty(static_cast<size_t>(State::CHAR_BUFFER_SIZE), static_cast<uint8_t>(0xFEU));
        state.setCharsetBytes(dirty.data(), dirty.size());

        quint16 load_address = 0;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadPRG(state, prg_path, &load_address);
        QVERIFY(load_result.isOk());
        QCOMPARE(load_result.value().bytesRead, 480LL);
        QCOMPARE(
            load_address,
            qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(raw.constData())));
        QVERIFY(std::memcmp(state.charset().data(), raw.constData() + 2, 480U) == 0);
        for (size_t i = 480U; i < State::CHAR_BUFFER_SIZE; ++i) {
            QCOMPARE(state.charset()[i], static_cast<uint8_t>(0U));
        }
    }

    // 3. Oversized PRG: examples/c64_loader/loader.prg (3,455 bytes -> clamps cleanly to 2,048 bytes with warning).
    {
        const QString prg_path = SourcePath(QStringLiteral("examples/c64_loader/loader.prg"));
        State state;
        quint16 load_address = 0;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadPRG(state, prg_path, &load_address);
        QVERIFY(load_result.isOk());
        QCOMPARE(load_result.value().bytesRead, 2048LL);
        QVERIFY(!load_result.value().warnings.isEmpty());
    }
}

void StateImportTest::testCtm4AndCtm5NumChars4096StreamAlignment()
{
    // CTM v4: num_chars - 1 = 4095 (4,096 chars = 32,768B: first 2,048B = 0xA5, excess 30,720B = 0xEE),
    // color_mode = 2 attributes = 0xF3 (4,096B), 4x2 map = 0x42.
    {
        QByteArray payload = BuildSyntheticCtm4(
            /*expanded=*/1U,
            /*color_mode=*/2U,
            /*vic_res=*/1U,
            { 1U, 2U, 3U, 4U },
            /*num_chars_minus_one=*/4095U,
            /*num_tiles_minus_one=*/7U,
            /*tile_width=*/1U,
            /*tile_height=*/1U,
            /*map_width=*/4U,
            /*map_height=*/2U,
            /*first_256_char_fill=*/0xA5U,
            /*excess_char_fill=*/0xEEU,
            /*attribute_fill=*/0xF3U,
            /*map_fill=*/0x42U);

        QBuffer input_buffer(&payload);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QVERIFY(load_result.value().warnings.size() >= 2);

        for (const uint8_t byte : state.charset()) {
            QCOMPARE(byte, static_cast<uint8_t>(0xA5U));
        }
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        for (int i = 0; i < State::kLegacyTileColorsCount; ++i) {
            QCOMPARE(state.charColors()[static_cast<size_t>(i)], static_cast<uint8_t>(0x03U)); // 0xF3 & 0x0F (not 0xEE & 0x0F).
        }
        QCOMPARE(state.mapSize(), QSize(4, 2));
        for (const uint16_t cell : state.map()) {
            QCOMPARE(cell, static_cast<uint16_t>(0x42U));
        }
    }

    // CTM v5: same 4,096-char excess stream alignment check with 16-bit LE map cells = 0x0042.
    {
        QByteArray payload = BuildSyntheticCtm5(
            /*flags=*/0x03U, // Tile System + Expanded.
            /*color_mode=*/2U,
            { 1U, 2U, 3U, 4U },
            /*num_chars_minus_one=*/4095U,
            /*num_tiles_minus_one=*/7U,
            /*tile_width=*/1U,
            /*tile_height=*/1U,
            /*map_width=*/4U,
            /*map_height=*/2U,
            /*first_256_char_fill=*/0xA5U,
            /*excess_char_fill=*/0xEEU,
            /*attribute_fill=*/0xF3U,
            std::vector<uint16_t>(8U, 0x0042U));

        QBuffer input_buffer(&payload);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QVERIFY(load_result.value().warnings.size() >= 2);

        for (const uint8_t byte : state.charset()) {
            QCOMPARE(byte, static_cast<uint8_t>(0xA5U));
        }
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        for (int i = 0; i < State::kLegacyTileColorsCount; ++i) {
            QCOMPARE(state.charColors()[static_cast<size_t>(i)], static_cast<uint8_t>(0x03U));
        }
        QCOMPARE(state.mapSize(), QSize(4, 2));
        for (const uint16_t cell : state.map()) {
            QCOMPARE(cell, static_cast<uint16_t>(0x42U));
        }
    }
}

void StateImportTest::testCtm5NumTiles65535HeapOverflowRegression()
{
    const std::vector<uint16_t> map_2x2 = { 0x0001U, 0x0002U, 0x0003U, 0x0004U };
    const State::MapBuffer expected_map = { 1U, 2U, 3U, 4U };

    // Case 1: color_mode = 1 (Per-Tile) with num_tiles - 1 = 65534 (65,535 tiles) AND 0xFFFF (65,536 tiles).
    for (const uint16_t num_tiles_minus_one : { static_cast<uint16_t>(65534U), static_cast<uint16_t>(0xFFFFU) }) {
        QByteArray payload = BuildSyntheticCtm5(
            /*flags=*/0x03U,
            /*color_mode=*/1U,
            { 0U, 5U, 7U, 11U },
            /*num_chars_minus_one=*/255U,
            num_tiles_minus_one,
            /*tile_width=*/1U,
            /*tile_height=*/1U,
            /*map_width=*/2U,
            /*map_height=*/2U,
            /*first_256_char_fill=*/0x11U,
            /*excess_char_fill=*/0x00U,
            /*attribute_fill=*/0xFAU,
            map_2x2);

        QBuffer input_buffer(&payload);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY(load_result.isOk());
        QVERIFY(!load_result.value().warnings.isEmpty());
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_TILE);
        for (int i = 0; i < State::kLegacyTileColorsCount; ++i) {
            QCOMPARE(state.tileColors()[static_cast<size_t>(i)], static_cast<uint8_t>(0x0AU));
        }
        for (int i = State::kLegacyTileColorsCount; i < State::TILE_COLORS_BUFFER_SIZE; ++i) {
            QCOMPARE(state.tileColors()[static_cast<size_t>(i)], State::TILE_COLORS_DEFAULT);
        }
        QCOMPARE(state.map(), expected_map);
    }

    // Case 2: color_mode = 2 (Per-Char) with num_chars - 1 = 0xFFFF (65,536 chars & attributes).
    {
        QByteArray payload = BuildSyntheticCtm5(
            /*flags=*/0x03U,
            /*color_mode=*/2U,
            { 0U, 5U, 7U, 11U },
            /*num_chars_minus_one=*/0xFFFFU,
            /*num_tiles_minus_one=*/255U,
            /*tile_width=*/1U,
            /*tile_height=*/1U,
            /*map_width=*/2U,
            /*map_height=*/2U,
            /*first_256_char_fill=*/0x22U,
            /*excess_char_fill=*/0x99U,
            /*attribute_fill=*/0xFAU,
            map_2x2);

        QBuffer input_buffer(&payload);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY(load_result.isOk());
        QVERIFY(load_result.value().warnings.size() >= 2);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        for (int i = 0; i < State::kLegacyTileColorsCount; ++i) {
            QCOMPARE(state.charColors()[static_cast<size_t>(i)], static_cast<uint8_t>(0x0AU));
        }
        for (int i = State::kLegacyTileColorsCount; i < State::TILE_COLORS_BUFFER_SIZE; ++i) {
            QCOMPARE(state.tileColors()[static_cast<size_t>(i)], State::TILE_COLORS_DEFAULT);
        }
        QCOMPARE(state.map(), expected_map);
    }
}

void StateImportTest::testCtm4ZeroTileDimensionsAndEndianness()
{
    // (A) tile_width = 0, tile_height = 2; (B) tile_width = 2, tile_height = 0;
    // (C) tile_width = MAX_TILE_WIDTH + 1 (33), tile_height = 16 -> ErrorCode::InvalidDimensions, zero divide-by-zero.
    static constexpr std::array<std::pair<uint8_t, uint8_t>, 3> kInvalidTileDimensions = { {
        { 0U, 2U },
        { 2U, 0U },
        { static_cast<uint8_t>(State::MAX_TILE_WIDTH + 1), 16U },
    } };

    for (const auto [tile_width, tile_height] : kInvalidTileDimensions) {
        QByteArray payload = BuildSyntheticCtm4(
            /*expanded=*/1U,
            /*color_mode=*/0U,
            /*vic_res=*/0U,
            { 1U, 2U, 3U, 4U },
            /*num_chars_minus_one=*/3U,
            /*num_tiles_minus_one=*/3U,
            tile_width,
            tile_height,
            /*map_width=*/4U,
            /*map_height=*/4U,
            0x33U,
            0x00U,
            0x01U,
            0x00U);

        QBuffer input_buffer(&payload);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::InvalidDimensions);
        QCOMPARE(state.tileProperties().size, QSize(1, 1));
        QCOMPARE(state.getUndoStack()->count(), 0);
    }

    // (D) Valid 24-byte CTM4 header with 256 chars (0x00FF LE), 256 tiles (0xFF), 40x25 map (0x0028 x 0x0019 LE).
    {
        QByteArray payload = BuildSyntheticCtm4(
            /*expanded=*/1U,
            /*color_mode=*/1U,
            /*vic_res=*/1U,
            { 6U, 7U, 8U, 9U },
            /*num_chars_minus_one=*/0x00FFU,
            /*num_tiles_minus_one=*/0xFFU,
            /*tile_width=*/1U,
            /*tile_height=*/1U,
            /*map_width=*/40U,
            /*map_height=*/25U,
            /*first_256_char_fill=*/0x7EU,
            /*excess_char_fill=*/0x00U,
            /*attribute_fill=*/0x0CU,
            /*map_fill=*/0x19U);

        QBuffer input_buffer(&payload);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY(load_result.isOk());
        QCOMPARE(state.mapSize(), QSize(40, 25));
        QCOMPARE(state.map().size(), static_cast<size_t>(1000));
        QCOMPARE(state.charset()[0], static_cast<uint8_t>(0x7EU));
        QCOMPARE(state.tileColors()[255], static_cast<uint8_t>(0x0CU));
        QCOMPARE(state.getUndoStack()->count(), 0);
    }
}

void StateImportTest::testCtm5ZeroTileWidthClampAndMapCellOver255Warning()
{
    // flags = 0x02 (Tile System disabled = bit 0 is 0, Expanded = bit 1 is 1),
    // tile_width = 0, tile_height = 0, map 3x1 with 16-bit LE cells {7, 298 (0x012A), 1023 (0x03FF)}.
    QByteArray payload = BuildSyntheticCtm5(
        /*flags=*/0x02U,
        /*color_mode=*/0U,
        { 1U, 2U, 3U, 4U },
        /*num_chars_minus_one=*/15U,
        /*num_tiles_minus_one=*/15U,
        /*tile_width=*/0U,
        /*tile_height=*/0U,
        /*map_width=*/3U,
        /*map_height=*/1U,
        /*first_256_char_fill=*/0x5AU,
        /*excess_char_fill=*/0x00U,
        /*attribute_fill=*/0x01U,
        { 7U, 298U, 1023U });

    QBuffer input_buffer(&payload);
    State state;
    const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
    QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));

    QCOMPARE(state.tileProperties().size, QSize(1, 1));
    QCOMPARE(state.mapSize(), QSize(3, 1));
    const State::MapBuffer expected_map = { 7U, 0xFFU, 0xFFU };
    QCOMPARE(state.map(), expected_map);
    QVERIFY(!load_result.value().warnings.isEmpty());
}

void StateImportTest::testColorNibbleMasking0xFFAcrossAllImporters()
{
    static constexpr std::array<uint8_t, 4> kDirtyColors = { 0xFFU, 0x8EU, 0xF0U, 0xFDU };

    const auto verify_state_colors_bounded = [](const State& state) {
        for (int pen = 0; pen < 4; ++pen) {
            const int color = state.getGlobalColorForPen(pen);
            QVERIFY(color >= 0 && color <= 15);
            QVERIFY(Palette::getColor(color).isValid());
        }
        for (const uint8_t tile_color : state.tileColors()) {
            QVERIFY(tile_color <= 0x0FU);
            QVERIFY(Palette::getColor(static_cast<int>(tile_color)).isValid());
        }
    };

    // 1. VChar64 v3 with 0xFF / 0x8E / 0xF0 colors & tileColors.
    {
        StateImport::VChar64Header header { };
        std::memcpy(header.id, "VChar", 5);
        header.version = 3U;
        for (size_t i = 0; i < 4U; ++i) {
            header.colors[i] = kDirtyColors[i];
        }
        header.vic_res = 1U;
        header.num_chars = qToLittleEndian<quint16>(256U);
        header.tile_width = 1U;
        header.tile_height = 1U;
        header.char_interleaved = 1U;
        header.color_mode = 1U;
        header.map_width = qToLittleEndian<quint16>(2U);
        header.map_height = qToLittleEndian<quint16>(2U);

        QByteArray raw;
        raw.append(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        raw.append(2048, '\x11');
        raw.append(256, static_cast<char>(0x8EU));
        raw.append(4, '\x00');

        QBuffer input_buffer(&raw);
        State state;
        QVERIFY(StateImport::loadVChar64(state, input_buffer).isOk());
        verify_state_colors_bounded(state);
        QCOMPARE(state.getGlobalColorForPen(0), 0x0F);
        QCOMPARE(state.getGlobalColorForPen(1), 0x0E);
        QCOMPARE(state.getGlobalColorForPen(2), 0x00);
        QCOMPARE(state.tileColors()[0], static_cast<uint8_t>(0x0EU));
    }

    // 2. CTM4.
    {
        QByteArray raw = BuildSyntheticCtm4(
            1U, 1U, 1U, kDirtyColors, 15U, 15U, 1U, 1U, 2U, 2U, 0x00U, 0x00U, 0xFFU, 0x00U);
        QBuffer input_buffer(&raw);
        State state;
        QVERIFY(StateImport::loadCTM(state, input_buffer).isOk());
        verify_state_colors_bounded(state);
        QCOMPARE(state.tileColors()[0], static_cast<uint8_t>(0x0FU));
    }

    // 3. CTM5.
    {
        QByteArray raw = BuildSyntheticCtm5(
            0x03U, 1U, kDirtyColors, 15U, 15U, 1U, 1U, 2U, 2U, 0x00U, 0x00U, 0x8EU, { 0U, 0U, 0U, 0U });
        QBuffer input_buffer(&raw);
        State state;
        QVERIFY(StateImport::loadCTM(state, input_buffer).isOk());
        verify_state_colors_bounded(state);
        QCOMPARE(state.tileColors()[0], static_cast<uint8_t>(0x0EU));
    }

    // 4. Koala (10,003 bytes with 0xFF Color RAM & 0x8E background byte).
    {
        QByteArray raw(10003, '\x00');
        std::memset(raw.data() + 2 + 8000 + 1000, 0xFF, 1000U);
        raw[10002] = static_cast<char>(0x8EU);

        QBuffer input_buffer(&raw);
        const vchar64::Result<KoalaBitmapData> load_result = StateImport::loadKoala(input_buffer);
        QVERIFY(load_result.isOk());
        QCOMPARE(load_result.value().backgroundColor, static_cast<uint8_t>(0x0EU));
        for (const uint8_t color : load_result.value().colorRam) {
            QCOMPARE(color, static_cast<uint8_t>(0x0FU));
        }
    }

    // 5. VChar64 v5 with 0xFF / 0x8E / 0xF0 / 0xFD dirty high nibbles in _colorMaps.
    {
        StateImport::VChar64Header header { };
        std::memcpy(header.id, "VChar", 5);
        header.version = 5U;
        for (size_t i = 0; i < 4U; ++i) {
            header.colors[i] = kDirtyColors[i];
        }
        header.vic_res = 0U;
        header.num_chars = qToLittleEndian<quint16>(256U);
        header.tile_width = 1U;
        header.tile_height = 1U;
        header.char_interleaved = 1U;
        header.color_mode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR);
        header.map_width = qToLittleEndian<quint16>(2U);
        header.map_height = qToLittleEndian<quint16>(2U);
        header.bg_color_3 = 0xABU;
        header.num_maps = 1U;

        QByteArray raw;
        raw.append(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        AppendV5ExtHeader(raw, 0U, 1U, 256U, 256U);
        raw.append(2048, '\x11');
        raw.append(256, static_cast<char>(0x8EU));
        raw.append(4, '\x01'); // Tile map.
        for (const uint8_t dirty : kDirtyColors) {
            raw.append(static_cast<char>(dirty)); // Color map.
        }

        QBuffer input_buffer(&raw);
        State state;
        QVERIFY(StateImport::loadVChar64(state, input_buffer).isOk());
        verify_state_colors_bounded(state);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
        const std::vector<uint8_t> expected_color_map = { 0x0FU, 0x0EU, 0x00U, 0x0DU };
        QCOMPARE(state.colorMap(), expected_color_map);
    }
}

void StateImportTest::testVChar64InvalidHeadersAndMapDimensionOverflow()
{
    const auto make_base_header = []() {
        StateImport::VChar64Header header { };
        std::memcpy(header.id, "VChar", 5);
        header.version = 3U;
        header.num_chars = qToLittleEndian<quint16>(256U);
        header.tile_width = 1U;
        header.tile_height = 1U;
        header.char_interleaved = 1U;
        header.color_mode = 0U;
        header.map_width = qToLittleEndian<quint16>(4U);
        header.map_height = qToLittleEndian<quint16>(4U);
        return header;
    };

    const auto run_expect_error = [](QByteArray payload, vchar64::ErrorCode expected_code) {
        QBuffer input_buffer(&payload);
        State state;
        const QSize before_map_size = state.mapSize();
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, expected_code);
        QCOMPARE(state.mapSize(), before_map_size);
        QCOMPARE(
            state.map().size(),
            static_cast<size_t>(state.mapSize().width()) * static_cast<size_t>(state.mapSize().height()));
    };

    // 1. < 32 bytes -> FileTooSmall.
    run_expect_error(QByteArray(16, 'V'), vchar64::ErrorCode::FileTooSmall);

    // 2. Bad magic "XChar" -> InvalidMagic.
    {
        StateImport::VChar64Header header = make_base_header();
        header.id[0] = 'X';
        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        run_expect_error(raw, vchar64::ErrorCode::InvalidMagic);
    }

    // 3. Unsupported version 0 and 7 -> UnsupportedVersion (v1..v6 are valid).
    for (const uint8_t version : { static_cast<uint8_t>(0U), static_cast<uint8_t>(7U) }) {
        StateImport::VChar64Header header = make_base_header();
        header.version = version;
        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        run_expect_error(raw, vchar64::ErrorCode::UnsupportedVersion);
    }

    // 4. Invalid tile_width = 0 or MAX_TILE_WIDTH + 1 (33) and tile_height = MAX_TILE_HEIGHT + 1 (33) -> InvalidDimensions.
    for (const uint8_t tile_width : { static_cast<uint8_t>(0U), static_cast<uint8_t>(State::MAX_TILE_WIDTH + 1) }) {
        StateImport::VChar64Header header = make_base_header();
        header.tile_width = tile_width;
        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        run_expect_error(raw, vchar64::ErrorCode::InvalidDimensions);
    }
    {
        StateImport::VChar64Header header = make_base_header();
        header.tile_height = static_cast<uint8_t>(State::MAX_TILE_HEIGHT + 1);
        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        run_expect_error(raw, vchar64::ErrorCode::InvalidDimensions);
    }

    // 5. Map dimension > kMaxMapDim (5000 > 4096) -> InvalidDimensions (without 4 GiB allocation).
    {
        StateImport::VChar64Header header = make_base_header();
        header.map_width = qToLittleEndian<quint16>(5000U);
        header.map_height = qToLittleEndian<quint16>(5000U);
        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        raw.append(2048, '\x00');
        run_expect_error(raw, vchar64::ErrorCode::InvalidDimensions);
    }

    // 6. Truncated map body (EOF mid-map) -> FileReadFailed.
    {
        StateImport::VChar64Header header = make_base_header();
        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        raw.append(2048, '\x00'); // Charset.
        raw.append(256, '\x0B'); // Tile colors.
        raw.append(8, '\x20'); // Only 8 of 16 map bytes.
        run_expect_error(raw, vchar64::ErrorCode::FileReadFailed);
    }
}

void StateImportTest::testVChar64ColorModeAndVersionBoundaryRejections()
{
    const auto seed_multi_map_per_char_state = [](State& state) {
        std::vector<State::MapBuffer> maps = {
            State::MapBuffer(6U, 0x12U),
            State::MapBuffer(6U, 0x34U),
        };
        std::vector<State::ColorMapBuffer> color_maps = {
            State::ColorMapBuffer(6U, 0x03U),
            State::ColorMapBuffer(6U, 0x09U),
        };
        QVERIFY(state.replaceMaps(QSize(3, 2), std::move(maps), std::move(color_maps)));
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    };

    const auto verify_seeded_untouched = [](const State& state) {
        QCOMPARE(state.getMapCount(), 2);
        QCOMPARE(state.mapSize(), QSize(3, 2));
        QCOMPARE(state.mapAt(0), State::MapBuffer(6U, 0x12U));
        QCOMPARE(state.mapAt(1), State::MapBuffer(6U, 0x34U));
        QCOMPARE(state.colorMapAt(0), State::ColorMapBuffer(6U, 0x03U));
        QCOMPARE(state.colorMapAt(1), State::ColorMapBuffer(6U, 0x09U));
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
    };

    // 1. version == 7 -> UnsupportedVersion.
    {
        State state;
        seed_multi_map_per_char_state(state);
        StateImport::VChar64Header header { };
        std::memcpy(header.id, "VChar", 5);
        header.version = 7U;
        header.num_chars = qToLittleEndian<quint16>(256U);
        header.tile_width = 1U;
        header.tile_height = 1U;
        header.char_interleaved = 1U;
        header.num_maps = 1U;
        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        QBuffer input_buffer(&raw);
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::UnsupportedVersion);
        verify_seeded_untouched(state);
    }

    // 2. color_mode == 2 rejected with HeaderOutOfBounds on v2, v3, v4.
    for (const uint8_t version : { static_cast<uint8_t>(2U), static_cast<uint8_t>(3U), static_cast<uint8_t>(4U) }) {
        State state;
        seed_multi_map_per_char_state(state);
        StateImport::VChar64Header header { };
        std::memcpy(header.id, "VChar", 5);
        header.version = version;
        header.num_chars = qToLittleEndian<quint16>(256U);
        header.tile_width = 1U;
        header.tile_height = 1U;
        header.char_interleaved = 1U;
        header.color_mode = 2U;
        header.map_width = qToLittleEndian<quint16>(3U);
        header.map_height = qToLittleEndian<quint16>(2U);

        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        raw.append(2048, '\x00');
        raw.append(256, '\x0B');
        raw.append(6, '\x20');
        QBuffer input_buffer(&raw);

        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        verify_seeded_untouched(state);
    }

    // 3. v1 ignores byte 16 (color_mode) just like legacy v1 files (e.g. caren_1x2_v1.vchar64proj has 0x33).
    {
        State state;
        seed_multi_map_per_char_state(state);
        StateImport::VChar64Header header { };
        std::memcpy(header.id, "VChar", 5);
        header.version = 1U;
        header.num_chars = qToLittleEndian<quint16>(256U);
        header.tile_width = 1U;
        header.tile_height = 1U;
        header.char_interleaved = 1U;
        header.color_mode = 2U;

        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        raw.append(2048, '\x1A');
        QBuffer input_buffer(&raw);

        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY(load_result.isOk());
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
        QCOMPARE(state.getMapCount(), 1);
        QCOMPARE(state.colorMaps().size(), static_cast<size_t>(1));
        for (const uint8_t color : state.colorMap()) {
            QCOMPARE(color, State::TILE_COLORS_DEFAULT);
        }
    }

    // 4. v5 rejects color_mode >= 3 (3U, 255U) with HeaderOutOfBounds.
    for (const uint8_t bad_color_mode : { static_cast<uint8_t>(3U), static_cast<uint8_t>(255U) }) {
        State state;
        seed_multi_map_per_char_state(state);
        StateImport::VChar64Header header { };
        std::memcpy(header.id, "VChar", 5);
        header.version = 5U;
        header.num_chars = qToLittleEndian<quint16>(256U);
        header.tile_width = 1U;
        header.tile_height = 1U;
        header.char_interleaved = 1U;
        header.color_mode = bad_color_mode;
        header.map_width = qToLittleEndian<quint16>(3U);
        header.map_height = qToLittleEndian<quint16>(2U);
        header.num_maps = 1U;

        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        AppendV5ExtHeader(raw, 0U, 1U, 256U, 256U);
        raw.append(2048, '\x00');
        raw.append(256, static_cast<char>(0x0BU));
        raw.append(12, '\x20');
        QBuffer input_buffer(&raw);

        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        verify_seeded_untouched(state);
    }
}

void StateImportTest::testVChar64V4EcmImportAndValidation()
{
    const auto build_v4_payload = [](uint8_t version, uint8_t vic_res, uint8_t bg_color_3) {
        StateImport::VChar64Header header { };
        std::memcpy(header.id, "VChar", 5);
        header.version = version;
        header.colors[0] = 1U;
        header.colors[1] = 2U;
        header.colors[2] = 5U;
        header.colors[3] = 14U;
        header.vic_res = vic_res;
        header.num_chars = qToLittleEndian<quint16>(256U);
        header.tile_width = 1U;
        header.tile_height = 1U;
        header.char_interleaved = 1U;
        header.color_mode = 1U;
        header.map_width = qToLittleEndian<quint16>(4U);
        header.map_height = qToLittleEndian<quint16>(4U);
        header.address_charset = qToLittleEndian<quint16>(0x3000U);
        header.address_map = qToLittleEndian<quint16>(0x4000U);
        header.address_attribs = qToLittleEndian<quint16>(0xD800U);
        header.export_features = State::EXPORT_FEATURE_ALL;
        header.export_format = static_cast<uint8_t>(State::EXPORT_FORMAT_ASM);
        header.keyboard_mapping = static_cast<uint8_t>(State::KEYBOARD_MAPPING_ATARI8);
        header.bg_color_3 = bg_color_3;
        header.num_maps = 0U;

        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        for (unsigned int i = 0; i < 2048U; ++i) {
            raw.append(static_cast<char>(static_cast<uint8_t>((i * 19U + 3U) & 0xFFU)));
        }
        raw.append(256, '\x07');
        raw.append(16, '\x41');
        return raw;
    };

    // 1. Valid v4 ECM payload with bg_color_3 = 0x2D (masked to 13) and v3+ metadata restored.
    {
        QByteArray payload = build_v4_payload(4U, 2U, 0x2DU);
        QBuffer input_buffer(&payload);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_EXTENDED_COLOR);
        QVERIFY(state.isExtendedColorMode());
        QVERIFY(!state.isMulticolorMode());
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 13);
        QCOMPARE(state.exportProperties().addresses[0], static_cast<uint16_t>(0x3000U));
        QCOMPARE(state.exportProperties().addresses[1], static_cast<uint16_t>(0x4000U));
        QCOMPARE(state.exportProperties().addresses[2], static_cast<uint16_t>(0xD800U));
        QCOMPARE(state.exportProperties().features, static_cast<uint16_t>(State::EXPORT_FEATURE_ALL));
        QCOMPARE(state.exportProperties().format, State::EXPORT_FORMAT_ASM);
        QCOMPARE(state.getKeyboardMapping(), State::KEYBOARD_MAPPING_ATARI8);
        // Non-destructive 2,048-byte charset storage: bytes 512..2047 preserved.
        QCOMPARE(state.charset()[512], static_cast<uint8_t>((512U * 19U + 3U) & 0xFFU));
        QCOMPARE(state.charset()[2047], static_cast<uint8_t>((2047U * 19U + 3U) & 0xFFU));
    }

    // 1b. v4 preserves EXPORT_FEATURE_ECM_FULL_CHARSET (bit 3) and strips bit 4,
    //     whereas v3 strips bits 3 and 4 to EXPORT_FEATURE_ALL.
    {
        QByteArray v4_full = build_v4_payload(4U, 2U, 0x0DU);
        v4_full[27] = static_cast<char>(State::EXPORT_FEATURE_V6_VALID_MASK);
        QBuffer v4_buffer(&v4_full);
        State v4_state;
        QVERIFY(StateImport::loadVChar64(v4_state, v4_buffer).isOk());
        QCOMPARE(v4_state.exportProperties().features, static_cast<uint16_t>(State::EXPORT_FEATURE_V4_VALID_MASK));

        QByteArray v3_masked = build_v4_payload(3U, 0U, 0x00U);
        v3_masked[27] = static_cast<char>(State::EXPORT_FEATURE_V6_VALID_MASK);
        QBuffer v3_buffer(&v3_masked);
        State v3_state;
        QVERIFY(StateImport::loadVChar64(v3_state, v3_buffer).isOk());
        QCOMPARE(v3_state.exportProperties().features, static_cast<uint16_t>(State::EXPORT_FEATURE_ALL));
    }

    // 2. vic_res > 2 in v4 -> HeaderOutOfBounds, preserving prior state transactionally.
    {
        QByteArray payload = build_v4_payload(4U, 3U, 7U);
        QBuffer input_buffer(&payload);
        State state;
        QVERIFY(state.replaceMap(QSize(6, 5), State::MapBuffer(30U, uint16_t { 0x20U })));
        state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        state.setPenColorDirect(State::PEN_BACKGROUND3, 9U);

        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        QCOMPARE(state.mapSize(), QSize(6, 5));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 9);
    }

    // 3. Loading v3, CTM4, and CTM5 resets PEN_BACKGROUND3 to 6U and exits ECM.
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        state.setPenColorDirect(State::PEN_BACKGROUND3, 14U);

        // v3 with garbage in byte 30 must still reset PEN_BACKGROUND3 to 6U.
        QByteArray v3_payload = build_v4_payload(3U, 0U, 0x09U);
        QBuffer v3_buffer(&v3_payload);
        QVERIFY(StateImport::loadVChar64(state, v3_buffer).isOk());
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 6);
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);

        state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        state.setPenColorDirect(State::PEN_BACKGROUND3, 14U);
        QByteArray ctm4_payload = BuildSyntheticCtm4(
            1U, 0U, 0U, { 1U, 2U, 3U, 4U }, 15U, 15U, 1U, 1U, 2U, 2U, 0x11U, 0x00U, 0x01U, 0x00U);
        QBuffer ctm4_buffer(&ctm4_payload);
        QVERIFY(StateImport::loadCTM(state, ctm4_buffer).isOk());
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 6);
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);

        state.setCharacterModeDirect(State::CHARACTER_MODE_EXTENDED_COLOR);
        state.setPenColorDirect(State::PEN_BACKGROUND3, 14U);
        QByteArray ctm5_payload = BuildSyntheticCtm5(
            0x03U, 0U, { 1U, 2U, 3U, 4U }, 15U, 15U, 1U, 1U, 2U, 2U, 0x11U, 0x00U, 0x01U, { 0U, 0U, 0U, 0U });
        QBuffer ctm5_buffer(&ctm5_payload);
        QVERIFY(StateImport::loadCTM(state, ctm5_buffer).isOk());
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 6);
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
    }
}

void StateImportTest::testVChar64V5MultiMapImportHiResMulticolorAndEcm()
{
    const auto build_v5_payload = [](
                                      uint8_t vic_res,
                                      uint8_t color_mode,
                                      uint8_t bg_color_3,
                                      uint8_t export_features,
                                      uint8_t num_maps) {
        StateImport::VChar64Header header { };
        std::memcpy(header.id, "VChar", 5);
        header.version = 5U;
        header.colors[0] = 0U;
        header.colors[1] = 1U;
        header.colors[2] = 2U;
        header.colors[3] = 3U;
        header.vic_res = vic_res;
        header.num_chars = qToLittleEndian<quint16>(256U);
        header.tile_width = 1U;
        header.tile_height = 1U;
        header.char_interleaved = 1U;
        header.color_mode = color_mode;
        header.map_width = qToLittleEndian<quint16>(4U);
        header.map_height = qToLittleEndian<quint16>(3U);
        header.address_charset = qToLittleEndian<quint16>(0x2000U);
        header.address_map = qToLittleEndian<quint16>(0x4000U);
        header.address_attribs = qToLittleEndian<quint16>(0xD800U);
        header.export_features = export_features;
        header.export_format = static_cast<uint8_t>(State::EXPORT_FORMAT_ASM);
        header.keyboard_mapping = static_cast<uint8_t>(State::KEYBOARD_MAPPING_C64);
        header.bg_color_3 = bg_color_3;
        header.num_maps = num_maps;

        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        AppendV5ExtHeader(raw, 0U, 1U, 256U, 256U);
        for (unsigned int i = 0; i < 2048U; ++i) {
            raw.append(static_cast<char>(static_cast<uint8_t>((i * 23U + 5U) & 0xFFU)));
        }
        raw.append(256, '\x05');
        for (uint8_t map_index = 0U; map_index < num_maps; ++map_index) {
            for (int cell = 0; cell < 12; ++cell) {
                raw.append(static_cast<char>(static_cast<uint8_t>((map_index * 0x30U) + static_cast<uint8_t>(cell))));
            }
        }
        for (uint8_t map_index = 0U; map_index < num_maps; ++map_index) {
            for (int cell = 0; cell < 12; ++cell) {
                // Include high-nibble dirt on odd cells to verify & 0x0FU masking.
                const uint8_t nibble = static_cast<uint8_t>((static_cast<unsigned int>(map_index) * 5U + static_cast<unsigned int>(cell)) & 0x0FU);
                const uint8_t encoded = ((cell % 2) == 1) ? static_cast<uint8_t>(0xA0U | nibble) : nibble;
                raw.append(static_cast<char>(encoded));
            }
        }
        return raw;
    };

    const auto verify_maps_match = [](const State& state) {
        QCOMPARE(state.getMapCount(), 3);
        QCOMPARE(state.getMapIndex(), 0);
        QCOMPARE(state.mapSize(), QSize(4, 3));
        QCOMPARE(state.colorMaps().size(), static_cast<size_t>(3));
        for (int map_index = 0; map_index < 3; ++map_index) {
            const State::MapBuffer& map_buffer = state.mapAt(map_index);
            const State::ColorMapBuffer& color_buffer = state.colorMapAt(map_index);
            QCOMPARE(map_buffer.size(), static_cast<size_t>(12));
            QCOMPARE(color_buffer.size(), static_cast<size_t>(12));
            for (size_t cell = 0; cell < 12U; ++cell) {
                QCOMPARE(
                    map_buffer[cell],
                    static_cast<uint16_t>(static_cast<unsigned int>(map_index) * 0x30U + static_cast<unsigned int>(cell)));
                QCOMPARE(
                    color_buffer[cell],
                    static_cast<uint8_t>((static_cast<unsigned int>(map_index) * 5U + static_cast<unsigned int>(cell)) & 0x0FU));
            }
        }
    };

    // Case A: Hi-Res + EXPORT_FEATURE_CURRENT_MAP_ONLY (bit 4).
    {
        QByteArray payload = build_v5_payload(
            0U,
            1U,
            6U,
            static_cast<uint8_t>(State::EXPORT_FEATURE_ALL | State::EXPORT_FEATURE_CURRENT_MAP_ONLY),
            3U);
        QBuffer input_buffer(&payload);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
        QCOMPARE(
            state.exportProperties().features,
            static_cast<uint16_t>(State::EXPORT_FEATURE_ALL | State::EXPORT_FEATURE_CURRENT_MAP_ONLY));
        verify_maps_match(state);
    }

    // Case B: Multicolor (vic_res = 1).
    {
        QByteArray payload = build_v5_payload(1U, 1U, 6U, State::EXPORT_FEATURE_ALL, 3U);
        QBuffer input_buffer(&payload);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY(load_result.isOk());
        QVERIFY(state.isMulticolorMode());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        verify_maps_match(state);
    }

    // Case C: ECM (vic_res = 2, bg_color_3 = 0x29 -> 9, EXPORT_FEATURE_V5_VALID_MASK).
    {
        QByteArray payload = build_v5_payload(2U, 1U, 0x29U, State::EXPORT_FEATURE_V5_VALID_MASK, 3U);
        QBuffer input_buffer(&payload);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY(load_result.isOk());
        QVERIFY(state.isExtendedColorMode());
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 9);
        QCOMPARE(state.exportProperties().features, static_cast<uint16_t>(State::EXPORT_FEATURE_V5_VALID_MASK));
        QCOMPARE(state.charset()[512], static_cast<uint8_t>((512U * 23U + 5U) & 0xFFU));
        QCOMPARE(state.charset()[2047], static_cast<uint8_t>((2047U * 23U + 5U) & 0xFFU));
        verify_maps_match(state);
    }

    // Legacy v1-v4 non-zero garbage in byte 31 (0xFF) must be ignored, load 1 map,
    // and initialize _colorMaps to TILE_COLORS_DEFAULT.
    for (const uint8_t legacy_version : {
             static_cast<uint8_t>(1U),
             static_cast<uint8_t>(2U),
             static_cast<uint8_t>(3U),
             static_cast<uint8_t>(4U) }) {
        StateImport::VChar64Header header { };
        std::memcpy(header.id, "VChar", 5);
        header.version = legacy_version;
        header.num_chars = qToLittleEndian<quint16>(256U);
        header.tile_width = 1U;
        header.tile_height = 1U;
        header.char_interleaved = 1U;
        header.map_width = qToLittleEndian<quint16>(4U);
        header.map_height = qToLittleEndian<quint16>(3U);
        header.num_maps = 0xFFU;

        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        raw.append(2048, '\x11');
        if (legacy_version >= 2U) {
            raw.append(256, '\x04');
            raw.append(12, '\x2A');
        }

        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY2(
            load_result.isOk(),
            qPrintable(QStringLiteral("v%1 failed: %2").arg(legacy_version).arg(load_result.isOk() ? QString() : load_result.error().detail)));
        QCOMPARE(state.getMapCount(), 1);
        QCOMPARE(state.getMapIndex(), 0);
        QCOMPARE(state.colorMaps().size(), static_cast<size_t>(1));
        for (const uint8_t color : state.colorMapAt(0)) {
            QCOMPARE(color, State::TILE_COLORS_DEFAULT);
        }
        if (legacy_version >= 2U) {
            QCOMPARE(state.mapSize(), QSize(4, 3));
            QCOMPARE(state.mapAt(0)[0], static_cast<uint16_t>(0x2AU));
        }
    }
}

void StateImportTest::testVChar64V5PerCharImportAndNonDestructiveColorMaps()
{
    const auto make_payload = [](uint8_t vic_res, uint8_t color_mode, uint8_t bg_color_3, uint8_t export_features) {
        StateImport::VChar64Header header { };
        std::memcpy(header.id, "VChar", 5);
        header.version = 5U;
        header.colors[0] = 0U;
        header.colors[1] = 1U;
        header.colors[2] = 2U;
        header.colors[3] = 3U;
        header.vic_res = vic_res;
        header.num_chars = qToLittleEndian<quint16>(256U);
        header.tile_width = 1U;
        header.tile_height = 1U;
        header.char_interleaved = 1U;
        header.color_mode = color_mode;
        header.map_width = qToLittleEndian<quint16>(4U);
        header.map_height = qToLittleEndian<quint16>(3U);
        header.export_features = export_features;
        header.bg_color_3 = bg_color_3;
        header.num_maps = 3U;

        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        AppendV5ExtHeader(raw, 0U, 1U, 256U, 256U);
        raw.append(2048, '\x42');
        raw.append(256, '\x0B');
        for (int map_index = 0; map_index < 3; ++map_index) {
            for (int cell = 0; cell < 12; ++cell) {
                raw.append(static_cast<char>(static_cast<uint8_t>(map_index * 16 + cell)));
            }
        }
        // Color maps with high-nibble dirt on specific entries (0xFF -> 0x0F, 0x8E -> 0x0E, 0xF0 -> 0x00).
        for (int map_index = 0; map_index < 3; ++map_index) {
            for (int cell = 0; cell < 12; ++cell) {
                if (map_index == 0 && cell == 0) {
                    raw.append(static_cast<char>(0xFFU));
                } else if (map_index == 0 && cell == 1) {
                    raw.append(static_cast<char>(0x8EU));
                } else if (map_index == 0 && cell == 2) {
                    raw.append(static_cast<char>(0xF0U));
                } else {
                    raw.append(static_cast<char>(static_cast<uint8_t>(0x03U + static_cast<unsigned int>((map_index * 3 + cell) % 12))));
                }
            }
        }
        return raw;
    };

    const std::vector<State::ColorMapBuffer> expected_color_maps = {
        { 0x0FU, 0x0EU, 0x00U, 0x06U, 0x07U, 0x08U, 0x09U, 0x0AU, 0x0BU, 0x0CU, 0x0DU, 0x0EU },
        { 0x06U, 0x07U, 0x08U, 0x09U, 0x0AU, 0x0BU, 0x0CU, 0x0DU, 0x0EU, 0x03U, 0x04U, 0x05U },
        { 0x09U, 0x0AU, 0x0BU, 0x0CU, 0x0DU, 0x0EU, 0x03U, 0x04U, 0x05U, 0x06U, 0x07U, 0x08U },
    };

    // 1. color_mode = 2 (FOREGROUND_COLOR_PER_CHAR) across Hi-Res, Multicolor, ECM.
    for (const uint8_t vic_res : { static_cast<uint8_t>(0U), static_cast<uint8_t>(1U), static_cast<uint8_t>(2U) }) {
        QByteArray payload = make_payload(
            vic_res,
            static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR),
            10U,
            State::EXPORT_FEATURE_CHAR_COLORS);
        QBuffer input_buffer(&payload);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
        QCOMPARE(state.characterMode(), static_cast<State::CharacterMode>(vic_res));
        QCOMPARE(state.exportProperties().features, static_cast<uint16_t>(State::EXPORT_FEATURE_CHAR_COLORS));
        QCOMPARE(state.colorMaps(), expected_color_maps);
        QCOMPARE(
            load_result.value().bytesRead,
            static_cast<qint64>(sizeof(StateImport::VChar64Header))
                + static_cast<qint64>(sizeof(StateImport::VChar64V5ExtHeader))
                + 2048LL
                + 256LL
                + 72LL);
    }

    // 2. color_mode = 0 (GLOBAL) and 1 (PER_TILE) preserve non-default _colorMaps on load.
    for (const uint8_t non_per_char_mode : {
             static_cast<uint8_t>(State::FOREGROUND_COLOR_GLOBAL),
             static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE) }) {
        QByteArray payload = make_payload(0U, non_per_char_mode, 6U, State::EXPORT_FEATURE_ALL);
        QBuffer input_buffer(&payload);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY(load_result.isOk());
        QCOMPARE(state.getForegroundColorMode(), static_cast<State::ForegroundColorMode>(non_per_char_mode));
        QCOMPARE(state.colorMaps(), expected_color_maps);
    }
}

void StateImportTest::testVChar64V5ErrorHandlingOomBombAndTruncation()
{
    const auto seed_state = [](State& state) {
        std::vector<State::MapBuffer> seed_maps = {
            State::MapBuffer(20U, 0x11U),
            State::MapBuffer(20U, 0x22U),
        };
        std::vector<State::ColorMapBuffer> seed_color_maps = {
            State::ColorMapBuffer(20U, 0x05U),
            State::ColorMapBuffer(20U, 0x0AU),
        };
        QVERIFY(state.replaceMaps(QSize(5, 4), std::move(seed_maps), std::move(seed_color_maps)));
        state.setPenColorDirect(State::PEN_BACKGROUND3, 11U);
    };

    const auto verify_seeded_untouched = [](const State& state) {
        QCOMPARE(state.getMapCount(), 2);
        QCOMPARE(state.getMapIndex(), 0);
        QCOMPARE(state.mapSize(), QSize(5, 4));
        QCOMPARE(state.mapAt(0), State::MapBuffer(20U, 0x11U));
        QCOMPARE(state.mapAt(1), State::MapBuffer(20U, 0x22U));
        QCOMPARE(state.colorMapAt(0), State::ColorMapBuffer(20U, 0x05U));
        QCOMPARE(state.colorMapAt(1), State::ColorMapBuffer(20U, 0x0AU));
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 11);
    };

    const auto make_v5_header = [](uint8_t num_maps, uint16_t width, uint16_t height) {
        StateImport::VChar64Header header { };
        std::memcpy(header.id, "VChar", 5);
        header.version = 5U;
        header.num_chars = qToLittleEndian<quint16>(256U);
        header.tile_width = 1U;
        header.tile_height = 1U;
        header.char_interleaved = 1U;
        header.map_width = qToLittleEndian<quint16>(width);
        header.map_height = qToLittleEndian<quint16>(height);
        header.num_maps = num_maps;
        return header;
    };

    // Check 1: num_maps == 0 in v5 -> HeaderOutOfBounds.
    {
        State state;
        seed_state(state);
        const StateImport::VChar64Header header = make_v5_header(0U, 4U, 4U);
        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        AppendV5ExtHeader(raw, 0U, 1U, 256U, 256U);
        raw.append(2048 + 256 + 16, '\x00');
        QBuffer input_buffer(&raw);

        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        verify_seeded_untouched(state);
    }

    // Check 2: 4.08 GiB OOM bomb (255 x 4096 x 4096) rejected before reading payload.
    {
        State state;
        seed_state(state);
        const StateImport::VChar64Header header = make_v5_header(255U, 4096U, 4096U);
        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        AppendV5ExtHeader(raw, 0U, 1U, 256U, 256U);
        raw.append(2048 + 256, '\x00');
        CountingBufferDevice device(raw);

        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, device);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::InvalidDimensions);
        QVERIFY(device.bytes_read() <= static_cast<qint64>(raw.size()));
        verify_seeded_untouched(state);
    }

    // Check 3: Moderate over-cap (5 x 4096 x 4096 = 80 MiB > 64 MiB) -> InvalidDimensions.
    {
        State state;
        seed_state(state);
        const StateImport::VChar64Header header = make_v5_header(5U, 4096U, 4096U);
        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        AppendV5ExtHeader(raw, 0U, 1U, 256U, 256U);
        raw.append(2048 + 256, '\x00');
        QBuffer input_buffer(&raw);

        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::InvalidDimensions);
        verify_seeded_untouched(state);
    }

    // Check 4: Pre-allocation EOF / truncated payload on random-access QBuffer -> FileReadFailed.
    {
        State state;
        seed_state(state);
        const StateImport::VChar64Header header = make_v5_header(4U, 100U, 100U);
        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        AppendV5ExtHeader(raw, 0U, 1U, 256U, 256U);
        raw.append(2048, '\x00');
        raw.append(256, '\x07');
        raw.append(25000, '\x11'); // 25,000 bytes instead of 80,000 bytes (4*100*100*2).
        QBuffer input_buffer(&raw);

        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::FileReadFailed);
        verify_seeded_untouched(state);
    }

    // Check 5: Sequential QIODevice EOF mid-map 2 -> FileReadFailed, state untouched.
    {
        State state;
        seed_state(state);
        const StateImport::VChar64Header header = make_v5_header(3U, 4U, 4U);
        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        AppendV5ExtHeader(raw, 0U, 1U, 256U, 256U);
        raw.append(2048, '\x00');
        raw.append(256, '\x07');
        raw.append(24, '\x33'); // 24 bytes instead of 96 bytes (3*16*2).
        SequentialBufferDevice sequential_device(raw);
        QVERIFY(sequential_device.isSequential());

        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, sequential_device);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::FileReadFailed);
        verify_seeded_untouched(state);
    }
}

void StateImportTest::testVChar64V5ColorTailOomAndTruncation()
{
    // Random-access QIODevice that reports a forged total size while only
    // backing a short prefix buffer, verifying pre-allocation EOF guards.
    class FakeSizedDevice final : public QIODevice {
    public:
        FakeSizedDevice(QByteArray prefix_data, qint64 declared_total_size)
            : prefix_(std::move(prefix_data))
            , declared_size_(declared_total_size)
        {
        }

        bool isSequential() const override { return false; }
        qint64 size() const override { return declared_size_; }
        [[nodiscard]] qint64 bytes_read() const noexcept { return bytes_read_; }

    protected:
        qint64 readData(char* dest, qint64 max_length) override
        {
            const qint64 current_pos = pos();
            if (current_pos >= prefix_.size() || max_length <= 0) {
                return 0;
            }
            const qint64 available_bytes = prefix_.size() - current_pos;
            const qint64 bytes_to_read = std::min(available_bytes, max_length);
            std::memcpy(dest, prefix_.constData() + current_pos, static_cast<size_t>(bytes_to_read));
            bytes_read_ += bytes_to_read;
            return bytes_to_read;
        }

        qint64 writeData(const char*, qint64) override { return -1; }

    private:
        QByteArray prefix_;
        qint64 declared_size_ = 0;
        qint64 bytes_read_ = 0;
    };

    const auto seed_state = [](State& state) {
        std::vector<State::MapBuffer> seed_maps = {
            State::MapBuffer(12U, 0x41U),
            State::MapBuffer(12U, 0x42U),
        };
        std::vector<State::ColorMapBuffer> seed_colors = {
            State::ColorMapBuffer(12U, 0x03U),
            State::ColorMapBuffer(12U, 0x07U),
        };
        QVERIFY(state.replaceMaps(QSize(4, 3), std::move(seed_maps), std::move(seed_colors)));
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    };

    const auto verify_seeded_untouched = [](const State& state) {
        QCOMPARE(state.getMapCount(), 2);
        QCOMPARE(state.mapSize(), QSize(4, 3));
        QCOMPARE(state.mapAt(0), State::MapBuffer(12U, 0x41U));
        QCOMPARE(state.mapAt(1), State::MapBuffer(12U, 0x42U));
        QCOMPARE(state.colorMapAt(0), State::ColorMapBuffer(12U, 0x03U));
        QCOMPARE(state.colorMapAt(1), State::ColorMapBuffer(12U, 0x07U));
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR);
    };

    const auto make_v5_header = [](uint8_t num_maps, uint16_t width, uint16_t height) {
        StateImport::VChar64Header header { };
        std::memcpy(header.id, "VChar", 5);
        header.version = 5U;
        header.num_chars = qToLittleEndian<quint16>(256U);
        header.tile_width = 1U;
        header.tile_height = 1U;
        header.char_interleaved = 1U;
        header.color_mode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR);
        header.map_width = qToLittleEndian<quint16>(width);
        header.map_height = qToLittleEndian<quint16>(height);
        header.num_maps = num_maps;
        return header;
    };

    // 1. OOM guard for 2 * total_map_bytes: 5x4096x4096 -> InvalidDimensions;
    //    4x4096x4096 reporting only 1 * 64 MiB payload -> FileReadFailed pre-allocation in < 50 ms.
    {
        State state;
        seed_state(state);
        const StateImport::VChar64Header header = make_v5_header(5U, 4096U, 4096U);
        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        AppendV5ExtHeader(raw, 0U, 1U, 256U, 256U);
        raw.append(2048 + 256, '\x00');
        QBuffer input_buffer(&raw);
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::InvalidDimensions);
        verify_seeded_untouched(state);
    }
    {
        State state;
        seed_state(state);
        const StateImport::VChar64Header header = make_v5_header(4U, 4096U, 4096U);
        QByteArray prefix(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        AppendV5ExtHeader(prefix, 0U, 1U, 256U, 256U);
        prefix.append(2048, '\x00');
        prefix.append(256, '\x0B');
        const qint64 expected_prefix_bytes = static_cast<qint64>(prefix.size());
        prefix.append(128, '\x55'); // Unread trailing payload bytes proving pre-allocation reject.
        const qint64 only_one_plane_size = expected_prefix_bytes + static_cast<qint64>(64ULL * 1024ULL * 1024ULL);
        FakeSizedDevice device(prefix, only_one_plane_size);
        QVERIFY(device.open(QIODevice::ReadOnly | QIODevice::Unbuffered));

        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, device);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::FileReadFailed);
        QCOMPARE(device.pos(), expected_prefix_bytes);
        QCOMPARE(device.bytes_read(), expected_prefix_bytes);
        QVERIFY(device.bytes_read() < static_cast<qint64>(prefix.size()));
        verify_seeded_untouched(state);
    }

    // 2. Random-access color-tail truncation: full 40,000 tile bytes + 39,999 color bytes (1 short) -> FileReadFailed.
    {
        State state;
        seed_state(state);
        const StateImport::VChar64Header header = make_v5_header(4U, 100U, 100U);
        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        AppendV5ExtHeader(raw, 0U, 1U, 256U, 256U);
        raw.append(2048, '\x00');
        raw.append(256, '\x07');
        raw.append(40000, '\x11');
        raw.append(39999, '\x02');
        QBuffer input_buffer(&raw);

        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::FileReadFailed);
        verify_seeded_untouched(state);
    }

    // 3. Sequential color-tail truncation: full 48 tile bytes + 24 color bytes (1.5 color maps) -> FileReadFailed.
    {
        State state;
        seed_state(state);
        const StateImport::VChar64Header header = make_v5_header(3U, 4U, 4U);
        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        AppendV5ExtHeader(raw, 0U, 1U, 256U, 256U);
        raw.append(2048, '\x00');
        raw.append(256, '\x07');
        raw.append(48, '\x33');
        raw.append(24, '\x04');
        SequentialBufferDevice sequential_device(raw);
        QVERIFY(sequential_device.isSequential());

        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, sequential_device);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::FileReadFailed);
        verify_seeded_untouched(state);
    }
}

void StateImportTest::testLoadingSingleMapFormatResetsMultiMapState()
{
    const auto seed_four_maps = [](State& state) {
        state.reset();
        std::vector<State::MapBuffer> maps(4U, State::MapBuffer(1000U, 0x20U));
        std::vector<State::ColorMapBuffer> color_maps(4U, State::ColorMapBuffer(1000U, 0x05U));
        QVERIFY(state.replaceMaps(QSize(40, 25), std::move(maps), std::move(color_maps)));
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
        state.setMapIndex(3);
        QCOMPARE(state.getMapCount(), 4);
        QCOMPARE(state.getMapIndex(), 3);
    };

    const auto verify_single_default_color_map = [](const State& state) {
        QCOMPARE(state.colorMaps().size(), static_cast<size_t>(1));
        QCOMPARE(
            state.colorMap().size(),
            static_cast<size_t>(state.mapSize().width()) * static_cast<size_t>(state.mapSize().height()));
        for (const uint8_t color : state.colorMap()) {
            QCOMPARE(color, State::TILE_COLORS_DEFAULT);
        }
    };

    // (a) Legacy .vchar64proj v3.
    {
        State state;
        seed_four_maps(state);

        StateImport::VChar64Header header { };
        std::memcpy(header.id, "VChar", 5);
        header.version = 3U;
        header.num_chars = qToLittleEndian<quint16>(256U);
        header.tile_width = 1U;
        header.tile_height = 1U;
        header.char_interleaved = 1U;
        header.map_width = qToLittleEndian<quint16>(3U);
        header.map_height = qToLittleEndian<quint16>(2U);

        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        raw.append(2048, '\x00');
        raw.append(256, '\x01');
        raw.append(6, '\x42');
        QBuffer input_buffer(&raw);

        QVERIFY(StateImport::loadVChar64(state, input_buffer).isOk());
        QCOMPARE(state.getMapCount(), 1);
        QCOMPARE(state.getMapIndex(), 0);
        QCOMPARE(state.maps().size(), static_cast<size_t>(1));
        verify_single_default_color_map(state);
    }

    // (b) Synthetic CTM v4.
    {
        State state;
        seed_four_maps(state);

        QByteArray ctm4 = BuildSyntheticCtm4(
            1U, 0U, 0U, { 1U, 2U, 3U, 4U }, 15U, 15U, 1U, 1U, 2U, 2U, 0x11U, 0x00U, 0x01U, 0x05U);
        QBuffer input_buffer(&ctm4);

        QVERIFY(StateImport::loadCTM(state, input_buffer).isOk());
        QCOMPARE(state.getMapCount(), 1);
        QCOMPARE(state.getMapIndex(), 0);
        QCOMPARE(state.maps().size(), static_cast<size_t>(1));
        verify_single_default_color_map(state);
    }

    // (c) Synthetic CTM v5.
    {
        State state;
        seed_four_maps(state);

        QByteArray ctm5 = BuildSyntheticCtm5(
            0x03U, 0U, { 1U, 2U, 3U, 4U }, 15U, 15U, 1U, 1U, 2U, 2U, 0x11U, 0x00U, 0x01U, { 0U, 1U, 2U, 3U });
        QBuffer input_buffer(&ctm5);

        QVERIFY(StateImport::loadCTM(state, input_buffer).isOk());
        QCOMPARE(state.getMapCount(), 1);
        QCOMPARE(state.getMapIndex(), 0);
        QCOMPARE(state.maps().size(), static_cast<size_t>(1));
        verify_single_default_color_map(state);
    }
}

void StateImportTest::testKoalaBoundaryLengthsRejection()
{
    for (const qsizetype too_short : { static_cast<qsizetype>(0), static_cast<qsizetype>(2), static_cast<qsizetype>(10001) }) {
        QByteArray raw(too_short, '\x00');
        QBuffer input_buffer(&raw);
        const vchar64::Result<KoalaBitmapData> load_result = StateImport::loadKoala(input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::FileTooSmall);
    }

    // Exact 10,002 bytes (valid without background byte -> bg == 0).
    {
        QByteArray raw(10002, '\x00');
        raw[0] = 0x00;
        raw[1] = 0x60;
        QBuffer input_buffer(&raw);
        const vchar64::Result<KoalaBitmapData> load_result = StateImport::loadKoala(input_buffer);
        QVERIFY(load_result.isOk());
        QCOMPARE(load_result.value().loadAddress, static_cast<uint16_t>(0x6000U));
        QCOMPARE(load_result.value().backgroundColor, static_cast<uint8_t>(0U));
    }

    // Exact 10,003 bytes (valid with bg = 0xFB -> masked to 0x0B).
    {
        QByteArray raw(10003, '\x00');
        raw[10002] = static_cast<char>(0xFBU);
        QBuffer input_buffer(&raw);
        const vchar64::Result<KoalaBitmapData> load_result = StateImport::loadKoala(input_buffer);
        QVERIFY(load_result.isOk());
        QCOMPARE(load_result.value().backgroundColor, static_cast<uint8_t>(0x0BU));
    }

    // Oversized 10,004 and 65,536 bytes -> rejected cleanly.
    for (const qsizetype too_long : { static_cast<qsizetype>(10004), static_cast<qsizetype>(65536) }) {
        QByteArray raw(too_long, '\x00');
        QBuffer input_buffer(&raw);
        const vchar64::Result<KoalaBitmapData> load_result = StateImport::loadKoala(input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
    }
}

void StateImportTest::testCtm5UnexpandedColorMode2AndClampWarnings()
{
    const auto append_le16 = [](QByteArray& output, uint16_t value) {
        uint8_t le_bytes[2] { };
        qToLittleEndian<quint16>(value, le_bytes);
        output.append(reinterpret_cast<const char*>(le_bytes), 2);
    };

    // 1. Unexpanded CTM v5 with color_mode == 2 (Per-Char): char_attribs read BEFORE tile_data.
    {
        StateImport::CTMHeader5 header { };
        std::memcpy(header.id, "CTM", 3);
        header.version = 5U;
        header.colors[0] = 0U;
        header.colors[1] = 1U;
        header.colors[2] = 2U;
        header.colors[3] = 3U;
        header.color_mode = 2U;
        header.flags = 0x01U; // Tile System ON, Expanded OFF.
        header.num_chars = qToLittleEndian<quint16>(15U); // 16 chars.
        header.num_tiles = qToLittleEndian<quint16>(3U); // 4 tiles.
        header.tile_width = 2U;
        header.tile_height = 2U;
        header.map_width = qToLittleEndian<quint16>(2U);
        header.map_height = qToLittleEndian<quint16>(2U);

        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        raw.append(16 * 8, '\xAA');
        for (uint8_t char_index = 0U; char_index < 16U; ++char_index) {
            raw.append(static_cast<char>(0xF0U | char_index));
        }
        // 4 tiles x 4 sub-cells with lead chars {3, 7, 11, 14}.
        static constexpr std::array<uint16_t, 16> kTileData = {
            3U,
            1U,
            2U,
            0U,
            7U,
            4U,
            5U,
            6U,
            11U,
            8U,
            9U,
            10U,
            14U,
            12U,
            13U,
            15U,
        };
        for (const uint16_t word : kTileData) {
            append_le16(raw, word);
        }
        for (const uint16_t cell : { uint16_t { 0U }, uint16_t { 1U }, uint16_t { 2U }, uint16_t { 3U } }) {
            append_le16(raw, cell);
        }

        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QVERIFY(state.isArbitraryTileLayout());
        QCOMPARE(state.maxTiles(), 4);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        for (int char_index = 0; char_index < 16; ++char_index) {
            QCOMPARE(state.charColors()[static_cast<size_t>(char_index)], static_cast<uint8_t>(char_index));
        }
    }

    // 2. Unexpanded CTM v5 (flags == 0x05, color_mode == 1) with num_tiles = 1,030 (> 1,024),
    //    a char index > 255 in tile_data, and a map cell >= 1,024.
    {
        StateImport::CTMHeader5 header { };
        std::memcpy(header.id, "CTM", 3);
        header.version = 5U;
        header.color_mode = 1U;
        header.flags = 0x05U;
        header.num_chars = qToLittleEndian<quint16>(15U); // 16 chars.
        header.num_tiles = qToLittleEndian<quint16>(1029U); // 1,030 tiles.
        header.tile_width = 2U;
        header.tile_height = 2U;
        header.map_width = qToLittleEndian<quint16>(2U);
        header.map_height = qToLittleEndian<quint16>(2U);

        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        raw.append(16 * 8, '\x33');
        raw.append(16, '\x00'); // char_attribs skipped.
        for (int tile_index = 0; tile_index < 1030; ++tile_index) {
            for (int sub_cell = 0; sub_cell < 4; ++sub_cell) {
                const uint16_t char_code = (tile_index == 5 && sub_cell == 2)
                    ? uint16_t { 300U }
                    : static_cast<uint16_t>((tile_index + sub_cell) % 16);
                append_le16(raw, char_code);
            }
        }
        for (int tile_index = 0; tile_index < 1030; ++tile_index) {
            raw.append(static_cast<char>(static_cast<uint8_t>(tile_index % 16)));
        }
        append_le16(raw, 0U);
        append_le16(raw, 1023U);
        append_le16(raw, 1029U); // >= 1,024 -> clamped to 1,023.
        append_le16(raw, 10U);

        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(load_result.value().warnings.size() >= 4);
        QCOMPARE(state.maxTiles(), State::kMaxArbitraryTiles);
        QCOMPARE(state.getTileCharIndex(5, 0, 1), 255);
        QCOMPARE(state.tileColors()[1023], static_cast<uint8_t>(1023U % 16U));
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 1)), 1023);
    }
}

void StateImportTest::testVChar64V5ArbitraryRoundTripAndLegacyIsolation()
{
    // 1. 300-tile 2x2 Arbitrary round-trip with 16-bit maps, PER_CHAR colors, addresses[3], and k16Bit.
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 300 }));
        for (int tile_index = 0; tile_index < 300; ++tile_index) {
            for (int y = 0; y < 2; ++y) {
                for (int x = 0; x < 2; ++x) {
                    state.setTileCharIndex(tile_index, x, y, (tile_index + x + y * 2) % 16, false);
                }
            }
            state.setTileColorDirect(tile_index, static_cast<uint8_t>((tile_index * 3 + 1) & 0x0F));
        }

        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer();
        for (size_t i = 0; i < 16U * 8U; ++i) {
            charset[i] = static_cast<uint8_t>((i * 19U + 5U) & 0xFFU);
        }
        state.setCharsetBytes(charset.data(), charset.size());

        std::vector<State::MapBuffer> maps(2U, State::MapBuffer(80U, uint16_t { 0U }));
        std::vector<State::ColorMapBuffer> color_maps(2U, State::ColorMapBuffer(80U, uint8_t { 0U }));
        for (size_t map_index = 0U; map_index < 2U; ++map_index) {
            for (size_t cell = 0U; cell < 80U; ++cell) {
                maps[map_index][cell] = static_cast<uint16_t>((map_index * 150U + cell * 3U) % 300U);
                color_maps[map_index][cell] = static_cast<uint8_t>((map_index * 5U + cell) & 0x0FU);
            }
        }
        QVERIFY(state.replaceMaps(QSize(10, 8), maps, color_maps));
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);

        State::ExportProperties export_properties { };
        export_properties.addresses[0] = 0x3800U;
        export_properties.addresses[1] = 0x4000U;
        export_properties.addresses[2] = 0xD800U;
        export_properties.addresses[3] = 0x4800U;
        export_properties.features = State::EXPORT_FEATURE_TILES | State::EXPORT_FEATURE_MAP;
        export_properties.format = State::EXPORT_FORMAT_ASM;
        export_properties.mapWidth = State::MapExportWidth::k16Bit;
        state.setExportPropertiesDirect(export_properties);

        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString path = temp_dir.filePath(QStringLiteral("arb300.vchar64proj"));

        const vchar64::Result<qint64> save_result = StateExport::saveVChar64(state, path);
        QVERIFY2(save_result.isOk(), qPrintable(save_result.isOk() ? QString() : save_result.error().detail));

        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray raw = file.readAll();
        QVERIFY(raw.size() >= 48);
        StateImport::VChar64V5ExtHeader ext_header { };
        std::memcpy(&ext_header, raw.constData() + sizeof(StateImport::VChar64Header), sizeof(ext_header));
        QCOMPARE(ext_header.tile_layout_mode, static_cast<uint8_t>(1U));
        QCOMPARE(ext_header.map_cell_width, static_cast<uint8_t>(2U));
        QCOMPARE(qFromLittleEndian<quint16>(ext_header.num_tiles), static_cast<quint16>(300U));
        QCOMPARE(qFromLittleEndian<quint16>(ext_header.colors_count), static_cast<quint16>(300U));
        QCOMPARE(qFromLittleEndian<quint16>(ext_header.address_tiles), static_cast<quint16>(0x4800U));
        QCOMPARE(ext_header.map_export_width, static_cast<uint8_t>(2U));

        State reloaded;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(reloaded, path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(reloaded.tileProperties(), state.tileProperties());
        QCOMPARE(reloaded.tileTable(), state.tileTable());
        for (int tile_index = 0; tile_index < 300; ++tile_index) {
            QCOMPARE(
                reloaded.tileColors()[static_cast<size_t>(tile_index)],
                state.tileColors()[static_cast<size_t>(tile_index)]);
        }
        QCOMPARE(reloaded.maps(), state.maps());
        QCOMPARE(reloaded.colorMaps(), state.colorMaps());
        QCOMPARE(reloaded.exportProperties(), state.exportProperties());
    }

    // 2. v1-after-Arbitrary stale-map isolation.
    {
        State state;
        QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 300 }));
        QVERIFY(state.replaceMap(QSize(10, 10), State::MapBuffer(100U, uint16_t { 299U })));

        const QString v1_path = SourcePath(QStringLiteral("tests/caren_1x2_v1.vchar64proj"));
        QVERIFY(QFileInfo::exists(v1_path));
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, v1_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QVERIFY(!state.isArbitraryTileLayout());
        QCOMPARE(state.mapSize(), QSize(40, 25));
        for (const uint16_t cell : state.map()) {
            QCOMPARE(cell, static_cast<uint16_t>(0x20U));
        }
    }

    // 3. v2-v4 256-byte color read compatibility resets slots 256..1,023 to TILE_COLORS_DEFAULT.
    {
        State state;
        for (int i = 0; i < State::TILE_COLORS_BUFFER_SIZE; ++i) {
            state.setTileColorDirect(i, 7U);
        }

        StateImport::VChar64Header header { };
        std::memcpy(header.id, "VChar", 5);
        header.version = 3U;
        header.num_chars = qToLittleEndian<quint16>(256U);
        header.tile_width = 1U;
        header.tile_height = 1U;
        header.char_interleaved = 1U;
        header.map_width = qToLittleEndian<quint16>(2U);
        header.map_height = qToLittleEndian<quint16>(2U);

        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        raw.append(2048, '\x11');
        raw.append(256, '\x05');
        raw.append(4, '\x2A');

        QBuffer input_buffer(&raw);
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY(load_result.isOk());
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(sizeof(header) + 2048 + 256 + 4));
        for (int i = 0; i < State::kLegacyTileColorsCount; ++i) {
            QCOMPARE(state.tileColors()[static_cast<size_t>(i)], static_cast<uint8_t>(0x05U));
        }
        for (int i = State::kLegacyTileColorsCount; i < State::TILE_COLORS_BUFFER_SIZE; ++i) {
            QCOMPARE(state.tileColors()[static_cast<size_t>(i)], State::TILE_COLORS_DEFAULT);
        }
    }
}

void StateImportTest::testVChar64V5ExtHeaderAdversarialRejection()
{
    const auto seed_state = [](State& state) {
        QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 10 }));
        QVERIFY(state.replaceMap(QSize(4, 3), State::MapBuffer(12U, uint16_t { 7U })));
    };
    const auto verify_seeded = [](const State& state) {
        QVERIFY(state.isArbitraryTileLayout());
        QCOMPARE(state.maxTiles(), 10);
        QCOMPARE(state.mapSize(), QSize(4, 3));
        QCOMPARE(state.map(), State::MapBuffer(12U, uint16_t { 7U }));
    };
    const auto build_v5_base = [](
                                   uint8_t tile_width,
                                   uint8_t tile_height,
                                   uint8_t interleaved,
                                   uint8_t layout_mode,
                                   uint8_t map_cell_width,
                                   uint16_t num_tiles,
                                   uint16_t colors_count,
                                   uint8_t map_export_width = 0U,
                                   uint8_t num_maps = 1U,
                                   uint16_t map_width = 2U,
                                   uint16_t map_height = 2U) {
        StateImport::VChar64Header header { };
        std::memcpy(header.id, "VChar", 5);
        header.version = 5U;
        header.num_chars = qToLittleEndian<quint16>(256U);
        header.tile_width = tile_width;
        header.tile_height = tile_height;
        header.char_interleaved = interleaved;
        header.map_width = qToLittleEndian<quint16>(map_width);
        header.map_height = qToLittleEndian<quint16>(map_height);
        header.num_maps = num_maps;

        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        AppendV5ExtHeader(raw, layout_mode, map_cell_width, num_tiles, colors_count, 0x4800U, map_export_width);
        raw.append(2048, '\x00');
        raw.append(static_cast<qsizetype>(colors_count), '\x05');
        if (layout_mode == 1U) {
            raw.append(static_cast<qsizetype>(num_tiles) * tile_width * tile_height, '\x01');
        }
        const qsizetype cells = static_cast<qsizetype>(num_maps) * map_width * map_height;
        raw.append(cells * map_cell_width, '\x00');
        raw.append(cells, '\x03');
        return raw;
    };

    // 1. tile_layout_mode > 1.
    {
        State state;
        seed_state(state);
        QByteArray raw = build_v5_base(1U, 1U, 1U, 2U, 1U, 256U, 256U);
        QBuffer input_buffer(&raw);
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        verify_seeded(state);
    }

    // 2. map_cell_width not in {1, 2}.
    for (const uint8_t bad_width : { uint8_t { 0U }, uint8_t { 3U } }) {
        State state;
        seed_state(state);
        QByteArray raw = build_v5_base(1U, 1U, 1U, 0U, bad_width, 256U, 256U);
        QBuffer input_buffer(&raw);
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        verify_seeded(state);
    }

    // 3. num_tiles == 0 or > 1,024.
    for (const uint16_t bad_tiles : { uint16_t { 0U }, uint16_t { 1025U }, uint16_t { 65535U } }) {
        State state;
        seed_state(state);
        QByteArray raw = build_v5_base(1U, 1U, 1U, 1U, 2U, bad_tiles, 256U);
        QBuffer input_buffer(&raw);
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        verify_seeded(state);
    }

    // 4. tile_layout_mode == 1 && num_tiles > 256 && map_cell_width == 1.
    {
        State state;
        seed_state(state);
        QByteArray raw = build_v5_base(2U, 2U, 1U, 1U, 1U, 300U, 300U);
        QBuffer input_buffer(&raw);
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        verify_seeded(state);
    }

    // 5. Formulaic mismatched num_tiles or Arbitrary interleaved != 1.
    {
        State state;
        seed_state(state);
        QByteArray raw_formula = build_v5_base(2U, 2U, 1U, 0U, 1U, 256U, 256U); // Expected 64.
        QBuffer formula_buffer(&raw_formula);
        const vchar64::Result<vchar64::ImportReport> formula_result = StateImport::loadVChar64(state, formula_buffer);
        QVERIFY(!formula_result.isOk());
        QCOMPARE(formula_result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        verify_seeded(state);

        QByteArray raw_arbitrary = build_v5_base(2U, 2U, 2U, 1U, 1U, 100U, 100U); // Interleaved != 1.
        QBuffer arbitrary_buffer(&raw_arbitrary);
        const vchar64::Result<vchar64::ImportReport> arbitrary_result = StateImport::loadVChar64(state, arbitrary_buffer);
        QVERIFY(!arbitrary_result.isOk());
        QCOMPARE(arbitrary_result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        verify_seeded(state);
    }

    // 6. colors_count == 0 or > 1,024.
    for (const uint16_t bad_colors : { uint16_t { 0U }, uint16_t { 1025U } }) {
        State state;
        seed_state(state);
        QByteArray raw = build_v5_base(1U, 1U, 1U, 1U, 1U, 10U, bad_colors);
        QBuffer input_buffer(&raw);
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        verify_seeded(state);
    }

    // 7. map_export_width > 2 clamps to kAuto with warning.
    {
        State state;
        QByteArray raw = build_v5_base(1U, 1U, 1U, 0U, 1U, 256U, 256U, 99U);
        QBuffer input_buffer(&raw);
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QVERIFY(!load_result.value().warnings.isEmpty());
        QCOMPARE(state.exportProperties().mapWidth, State::MapExportWidth::kAuto);
    }

    // 8. Truncated stream before VChar64V5ExtHeader & truncated _tileTable & OOM pre-check.
    {
        State state;
        seed_state(state);
        StateImport::VChar64Header header { };
        std::memcpy(header.id, "VChar", 5);
        header.version = 5U;
        header.num_chars = qToLittleEndian<quint16>(256U);
        header.tile_width = 1U;
        header.tile_height = 1U;
        header.char_interleaved = 1U;
        header.num_maps = 1U;
        QByteArray truncated_ext(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        truncated_ext.append(8, '\x00'); // Half of VChar64V5ExtHeader.
        QBuffer ext_buffer(&truncated_ext);
        const vchar64::Result<vchar64::ImportReport> ext_result = StateImport::loadVChar64(state, ext_buffer);
        QVERIFY(!ext_result.isOk());
        QCOMPARE(ext_result.error().code, vchar64::ErrorCode::FileTooSmall);
        verify_seeded(state);

        QByteArray truncated_table = build_v5_base(2U, 2U, 1U, 1U, 2U, 300U, 300U);
        truncated_table.truncate(
            static_cast<qsizetype>(sizeof(StateImport::VChar64Header) + sizeof(StateImport::VChar64V5ExtHeader))
            + 2048
            + 300
            + 50);
        QBuffer table_buffer(&truncated_table);
        const vchar64::Result<vchar64::ImportReport> table_result = StateImport::loadVChar64(state, table_buffer);
        QVERIFY(!table_result.isOk());
        QCOMPARE(table_result.error().code, vchar64::ErrorCode::FileReadFailed);
        verify_seeded(state);

        // 4 x 4096 x 4096 with map_cell_width == 2 (approaching kMaxTotalMapCells) truncated -> < 50 ms FileReadFailed.
        QByteArray huge_truncated = build_v5_base(2U, 2U, 1U, 1U, 2U, 300U, 300U, 0U, 1U, 2U, 2U);
        // Patch header for num_maps = 4, map_width = 4096, map_height = 4096.
        StateImport::VChar64Header huge_header { };
        std::memcpy(huge_header.id, "VChar", 5);
        huge_header.version = 5U;
        huge_header.num_chars = qToLittleEndian<quint16>(256U);
        huge_header.tile_width = 2U;
        huge_header.tile_height = 2U;
        huge_header.char_interleaved = 1U;
        huge_header.map_width = qToLittleEndian<quint16>(4096U);
        huge_header.map_height = qToLittleEndian<quint16>(4096U);
        huge_header.num_maps = 4U;
        std::memcpy(huge_truncated.data(), &huge_header, sizeof(huge_header));
        CountingBufferDevice huge_device(huge_truncated);
        const vchar64::Result<vchar64::ImportReport> huge_result = StateImport::loadVChar64(state, huge_device);
        QVERIFY(!huge_result.isOk());
        QCOMPARE(huge_result.error().code, vchar64::ErrorCode::FileReadFailed);
        QVERIFY(huge_device.bytes_read() <= static_cast<qint64>(huge_truncated.size()));
        verify_seeded(state);
    }
}

void StateImportTest::testCtm9TextModesAndEcm()
{
    // 1. Text_HR + Per-project global color (color_method == 0) + 1x1 Formulaic (TILESYS == false).
    {
        SyntheticCtm9Options options;
        options.display_mode = 0U;
        options.color_method = 0U;
        options.has_tile_system = false;
        options.bg_colors = { 0xF6U, 0xF2U, 0xF5U, 0xF9U }; // High nibbles must be masked.
        options.proj_colors = { 0xFEU, 0x00U, 0x00U };
        options.num_chars = 8U;
        options.map_width = 3U;
        options.map_height = 2U;
        options.map_cells = { 0U, 1U, 2U, 3U, 4U, 5U };

        QByteArray raw = BuildSyntheticCtm9(options);
        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(load_result.value().warnings.isEmpty());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
        QVERIFY(!state.isArbitraryTileLayout());
        QCOMPARE(state.tileProperties().size, QSize(1, 1));
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND), 6);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_MULTICOLOR1), 2);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_MULTICOLOR2), 5);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 9);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_FOREGROUND), 14);
        QCOMPARE(state.mapSize(), QSize(3, 2));
        QCOMPARE(state.getTileIndexFromMap(QPoint(2, 1)), 5);
        QCOMPARE(state.getKeyboardMapping(), State::KEYBOARD_MAPPING_C64);
    }

    // 2. Text_MC + Per-tile color (color_method == 1) + 2x2 Arbitrary Tile System.
    {
        SyntheticCtm9Options options;
        options.display_mode = 1U;
        options.color_method = 1U;
        options.has_tile_system = true;
        options.bg_colors = { 0U, 11U, 12U, 15U };
        options.proj_colors = { 1U, 0U, 0U };
        options.num_chars = 16U;
        options.num_tiles = 3U;
        options.tile_width = 2U;
        options.tile_height = 2U;
        options.tile_data = {
            0U,
            1U,
            2U,
            3U,
            4U,
            5U,
            6U,
            7U,
            8U,
            9U,
            10U,
            11U,
        };
        options.tile_colors = { 0xFAU, 0xF3U, 0xFDU };
        options.tile_names = { QByteArray("Ground"), QByteArray("Wall"), QByteArray("") };
        options.map_width = 2U;
        options.map_height = 2U;
        options.map_cells = { 0U, 1U, 2U, 1U };

        QByteArray raw = BuildSyntheticCtm9(options);
        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(load_result.value().warnings.isEmpty());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_TILE);
        QVERIFY(state.isArbitraryTileLayout());
        QCOMPARE(state.tileProperties().size, QSize(2, 2));
        QCOMPARE(state.maxTiles(), 3);
        QCOMPARE(state.getTileCharIndex(1, 1, 1), 7);
        QCOMPARE(state.tileColors()[0], static_cast<uint8_t>(0x0AU));
        QCOMPARE(state.tileColors()[1], static_cast<uint8_t>(0x03U));
        QCOMPARE(state.tileColors()[2], static_cast<uint8_t>(0x0DU));
        QCOMPARE(state.getTileName(0), QStringLiteral("Ground"));
        QCOMPARE(state.getTileName(1), QStringLiteral("Wall"));
        QVERIFY(state.getTileName(2).isEmpty());
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 1)), 2);
    }

    // 3. Text_EC + Per-char color (color_method == 2) + 1x1 lossless PER_CHAR_DEF.
    {
        SyntheticCtm9Options options;
        options.display_mode = 2U;
        options.color_method = 2U;
        options.has_tile_system = false;
        options.bg_colors = { 0U, 6U, 2U, 5U };
        options.proj_colors = { 1U, 0U, 0U };
        options.num_chars = 4U;
        options.char_colors = { 1U, 7U, 10U, 14U };
        options.map_width = 2U;
        options.map_height = 1U;
        options.map_cells = { 0U, 3U };

        QByteArray raw = BuildSyntheticCtm9(options);
        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(load_result.value().warnings.isEmpty());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_EXTENDED_COLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND), 0);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_MULTICOLOR1), 6);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_MULTICOLOR2), 2);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 5);
        QCOMPARE(state.charColors()[0], static_cast<uint8_t>(1U));
        QCOMPARE(state.charColors()[1], static_cast<uint8_t>(7U));
        QCOMPARE(state.charColors()[2], static_cast<uint8_t>(10U));
        QCOMPARE(state.charColors()[3], static_cast<uint8_t>(14U));
    }

    // 4. Text_EC + Per-char color (color_method == 2) + 2x2 Arbitrary -> lossless PER_CHAR_DEF (zero warnings).
    {
        SyntheticCtm9Options options;
        options.display_mode = 2U;
        options.color_method = 2U;
        options.has_tile_system = true;
        options.bg_colors = { 0U, 4U, 8U, 12U };
        options.num_chars = 256U;
        options.charset_bytes.assign(256U * 8U, 0x00U);
        for (size_t row = 0U; row < 8U; ++row) {
            options.charset_bytes[1U * 8U + row] = 0xFFU;
        }
        options.char_colors.assign(256U, 1U);
        options.char_colors[0x00U] = 3U;
        options.char_colors[0x40U] = 7U;
        options.char_colors[0x81U] = 10U;
        options.char_colors[0x02U] = 5U;

        options.num_tiles = 3U;
        options.tile_width = 2U;
        options.tile_height = 2U;
        options.tile_data = {
            0x00U,
            0x00U,
            0x00U,
            0x81U,
            0x00U,
            0x40U,
            0x40U,
            0x40U,
            0x02U,
            0x02U,
            0x02U,
            0x02U,
        };
        options.map_width = 3U;
        options.map_height = 1U;
        options.map_cells = { 0U, 1U, 2U };

        QByteArray raw = BuildSyntheticCtm9(options);
        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(load_result.value().warnings.isEmpty());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_EXTENDED_COLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.charColors()[0x00U], static_cast<uint8_t>(3U));
        QCOMPARE(state.charColors()[0x40U], static_cast<uint8_t>(7U));
        QCOMPARE(state.charColors()[0x81U], static_cast<uint8_t>(10U));
        QCOMPARE(state.charColors()[0x02U], static_cast<uint8_t>(5U));
    }
}

void StateImportTest::testCtm9BitmapModesNative()
{
    // 1. Bitmap_HR (stride 2: VmxLo, VmxHi), TILESYS == false, 1,000 chars, COLR_METH == 2 (lossless).
    {
        SyntheticCtm9Options options;
        options.display_mode = 3U; // Bitmap_HR.
        options.color_method = 2U; // Per-char.
        options.has_tile_system = false;
        options.bg_colors = { 0U, 2U, 3U, 4U };
        options.proj_colors = { 14U, 6U, 1U }; // CmxLo=14, VmxLo=6, VmxHi=1.
        options.num_chars = 1000U;
        options.charset_bytes.assign(1000U * 8U, 0x00U);
        options.charset_bytes[999U * 8U + 0U] = 0xC3U;
        options.char_colors.resize(1000U * 2U, 0U);
        for (size_t i = 0U; i < 1000U; ++i) {
            options.char_colors[i * 2U + 0U] = static_cast<uint8_t>((i + 1U) & 0x0FU); // VmxLo.
            options.char_colors[i * 2U + 1U] = static_cast<uint8_t>((i + 7U) & 0x0FU); // VmxHi.
        }
        options.map_width = 40U;
        options.map_height = 25U;
        options.map_cells.resize(1000U, 0U);
        for (size_t i = 0U; i < 1000U; ++i) {
            options.map_cells[i] = static_cast<uint16_t>(i);
        }

        QByteArray raw = BuildSyntheticCtm9(options);
        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(load_result.value().warnings.isEmpty());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_HIRES);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.activeCharCount(), 1000);
        QCOMPARE(state.maxTiles(), 1000);
        QCOMPARE(state.charset()[999U * 8U], uint8_t { 0xC3U });
        QCOMPARE(state.getTileIndexFromMap(QPoint(39, 24)), 999);
        const uint8_t expected_screen_999 = static_cast<uint8_t>((((999U + 7U) & 0x0FU) << 4U) | ((999U + 1U) & 0x0FU));
        QCOMPARE(state.getScreenColorForChar(999), expected_screen_999);
        // Bitmap pens come from proj_colors[3]: VmxHi=proj[2], VmxLo=proj[1], CmxLo=proj[0].
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND), 0);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_MULTICOLOR1), 1);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_MULTICOLOR2), 6);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_FOREGROUND), 14);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 4);
    }

    // 2. Bitmap_MC (stride 3: CmxLo, VmxLo, VmxHi), TILESYS == true, COLR_METH == 1 (per-tile).
    {
        SyntheticCtm9Options options;
        options.display_mode = 4U; // Bitmap_MC.
        options.color_method = 1U; // Per-tile.
        options.has_tile_system = true;
        options.bg_colors = { 6U, 0U, 0U, 9U };
        options.proj_colors = { 13U, 5U, 10U };
        options.num_chars = 320U;
        options.charset_bytes.assign(320U * 8U, 0x55U);
        options.num_tiles = 4U;
        options.tile_width = 2U;
        options.tile_height = 2U;
        options.tile_data = {
            0U,
            1U,
            2U,
            3U,
            300U,
            301U,
            302U,
            319U,
            10U,
            11U,
            12U,
            13U,
            20U,
            21U,
            22U,
            23U,
        };
        options.tile_colors = {
            14U,
            2U,
            7U, // Tile 0: CmxLo=14, VmxLo=2, VmxHi=7 -> scr=0x72.
            15U,
            3U,
            8U, // Tile 1: CmxLo=15, VmxLo=3, VmxHi=8 -> scr=0x83.
            1U,
            4U,
            9U,
            0U,
            5U,
            10U,
        };
        options.map_width = 2U;
        options.map_height = 2U;
        options.map_cells = { 0U, 1U, 2U, 3U };

        QByteArray raw = BuildSyntheticCtm9(options);
        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(load_result.value().warnings.isEmpty());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_TILE);
        QVERIFY(state.isArbitraryTileLayout());
        QCOMPARE(state.activeCharCount(), 320);
        QCOMPARE(state.maxTiles(), 4);
        QCOMPARE(state.getTileCharIndex(1, 1, 1), 319);
        QCOMPARE(state.tileColors()[0], uint8_t { 14U });
        QCOMPARE(state.getScreenColorForTile(0), uint8_t { 0x72U });
        QCOMPARE(state.tileColors()[1], uint8_t { 15U });
        QCOMPARE(state.getScreenColorForTile(1), uint8_t { 0x83U });
    }

    // 3. Bitmap_MC, TILESYS == true, COLR_METH == 2 -> lossless PER_CHAR_DEF (zero warnings).
    {
        SyntheticCtm9Options options;
        options.display_mode = 4U;
        options.color_method = 2U;
        options.has_tile_system = true;
        options.num_chars = 4U;
        options.charset_bytes.assign(4U * 8U, 0x00U);
        options.charset_bytes[1U * 8U] = 0xFFU;
        options.charset_bytes[2U * 8U] = 0xAAU;
        options.charset_bytes[3U * 8U] = 0x55U;
        options.char_colors = {
            1U,
            0U,
            0U, // Char 0.
            2U,
            3U,
            4U, // Char 1.
            12U,
            4U,
            9U, // Char 2.
            12U,
            4U,
            9U, // Char 3.
        };
        options.num_tiles = 1U;
        options.tile_width = 2U;
        options.tile_height = 2U;
        options.tile_data = { 0U, 1U, 2U, 3U };
        options.map_width = 1U;
        options.map_height = 1U;
        options.map_cells = { 0U };

        QByteArray raw = BuildSyntheticCtm9(options);
        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QVERIFY(load_result.value().warnings.isEmpty());
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.charColors()[0], uint8_t { 1U });
        QCOMPARE(state.getScreenColorForChar(0), uint8_t { 0x00U });
        QCOMPARE(state.charColors()[1], uint8_t { 2U });
        QCOMPARE(state.getScreenColorForChar(1), uint8_t { 0x43U });
        QCOMPARE(state.charColors()[2], uint8_t { 12U });
        QCOMPARE(state.getScreenColorForChar(2), uint8_t { 0x94U });
        QCOMPARE(state.charColors()[3], uint8_t { 12U });
        QCOMPARE(state.getScreenColorForChar(3), uint8_t { 0x94U });
    }

    // 4. Bitmap_HR COLR_METH == 0 (GLOBAL) and >4096 chars clamping + stream alignment.
    {
        SyntheticCtm9Options options;
        options.display_mode = 3U;
        options.color_method = 0U;
        options.has_tile_system = false;
        options.proj_colors = { 5U, 2U, 11U };
        options.num_chars = 4100U; // > kMaxBitmapChars (4096).
        options.charset_bytes.assign(4100U * 8U, 0x33U);
        options.map_width = 2U;
        options.map_height = 1U;
        options.map_cells = { 4095U, 4099U };

        QByteArray raw = BuildSyntheticCtm9(options);
        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
        QCOMPARE(state.activeCharCount(), State::kMaxBitmapChars);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 4095);
        QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), 4095);
        QVERIFY(load_result.value().warnings.size() >= 2);
    }

    // 5. Truncated Bitmap color block -> FileReadFailed with untouched state.
    {
        State state;
        QVERIFY(state.replaceMap(QSize(3, 3), State::MapBuffer(9U, uint16_t { 5U })));
        SyntheticCtm9Options options;
        options.display_mode = 4U;
        options.color_method = 2U;
        options.has_tile_system = false;
        options.num_chars = 8U;
        QByteArray raw = BuildSyntheticCtm9(options);
        // Truncate inside the 8*3=24-byte charset color block.
        raw.truncate(19 + 2 + 2 + 64 + 2 + 8 + 2 + 10);
        QBuffer input_buffer(&raw);
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::FileReadFailed);
        QCOMPARE(state.mapSize(), QSize(3, 3));
        QCOMPARE(state.map(), State::MapBuffer(9U, uint16_t { 5U }));
    }
}

void StateImportTest::testCtm9ClampingAndTileNames()
{
    SyntheticCtm9Options options;
    options.display_mode = 1U; // Text_MC.
    options.color_method = 2U; // Per-char.
    options.has_tile_system = true;
    options.num_chars = 300U; // > 256.
    options.charset_bytes.resize(300U * 8U, 0xEEU);
    std::fill_n(options.charset_bytes.begin(), 256U * 8U, static_cast<uint8_t>(0xA5U));
    options.char_colors.assign(300U, 0x09U);

    options.num_tiles = 1030U; // > 1024.
    options.tile_width = 2U;
    options.tile_height = 2U;
    options.tile_data.resize(1030U * 4U, 0U);
    for (size_t tile_index = 0U; tile_index < 1030U; ++tile_index) {
        for (size_t sub_cell = 0U; sub_cell < 4U; ++sub_cell) {
            options.tile_data[tile_index * 4U + sub_cell] = (tile_index == 5U && sub_cell == 2U)
                ? uint16_t { 300U }
                : static_cast<uint16_t>((tile_index + sub_cell) % 16U);
        }
    }

    // Populate variable-length, empty, and 32-char tile names exceeding 4,096 total bytes
    // so SkipCtm9TileNames exercises multi-chunk reads and exact overshoot rewind.
    options.tile_names.reserve(1030U);
    for (size_t tile_index = 0U; tile_index < 1030U; ++tile_index) {
        if ((tile_index % 3U) == 0U) {
            options.tile_names.emplace_back(); // Empty NUL-only name.
        } else if ((tile_index % 3U) == 1U) {
            options.tile_names.emplace_back("Tile_Name_0123456789_ABCDEFGHIJK"); // 32 chars.
        } else {
            options.tile_names.emplace_back("Short");
        }
    }

    options.map_width = 2U;
    options.map_height = 2U;
    options.map_cells = { 0U, 1023U, 1029U, 10U };

    QByteArray raw = BuildSyntheticCtm9(options);
    QBuffer input_buffer(&raw);
    State state;
    const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
    QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
    QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
    QVERIFY(load_result.value().warnings.size() >= 5);
    for (const uint8_t byte : state.charset()) {
        QCOMPARE(byte, static_cast<uint8_t>(0xA5U));
    }
    QCOMPARE(state.maxTiles(), State::kMaxArbitraryTiles);
    QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
    QCOMPARE(state.charColors()[0], uint8_t { 0x09U });
    QVERIFY(state.getTileName(0).isEmpty());
    QCOMPARE(state.getTileName(1), QStringLiteral("Tile_Name_0123456789_ABCDEFGHIJK"));
    QCOMPARE(state.getTileName(2), QStringLiteral("Short"));
    QCOMPARE(state.getTileName(1021), QStringLiteral("Tile_Name_0123456789_ABCDEFGHIJK"));
    QCOMPARE(state.getTileName(1022), QStringLiteral("Short"));
    QVERIFY(state.getTileName(1023).isEmpty());
    QCOMPARE(state.getTileCharIndex(5, 0, 1), 255);
    QCOMPARE(state.getTileIndexFromMap(QPoint(0, 1)), 1023);
    QCOMPARE(state.getTileIndexFromMap(QPoint(1, 1)), 10);
}

void StateImportTest::testCtm9AdversarialAndMalformedStreams()
{
    const auto seed_state = [](State& state) {
        QVERIFY(state.setTilePropertiesDirect({ QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 10 }));
        QVERIFY(state.replaceMap(QSize(4, 3), State::MapBuffer(12U, uint16_t { 7U })));
    };
    const auto verify_seeded = [](const State& state) {
        QVERIFY(state.isArbitraryTileLayout());
        QCOMPARE(state.maxTiles(), 10);
        QCOMPARE(state.mapSize(), QSize(4, 3));
        QCOMPARE(state.map(), State::MapBuffer(12U, uint16_t { 7U }));
    };

    // 1. Truncated < 19-byte header -> FileTooSmall.
    {
        State state;
        seed_state(state);
        QByteArray raw("CTM\x09", 4);
        raw.append(14, '\x00'); // 18 bytes total.
        QBuffer input_buffer(&raw);
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::FileTooSmall);
        verify_seeded(state);
    }

    // 2. Bad block marker ($DA $B9 and $00 $B0) -> InvalidMagic.
    {
        State state;
        seed_state(state);
        SyntheticCtm9Options options;
        QByteArray bad_tag = BuildSyntheticCtm9(options);
        bad_tag[19 + 1] = static_cast<char>(0xB9U);
        QBuffer tag_buffer(&bad_tag);
        const vchar64::Result<vchar64::ImportReport> tag_result = StateImport::loadCTM(state, tag_buffer);
        QVERIFY(!tag_result.isOk());
        QCOMPARE(tag_result.error().code, vchar64::ErrorCode::InvalidMagic);
        verify_seeded(state);

        QByteArray bad_magic = BuildSyntheticCtm9(options);
        bad_magic[19] = static_cast<char>(0x00U);
        QBuffer magic_buffer(&bad_magic);
        const vchar64::Result<vchar64::ImportReport> magic_result = StateImport::loadCTM(state, magic_buffer);
        QVERIFY(!magic_result.isOk());
        QCOMPARE(magic_result.error().code, vchar64::ErrorCode::InvalidMagic);
        verify_seeded(state);
    }

    // 3. Out-of-bounds display_mode == 5, color_method == 3, color_method == 1 without TILESYS.
    {
        State state;
        seed_state(state);

        SyntheticCtm9Options bad_mode;
        bad_mode.display_mode = 5U;
        QByteArray raw_mode = BuildSyntheticCtm9(bad_mode);
        QBuffer mode_buffer(&raw_mode);
        const vchar64::Result<vchar64::ImportReport> mode_result = StateImport::loadCTM(state, mode_buffer);
        QVERIFY(!mode_result.isOk());
        QCOMPARE(mode_result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        verify_seeded(state);

        SyntheticCtm9Options bad_color;
        bad_color.color_method = 3U;
        QByteArray raw_color = BuildSyntheticCtm9(bad_color);
        QBuffer color_buffer(&raw_color);
        const vchar64::Result<vchar64::ImportReport> color_result = StateImport::loadCTM(state, color_buffer);
        QVERIFY(!color_result.isOk());
        QCOMPARE(color_result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        verify_seeded(state);

        SyntheticCtm9Options per_tile_no_sys;
        per_tile_no_sys.color_method = 1U;
        per_tile_no_sys.has_tile_system = false;
        QByteArray raw_no_sys = BuildSyntheticCtm9(per_tile_no_sys);
        QBuffer no_sys_buffer(&raw_no_sys);
        const vchar64::Result<vchar64::ImportReport> no_sys_result = StateImport::loadCTM(state, no_sys_buffer);
        QVERIFY(!no_sys_result.isOk());
        QCOMPARE(no_sys_result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        verify_seeded(state);
    }

    // 4. Invalid tile dimensions (0x2, 33x2, 2x33) -> InvalidDimensions.
    for (const std::pair<uint8_t, uint8_t> bad_dimensions : {
             std::pair<uint8_t, uint8_t> { 0U, 2U },
             std::pair<uint8_t, uint8_t> { static_cast<uint8_t>(State::MAX_TILE_WIDTH + 1), 2U },
             std::pair<uint8_t, uint8_t> { 2U, static_cast<uint8_t>(State::MAX_TILE_HEIGHT + 1) },
         }) {
        State state;
        seed_state(state);
        SyntheticCtm9Options options;
        options.has_tile_system = true;
        options.num_tiles = 1U;
        options.tile_width = bad_dimensions.first;
        options.tile_height = bad_dimensions.second;
        QByteArray raw = BuildSyntheticCtm9(options);
        QBuffer input_buffer(&raw);
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::InvalidDimensions);
        verify_seeded(state);
    }

    // 5. Crafted OOM map (4096x4096) on a tiny stream -> FileReadFailed pre-allocation.
    {
        State state;
        seed_state(state);
        SyntheticCtm9Options options;
        options.num_chars = 1U;
        options.map_width = 1U;
        options.map_height = 1U;
        QByteArray raw = BuildSyntheticCtm9(options);
        // Patch map_width and map_height at the map block header (6 bytes before end: 4B dims + 2B cell).
        const qsizetype map_dimensions_offset = raw.size() - 6;
        qToLittleEndian<quint16>(4096U, reinterpret_cast<uchar*>(raw.data() + map_dimensions_offset));
        qToLittleEndian<quint16>(4096U, reinterpret_cast<uchar*>(raw.data() + map_dimensions_offset + 2));
        const qint64 expected_stop_pos = static_cast<qint64>(map_dimensions_offset + 4);
        raw.append(62, '\x55'); // 64 trailing map payload bytes that must remain unread.
        CountingBufferDevice device(raw);
        QVERIFY(device.open(QIODevice::ReadOnly | QIODevice::Unbuffered));
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, device);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::FileReadFailed);
        // loadCTM() peeks the 4-byte magic/version header and rewinds before dispatching to LoadCtm9().
        QCOMPARE(device.pos(), expected_stop_pos);
        QCOMPARE(device.bytes_read(), expected_stop_pos + 4);
        verify_seeded(state);
    }

    // 6. Missing NUL terminator in TILENAMES -> FileReadFailed without infinite loop.
    {
        State state;
        seed_state(state);
        SyntheticCtm9Options options;
        options.has_tile_system = true;
        options.num_chars = 4U;
        options.num_tiles = 2U;
        options.tile_width = 1U;
        options.tile_height = 1U;
        options.tile_names = { QByteArray("Alpha"), QByteArray("Beta") };
        QByteArray raw = BuildSyntheticCtm9(options);
        // Replace all bytes after the tile-names block marker with non-NUL ASCII and truncate.
        const qsizetype alpha_pos = raw.indexOf("Alpha");
        QVERIFY(alpha_pos > 0);
        raw.truncate(alpha_pos);
        raw.append(64, 'X');
        QBuffer input_buffer(&raw);
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::FileReadFailed);
        verify_seeded(state);
    }
}

void StateImportTest::testCtm9LocalCorpusIfConfigured()
{
    const QString corpus_dir = qEnvironmentVariable("VCHAR64_CTM9_CORPUS_DIR");
    if (corpus_dir.isEmpty()) {
        QSKIP("VCHAR64_CTM9_CORPUS_DIR is not set; skipping local CharPad Pro CTM9 corpus check.");
    }

    const std::array<QString, 2> subdirs = {
        QStringLiteral("Examples (CTM9)"),
        QStringLiteral("Examples (key maps)"),
    };

    int text_count = 0;
    int bitmap_count = 0;
    bool checked_cactus = false;
    bool checked_excursion = false;
    bool checked_floor_kit = false;
    bool checked_ecm_invaders = false;

    for (const QString& subdir : subdirs) {
        const QString root_path = QDir(corpus_dir).filePath(subdir);
        QVERIFY2(QDir(root_path).exists(), qPrintable(root_path));

        QDirIterator iterator(root_path, { QStringLiteral("*.ctm") }, QDir::Files, QDirIterator::Subdirectories);
        while (iterator.hasNext()) {
            const QString file_path = iterator.next();
            QFile probe(file_path);
            QVERIFY2(probe.open(QIODevice::ReadOnly), qPrintable(file_path));
            const QByteArray prefix = probe.read(5);
            QCOMPARE(prefix.size(), static_cast<qsizetype>(5));
            const uint8_t display_mode = static_cast<uint8_t>(prefix[4]);
            probe.close();

            State state;
            const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, file_path);
            QVERIFY2(
                load_result.isOk(),
                qPrintable(QStringLiteral("%1: %2").arg(file_path, load_result.isOk() ? QString() : load_result.error().detail)));
            QCOMPARE(load_result.value().bytesRead, QFileInfo(file_path).size());
            for (const QString& warning : load_result.value().warnings) {
                QVERIFY2(
                    !warning.contains(QStringLiteral("Collapsed mixed per-character colors")),
                    qPrintable(QStringLiteral("%1 emitted mixed-color warning: %2").arg(file_path, warning)));
            }
            QCOMPARE(state.getUndoStack()->count(), 0);
            QCOMPARE(
                state.map().size(),
                static_cast<size_t>(state.mapSize().width()) * static_cast<size_t>(state.mapSize().height()));
            for (const uint8_t color : state.tileColors()) {
                QVERIFY(color <= 0x0FU);
            }
            for (const uint8_t color : state.charColors()) {
                QVERIFY(color <= 0x0FU);
            }
            for (const uint8_t material : state.charMaterials()) {
                QVERIFY(material <= State::kMaxCharMaterial);
            }

            const QString base_name = QFileInfo(file_path).fileName();
            if (base_name == QStringLiteral("Cactus (4x4).ctm")) {
                QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_TILE);
                QVERIFY(state.hasNonDefaultTileNames());
                checked_cactus = true;
            } else if (base_name == QStringLiteral("Excursion (4x4).ctm")) {
                QVERIFY(state.hasNonDefaultCharMaterials());
                checked_excursion = true;
            } else if (base_name == QStringLiteral("Floor Kit S1 (4x4).ctm")) {
                QVERIFY(state.hasNonDefaultTileNames());
                checked_floor_kit = true;
            } else if (base_name == QStringLiteral("ECM Invaders (2x2).ctm")) {
                QCOMPARE(state.characterMode(), State::CHARACTER_MODE_EXTENDED_COLOR);
                QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
                QVERIFY(state.hasNonDefaultCharColors());
                checked_ecm_invaders = true;
            }

            if (display_mode == 3U || display_mode == 4U) {
                QVERIFY(state.isBitmapMode());
                QCOMPARE(
                    state.characterMode(),
                    display_mode == 3U
                        ? State::CHARACTER_MODE_BITMAP_HIRES
                        : State::CHARACTER_MODE_BITMAP_MULTICOLOR);
                QCOMPARE(state.screenColorMaps().size(), state.maps().size());
                ++bitmap_count;
            } else {
                QVERIFY(!state.isBitmapMode());
                QVERIFY(!state.hasAnyScreenColorMap());
                ++text_count;
            }
        }
    }

    QCOMPARE(text_count, 363);
    QCOMPARE(bitmap_count, 170);
    QCOMPARE(text_count + bitmap_count, 533);
    QVERIFY(checked_cactus);
    QVERIFY(checked_excursion);
    QVERIFY(checked_floor_kit);
    QVERIFY(checked_ecm_invaders);
}

void StateImportTest::testVChar64V6BitmapImportValidationAndAdversarialRejection()
{
    const auto build_v6_payload = [](uint8_t version,
                                      uint8_t vic_res,
                                      uint16_t num_chars,
                                      uint8_t layout_mode,
                                      uint8_t map_cell_width,
                                      uint16_t num_tiles,
                                      uint16_t colors_count,
                                      uint8_t tile_table_width,
                                      uint8_t has_screen_colors,
                                      uint8_t export_features,
                                      uint16_t map_width,
                                      uint16_t map_height) {
        StateImport::VChar64Header header { };
        std::memcpy(header.id, "VChar", 5);
        header.version = version;
        header.vic_res = vic_res;
        header.num_chars = qToLittleEndian<quint16>(num_chars);
        header.tile_width = 1U;
        header.tile_height = 1U;
        header.char_interleaved = 1U;
        header.color_mode = 2U;
        header.map_width = qToLittleEndian<quint16>(map_width);
        header.map_height = qToLittleEndian<quint16>(map_height);
        header.export_features = export_features;
        header.num_maps = 1U;

        StateImport::VChar64V5ExtHeader ext_header = MakeV5ExtHeader(
            layout_mode,
            map_cell_width,
            num_tiles,
            colors_count);
        if (version >= 6U) {
            ext_header.reserved[0] = tile_table_width;
            ext_header.reserved[1] = has_screen_colors;
            qToLittleEndian<quint16>(0x4E00U, &ext_header.reserved[2]);
        }

        QByteArray output;
        output.append(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        output.append(reinterpret_cast<const char*>(&ext_header), static_cast<qsizetype>(sizeof(ext_header)));
        output.append(static_cast<qsizetype>(num_chars) * 8, static_cast<char>(0x22U));
        output.append(static_cast<qsizetype>(colors_count), static_cast<char>(0x0AU));
        if (layout_mode == 1U) {
            for (uint16_t tile_index = 0U; tile_index < num_tiles; ++tile_index) {
                if (tile_table_width == 2U) {
                    AppendCtm9Le16(output, static_cast<uint16_t>(tile_index % std::max<uint16_t>(1U, num_chars)));
                } else {
                    output.append(static_cast<char>(tile_index & 0xFFU));
                }
            }
        }
        const size_t cells = static_cast<size_t>(map_width) * static_cast<size_t>(map_height);
        for (size_t i = 0U; i < cells; ++i) {
            if (map_cell_width == 2U) {
                AppendCtm9Le16(output, static_cast<uint16_t>(i % std::max<uint16_t>(1U, num_tiles)));
            } else {
                output.append(static_cast<char>(i & 0xFFU));
            }
        }
        output.append(static_cast<qsizetype>(cells), static_cast<char>(0x0CU)); // Color map.
        if (version >= 6U && has_screen_colors == 1U) {
            output.append(static_cast<qsizetype>(colors_count), static_cast<char>(0x74U)); // Tile screen colors.
            output.append(static_cast<qsizetype>(cells), static_cast<char>(0x93U)); // Screen color map.
        }
        return output;
    };

    // 1. v5 rejects vic_res == 3 and masks EXPORT_FEATURE_SCREEN_COLORS (0x80).
    {
        State state;
        QByteArray bad_v5 = build_v6_payload(5U, 3U, 256U, 0U, 1U, 256U, 256U, 0U, 0U, 0xFFU, 2U, 2U);
        QBuffer input_buffer(&bad_v5);
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);

        QByteArray ok_v5 = build_v6_payload(5U, 0U, 256U, 0U, 1U, 256U, 256U, 0U, 0U, 0xFFU, 2U, 2U);
        QBuffer ok_buffer(&ok_v5);
        const vchar64::Result<vchar64::ImportReport> ok_result = StateImport::loadVChar64(state, ok_buffer);
        QVERIFY(ok_result.isOk());
        QCOMPARE(state.exportProperties().features, static_cast<uint16_t>(State::EXPORT_FEATURE_V5_VALID_MASK));
    }

    // 2. v6 Formulaic Bitmap_HR with 1,000 chars, 16-bit map cells, has_screen_colors=1, feature 0xFF.
    {
        State state;
        QByteArray raw = build_v6_payload(6U, 3U, 1000U, 0U, 2U, 1000U, 1000U, 2U, 1U, 0xFFU, 2U, 2U);
        QBuffer input_buffer(&raw);
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_HIRES);
        QCOMPARE(state.activeCharCount(), 1000);
        QCOMPARE(state.maxTiles(), 1000);
        QCOMPARE(state.exportProperties().features, static_cast<uint16_t>(State::EXPORT_FEATURE_V6_VALID_MASK));
        QCOMPARE(state.exportProperties().addresses[4], uint16_t { 0x4E00U });
        QCOMPARE(state.getScreenColorForTile(999), uint8_t { 0x74U });
        QCOMPARE(state.getScreenColorFromMap(0, QPoint(0, 0)), 0x93);
    }

    // 3. v6 Arbitrary Bitmap_MC with 4,096 tiles & chars, 16-bit tile table, has_screen_colors=0.
    {
        State state;
        QByteArray raw = build_v6_payload(6U, 4U, 4096U, 1U, 2U, 4096U, 4096U, 2U, 0U, 0x87U, 1U, 1U);
        QBuffer input_buffer(&raw);
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(state.activeCharCount(), 4096);
        QCOMPARE(state.maxTiles(), 4096);
        QCOMPARE(state.getTileCharIndex(4095, 0, 0), 4095);
    }

    // 4. Adversarial rejections: bad tile_table_cell_width, bad has_screen_colors, Formulaic >256 with 8-bit map,
    //    num_chars == 0, truncated screen colors.
    const auto assert_rejected = [](QByteArray raw, vchar64::ErrorCode expected_code) {
        State state;
        QVERIFY(state.replaceMap(QSize(3, 3), State::MapBuffer(9U, uint16_t { 2U })));
        QBuffer input_buffer(&raw);
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, expected_code);
        QCOMPARE(state.mapSize(), QSize(3, 3));
    };

    assert_rejected(build_v6_payload(6U, 3U, 300U, 0U, 2U, 300U, 300U, 3U, 1U, 0x80U, 2U, 2U), vchar64::ErrorCode::HeaderOutOfBounds);
    assert_rejected(build_v6_payload(6U, 3U, 300U, 0U, 2U, 300U, 300U, 2U, 2U, 0x80U, 2U, 2U), vchar64::ErrorCode::HeaderOutOfBounds);
    assert_rejected(build_v6_payload(6U, 3U, 300U, 0U, 1U, 300U, 300U, 2U, 1U, 0x80U, 2U, 2U), vchar64::ErrorCode::HeaderOutOfBounds);
    assert_rejected(build_v6_payload(6U, 3U, 0U, 0U, 1U, 1U, 1U, 1U, 1U, 0x80U, 2U, 2U), vchar64::ErrorCode::HeaderOutOfBounds);

    QByteArray truncated_screen = build_v6_payload(6U, 3U, 300U, 0U, 2U, 300U, 300U, 2U, 1U, 0x80U, 2U, 2U);
    truncated_screen.chop(2);
    assert_rejected(truncated_screen, vchar64::ErrorCode::FileReadFailed);

    // 5. v6 Bitmap modes (Bitmap_HR and Bitmap_MC) declaring TILE_LAYOUT_FORMULA_SHEET
    //    must fail early at header validation with HeaderOutOfBounds and leave State unmodified.
    constexpr qint64 kV6HeaderPairBytes = static_cast<qint64>(
        sizeof(StateImport::VChar64Header) + sizeof(StateImport::VChar64V5ExtHeader));
    for (const uint8_t bitmap_vic_res : {
             static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_HIRES),
             static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR),
         }) {
        State state;
        QVERIFY(SeedIsolationState(state));
        const QByteArray raw_bitmap_sheet = build_v6_payload(
            6U,
            bitmap_vic_res,
            256U,
            static_cast<uint8_t>(State::TILE_LAYOUT_FORMULA_SHEET),
            1U,
            256U,
            256U,
            1U,
            1U,
            0x80U,
            3U,
            2U);
        CountingBufferDevice counting_device(raw_bitmap_sheet);
        QVERIFY(counting_device.open(QIODevice::ReadOnly | QIODevice::Unbuffered));
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, counting_device);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        QCOMPARE(counting_device.bytes_read(), kV6HeaderPairBytes);
        QCOMPARE(counting_device.pos(), kV6HeaderPairBytes);
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
        const QString isolation_error = DescribeIsolationStateMismatch(state);
        QVERIFY2(isolation_error.isEmpty(), qPrintable(isolation_error));
    }
}

void StateImportTest::testCtm4AndCtm5IntoReusedBitmapStateClearsScreenColorMapsAndSavesV5()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    const auto init_bitmap_state = [](State& state) {
        const State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(512);
        const State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer(512);
        const State::TileScreenColorsBuffer screen_colors = State::makeDefaultTileScreenColorsBuffer(512);
        const State::MapBuffer map(16U, uint16_t { 0U });
        const State::ScreenColorMapBuffer screen_map(16U, uint8_t { 0x95U });
        QVERIFY(state.assignImportedBuffers(
            charset,
            tile_colors,
            QSize(4, 4),
            { map },
            { },
            State::TileProperties { QSize(1, 1), 1 },
            { },
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            screen_colors,
            { screen_map }));
    };

    // 1. Load CTM v5 into a reused Bitmap State -> clears _screenColorMaps and saves clean non-bitmap v6.
    {
        State state;
        init_bitmap_state(state);
        QVERIFY(state.isBitmapMode());
        QVERIFY(state.hasAnyScreenColorMap());

        QByteArray ctm5 = BuildSyntheticCtm5(
            /*flags=*/0x04U,
            /*color_mode=*/1U,
            { 0U, 1U, 2U, 3U },
            /*num_chars_minus_one=*/255U,
            /*num_tiles_minus_one=*/255U,
            /*tile_width=*/1U,
            /*tile_height=*/1U,
            /*map_width=*/4U,
            /*map_height=*/4U,
            /*first_256_char_fill=*/0xAAU,
            /*excess_char_fill=*/0x00U,
            /*attribute_fill=*/0x07U,
            std::vector<uint16_t>(16U, uint16_t { 1U }));

        QBuffer input_buffer(&ctm5);
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QVERIFY(!state.isBitmapMode());
        QVERIFY(!state.hasAnyScreenColorMap());
        QCOMPARE(state.activeCharCount(), 256);
        QCOMPARE(state.tileColors().size(), static_cast<size_t>(State::TILE_COLORS_BUFFER_SIZE));

        const QString saved_path = temp_dir.filePath(QStringLiteral("ctm5_reused_bitmap.vchar64proj"));
        const vchar64::Result<void> save_result = state.saveProject(saved_path);
        QVERIFY2(save_result.isOk(), save_result.isOk() ? "" : qPrintable(save_result.error().detail));

        QFile saved_file(saved_path);
        QVERIFY(saved_file.open(QIODevice::ReadOnly));
        StateImport::VChar64Header header { };
        StateImport::VChar64V5ExtHeader ext_header { };
        QCOMPARE(saved_file.read(reinterpret_cast<char*>(&header), sizeof(header)), static_cast<qint64>(sizeof(header)));
        QCOMPARE(saved_file.read(reinterpret_cast<char*>(&ext_header), sizeof(ext_header)), static_cast<qint64>(sizeof(ext_header)));
        QCOMPARE(header.version, uint8_t { 6U });
        QCOMPARE(ext_header.reserved[1], uint8_t { 0U });
        QCOMPARE(ext_header.reserved[4], uint8_t { 0U });
    }

    // 2. Load CTM v4 into a reused Bitmap State -> clears _screenColorMaps and saves clean non-bitmap v6.
    {
        State state;
        init_bitmap_state(state);
        QVERIFY(state.isBitmapMode());
        QVERIFY(state.hasAnyScreenColorMap());

        QByteArray ctm4 = BuildSyntheticCtm4(
            /*expanded=*/1U,
            /*color_mode=*/1U,
            /*vic_res=*/0U,
            { 0U, 1U, 2U, 3U },
            /*num_chars_minus_one=*/255U,
            /*num_tiles_minus_one=*/255U,
            /*tile_width=*/1U,
            /*tile_height=*/1U,
            /*map_width=*/4U,
            /*map_height=*/4U,
            /*first_256_char_fill=*/0x55U,
            /*excess_char_fill=*/0x00U,
            /*attribute_fill=*/0x05U,
            /*map_fill=*/0x02U);

        QBuffer input_buffer(&ctm4);
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
        QVERIFY(!state.isBitmapMode());
        QVERIFY(!state.hasAnyScreenColorMap());
        QCOMPARE(state.activeCharCount(), 256);

        const QString saved_path = temp_dir.filePath(QStringLiteral("ctm4_reused_bitmap.vchar64proj"));
        const vchar64::Result<void> save_result = state.saveProject(saved_path);
        QVERIFY2(save_result.isOk(), save_result.isOk() ? "" : qPrintable(save_result.error().detail));

        QFile saved_file(saved_path);
        QVERIFY(saved_file.open(QIODevice::ReadOnly));
        StateImport::VChar64Header header { };
        StateImport::VChar64V5ExtHeader ext_header { };
        QCOMPARE(saved_file.read(reinterpret_cast<char*>(&header), sizeof(header)), static_cast<qint64>(sizeof(header)));
        QCOMPARE(saved_file.read(reinterpret_cast<char*>(&ext_header), sizeof(ext_header)), static_cast<qint64>(sizeof(ext_header)));
        QCOMPARE(header.version, uint8_t { 6U });
        QCOMPARE(ext_header.reserved[1], uint8_t { 0U });
        QCOMPARE(ext_header.reserved[4], uint8_t { 0U });
    }
}

void StateImportTest::testCtm9DominantColorOver64DistinctColorsIn16x16BitmapTile()
{
    // (A) Bitmap Multicolor (display_mode = 4, color_method = 2, 3-byte stride {cmx_lo, vmx_lo, vmx_hi}):
    //     Assign 70 distinct (cmx, scr) pairs to cells 0..69 (exceeding the legacy 64-entry array cap),
    //     and assign a 71st unique pair (cmx = 0x0D, scr = 0x9E) to all 186 remaining cells 70..255.
    {
        SyntheticCtm9Options options;
        options.display_mode = 4U;
        options.color_method = 2U;
        options.has_tile_system = true;
        options.tile_width = 16U;
        options.tile_height = 16U;
        options.num_chars = 256U;
        options.num_tiles = 1U;
        options.map_width = 1U;
        options.map_height = 1U;
        options.charset_bytes.assign(256U * 8U, uint8_t { 0xAAU });
        options.tile_data.resize(256U);
        options.char_colors.resize(256U * 3U, uint8_t { 0U });

        for (size_t i = 0U; i < 256U; ++i) {
            options.tile_data[i] = static_cast<uint16_t>(i);
            uint8_t cmx = 0U;
            uint8_t vmx_lo = 0U;
            uint8_t vmx_hi = 0U;
            if (i < 70U) {
                // 70 unique pairs using cmx in [0..4], scr in [0..69], disjoint from (0x0D, 0x9E).
                cmx = static_cast<uint8_t>(i / 16U);
                vmx_lo = static_cast<uint8_t>(i & 0x0FU);
                vmx_hi = static_cast<uint8_t>((i / 16U) & 0x0FU);
            } else {
                cmx = 0x0DU;
                vmx_lo = 0x0EU;
                vmx_hi = 0x09U; // Packed screen color = (0x09 << 4) | 0x0E = 0x9E.
            }
            options.char_colors[i * 3U + 0U] = cmx;
            options.char_colors[i * 3U + 1U] = vmx_lo;
            options.char_colors[i * 3U + 2U] = vmx_hi;
        }

        QByteArray raw = BuildSyntheticCtm9(options);
        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QVERIFY(load_result.value().warnings.isEmpty());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.tileProperties().size, QSize(16, 16));
        QCOMPARE(state.charColors()[0U], uint8_t { 0x00U });
        QCOMPARE(state.getScreenColorForChar(0), uint8_t { 0x00U });
        QCOMPARE(state.charColors()[69U], uint8_t { 4U });
        QCOMPARE(state.getScreenColorForChar(69), uint8_t { 0x45U });
        QCOMPARE(state.charColors()[70U], uint8_t { 0x0DU });
        QCOMPARE(state.getScreenColorForChar(70), uint8_t { 0x9EU });
        QCOMPARE(state.charColors()[255U], uint8_t { 0x0DU });
        QCOMPARE(state.getScreenColorForChar(255), uint8_t { 0x9EU });
    }

    // (B) Per-character preservation across all 256 sub-characters in a 16x16 Bitmap_MC tile.
    {
        SyntheticCtm9Options options;
        options.display_mode = 4U;
        options.color_method = 2U;
        options.has_tile_system = true;
        options.tile_width = 16U;
        options.tile_height = 16U;
        options.num_chars = 256U;
        options.num_tiles = 1U;
        options.map_width = 1U;
        options.map_height = 1U;
        options.charset_bytes.assign(256U * 8U, uint8_t { 0x55U });
        options.tile_data.resize(256U);
        options.char_colors.resize(256U * 3U, uint8_t { 0U });

        for (size_t i = 0U; i < 256U; ++i) {
            options.tile_data[i] = static_cast<uint16_t>(i);
            uint8_t cmx = 0U;
            uint8_t vmx_lo = 0U;
            uint8_t vmx_hi = 0U;
            if (i < 70U) {
                cmx = static_cast<uint8_t>(i / 16U);
                vmx_lo = static_cast<uint8_t>(i & 0x0FU);
                vmx_hi = static_cast<uint8_t>((i / 16U) & 0x0FU);
            } else if (i < 110U) {
                cmx = 0x0CU;
                vmx_lo = 0x07U;
                vmx_hi = 0x07U;
            } else if (i < 150U) {
                cmx = 0x0BU;
                vmx_lo = 0x04U;
                vmx_hi = 0x05U;
            } else {
                const size_t unique_id = i;
                cmx = static_cast<uint8_t>(5U + (unique_id / 64U));
                vmx_lo = static_cast<uint8_t>(unique_id & 0x0FU);
                vmx_hi = static_cast<uint8_t>((unique_id >> 4U) & 0x0FU);
            }
            options.char_colors[i * 3U + 0U] = cmx;
            options.char_colors[i * 3U + 1U] = vmx_lo;
            options.char_colors[i * 3U + 2U] = vmx_hi;
        }

        QByteArray raw = BuildSyntheticCtm9(options);
        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QVERIFY(load_result.value().warnings.isEmpty());
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.charColors()[80U], uint8_t { 0x0CU });
        QCOMPARE(state.getScreenColorForChar(80), uint8_t { 0x77U });
        QCOMPARE(state.charColors()[120U], uint8_t { 0x0BU });
        QCOMPARE(state.getScreenColorForChar(120), uint8_t { 0x54U });
    }

    // (C) Bitmap Hi-Res (display_mode = 3, color_method = 2, 2-byte stride {vmx_lo, vmx_hi}):
    //     all 256 sub-characters preserve their exact Screen RAM colors losslessly.
    {
        SyntheticCtm9Options options;
        options.display_mode = 3U;
        options.color_method = 2U;
        options.has_tile_system = true;
        options.tile_width = 16U;
        options.tile_height = 16U;
        options.num_chars = 256U;
        options.num_tiles = 1U;
        options.map_width = 1U;
        options.map_height = 1U;
        options.charset_bytes.assign(256U * 8U, uint8_t { 0xFFU });
        options.tile_data.resize(256U);
        options.char_colors.resize(256U * 2U, uint8_t { 0U });

        for (size_t i = 0U; i < 256U; ++i) {
            options.tile_data[i] = static_cast<uint16_t>(i);
            uint8_t vmx_lo = 0U;
            uint8_t vmx_hi = 0U;
            if (i < 70U) {
                vmx_lo = static_cast<uint8_t>(i & 0x0FU);
                vmx_hi = static_cast<uint8_t>((i >> 4U) & 0x0FU);
            } else {
                vmx_lo = 0x06U;
                vmx_hi = 0x0EU; // Packed 0xE6.
            }
            options.char_colors[i * 2U + 0U] = vmx_lo;
            options.char_colors[i * 2U + 1U] = vmx_hi;
        }

        QByteArray raw = BuildSyntheticCtm9(options);
        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QVERIFY(load_result.value().warnings.isEmpty());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_HIRES);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.tileProperties().size, QSize(16, 16));
        QCOMPARE(state.getScreenColorForChar(0), uint8_t { 0x00U });
        QCOMPARE(state.getScreenColorForChar(35), uint8_t { 0x23U });
        QCOMPARE(state.getScreenColorForChar(70), uint8_t { 0xE6U });
        QCOMPARE(state.getScreenColorForChar(255), uint8_t { 0xE6U });
    }
}

void StateImportTest::testVChar64V6RoundTrip16x25And32x32Tiles()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    const auto verify_round_trip = [&](
                                       const QString& filename,
                                       State::CharacterMode mode,
                                       int tile_width,
                                       int tile_height,
                                       int tile_count,
                                       int char_count,
                                       const QSize& map_size) {
        State source_state;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(char_count);
        for (size_t i = 0U; i < charset.size(); ++i) {
            charset[i] = static_cast<uint8_t>((i * 41U + 13U) & 0xFFU);
        }
        State::TileColorsBuffer tile_colors = State::makeDefaultTileColorsBuffer(tile_count);
        State::TileScreenColorsBuffer tile_screen_colors = State::makeDefaultTileScreenColorsBuffer(tile_count);
        for (int tile_index = 0; tile_index < tile_count; ++tile_index) {
            tile_colors[static_cast<size_t>(tile_index)] = static_cast<uint8_t>((tile_index + 3) & 0x0F);
            tile_screen_colors[static_cast<size_t>(tile_index)] = static_cast<uint8_t>(
                (((tile_index * 3 + 1) & 0x0F) << 4) | ((tile_index * 5 + 2) & 0x0F));
        }

        const size_t tile_area = static_cast<size_t>(tile_width) * static_cast<size_t>(tile_height);
        std::vector<uint16_t> tile_table(static_cast<size_t>(tile_count) * tile_area, uint16_t { 0U });
        for (size_t i = 0U; i < tile_table.size(); ++i) {
            tile_table[i] = static_cast<uint16_t>((i * 7U + 1U) % static_cast<size_t>(char_count));
        }

        const size_t map_cells = static_cast<size_t>(map_size.width()) * static_cast<size_t>(map_size.height());
        State::MapBuffer map(map_cells, uint16_t { 0U });
        State::ScreenColorMapBuffer screen_map(map_cells, State::kDefaultScreenColor);
        for (size_t i = 0U; i < map_cells; ++i) {
            map[i] = static_cast<uint16_t>(i % static_cast<size_t>(tile_count));
            screen_map[i] = static_cast<uint8_t>((i * 19U + 0x12U) & 0xFFU);
        }

        QVERIFY(source_state.assignImportedBuffers(
            charset,
            tile_colors,
            map_size,
            { map },
            { },
            State::TileProperties { QSize(tile_width, tile_height), 1, State::TILE_LAYOUT_ARBITRARY, tile_count },
            tile_table,
            mode,
            tile_screen_colors,
            { screen_map }));

        const QString file_path = temp_dir.filePath(filename);
        const vchar64::Result<qint64> save_result = StateExport::saveVChar64(source_state, file_path);
        QVERIFY2(save_result.isOk(), qPrintable(save_result.isOk() ? QString() : save_result.error().detail));

        QFile saved_file(file_path);
        QVERIFY(saved_file.open(QIODevice::ReadOnly));
        StateImport::VChar64Header header { };
        QCOMPARE(saved_file.read(reinterpret_cast<char*>(&header), sizeof(header)), static_cast<qint64>(sizeof(header)));
        QCOMPARE(header.version, uint8_t { 6U });
        QCOMPARE(header.tile_width, static_cast<uint8_t>(tile_width));
        QCOMPARE(header.tile_height, static_cast<uint8_t>(tile_height));

        State loaded_state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(loaded_state, file_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(loaded_state.characterMode(), mode);
        QCOMPARE(loaded_state.tileProperties(), source_state.tileProperties());
        QCOMPARE(loaded_state.charset(), source_state.charset());
        QCOMPARE(loaded_state.tileTable(), source_state.tileTable());
        QCOMPARE(loaded_state.tileColors(), source_state.tileColors());
        QCOMPARE(loaded_state.tileScreenColors(), source_state.tileScreenColors());
        QCOMPARE(loaded_state.mapSize(), source_state.mapSize());
        QCOMPARE(loaded_state.map(), source_state.map());
        QCOMPARE(loaded_state.screenColorMaps(), source_state.screenColorMaps());
    };

    // (A) 16x25 Arbitrary Bitmap Hi-Res (64 tiles, 1,200 chars, 4x16 map).
    verify_round_trip(
        QStringLiteral("font_16x25.vchar64proj"),
        State::CHARACTER_MODE_BITMAP_HIRES,
        16,
        25,
        64,
        1200,
        QSize(4, 16));

    // (B) 32x32 Arbitrary Bitmap Multicolor (8 tiles, 2,048 chars, 4x2 map).
    verify_round_trip(
        QStringLiteral("font_32x32.vchar64proj"),
        State::CHARACTER_MODE_BITMAP_MULTICOLOR,
        32,
        32,
        8,
        2048,
        QSize(4, 2));

    // (C) Crafted 33x1 and 1x33 v6 headers must return InvalidDimensions leaving seeded State untouched.
    for (const std::pair<uint8_t, uint8_t> bad_dimensions : {
             std::pair<uint8_t, uint8_t> { static_cast<uint8_t>(State::MAX_TILE_WIDTH + 1), 1U },
             std::pair<uint8_t, uint8_t> { 1U, static_cast<uint8_t>(State::MAX_TILE_HEIGHT + 1) },
         }) {
        StateImport::VChar64Header header { };
        std::memcpy(header.id, "VChar", 5);
        header.version = 6U;
        header.vic_res = static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_HIRES);
        header.num_chars = qToLittleEndian<quint16>(256U);
        header.tile_width = bad_dimensions.first;
        header.tile_height = bad_dimensions.second;
        header.char_interleaved = 1U;
        header.map_width = qToLittleEndian<quint16>(4U);
        header.map_height = qToLittleEndian<quint16>(4U);
        header.num_maps = 1U;

        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        QBuffer input_buffer(&raw);

        State seeded;
        const State::CharsetBuffer expected_charset = seeded.charset();
        const State::TileProperties expected_properties = seeded.tileProperties();
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(seeded, input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::InvalidDimensions);
        QCOMPARE(seeded.charset(), expected_charset);
        QCOMPARE(seeded.tileProperties(), expected_properties);
    }
}

void StateImportTest::testCtm9MetadataImportAndCtm4Ctm5MaterialExtraction()
{
    // 1. CTM9 CHARMATRS (masked & 0x0F, clamped), TILETAGS (clamped), TILENAMES (sanitized <= 32 ASCII).
    {
        SyntheticCtm9Options options;
        options.display_mode = 1U;
        options.color_method = 2U;
        options.has_tile_system = true;
        options.num_chars = 16U;
        options.char_materials.assign(16U, 0U);
        options.char_materials[0] = 0xF3U; // High nibble masked -> 3.
        options.char_materials[5] = 0x0FU; // Max 4-bit material -> 15.
        options.char_colors.assign(16U, 0x0AU);
        options.num_tiles = 4U;
        options.tile_width = 2U;
        options.tile_height = 2U;
        options.tile_tags = { 0U, 42U, 255U, 7U };
        options.tile_names = {
            QByteArray("  Cactus\x01\x7F  "),
            QByteArray("1234567890123456789012345678901234567890"), // >32 chars -> truncated.
            QByteArray(""),
            QByteArray("Wall/Floor"),
        };
        options.map_width = 2U;
        options.map_height = 2U;
        options.map_cells = { 0U, 1U, 2U, 3U };

        QByteArray raw = BuildSyntheticCtm9(options);
        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(state.hasNonDefaultCharMaterials());
        QCOMPARE(state.getCharMaterial(0), uint8_t { 3U });
        QCOMPARE(state.getCharMaterial(5), uint8_t { 15U });
        QCOMPARE(state.getCharMaterial(1), uint8_t { 0U });
        QVERIFY(state.hasNonDefaultTileTags());
        QCOMPARE(state.getTileTag(0), uint8_t { 0U });
        QCOMPARE(state.getTileTag(1), uint8_t { 42U });
        QCOMPARE(state.getTileTag(2), uint8_t { 255U });
        QCOMPARE(state.getTileTag(3), uint8_t { 7U });
        QVERIFY(state.hasNonDefaultTileNames());
        QCOMPARE(state.getTileName(0), QStringLiteral("Cactus"));
        QCOMPARE(state.getTileName(1), QStringLiteral("12345678901234567890123456789012"));
        QVERIFY(state.getTileName(2).isEmpty());
        QCOMPARE(state.getTileName(3), QStringLiteral("Wall/Floor"));
    }

    // 2. CTM9 all-zero materials / tags / empty names stay lazy-empty.
    {
        SyntheticCtm9Options options;
        options.display_mode = 0U;
        options.color_method = 0U;
        options.has_tile_system = true;
        options.num_chars = 8U;
        options.num_tiles = 2U;
        QByteArray raw = BuildSyntheticCtm9(options);
        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QVERIFY(state.charMaterials().empty());
        QVERIFY(state.tileTags().empty());
        QVERIFY(state.tileNames().empty());
    }

    // 3. CTM4 high-nybble material extraction across color_mode 0, 1, 2 (Addendum #1).
    for (const uint8_t color_mode : { uint8_t { 0U }, uint8_t { 1U }, uint8_t { 2U } }) {
        QByteArray ctm4 = BuildSyntheticCtm4(
            /*expanded=*/1U,
            color_mode,
            /*vic_res=*/0U,
            { 0U, 1U, 2U, 3U },
            /*num_chars_minus_one=*/15U,
            /*num_tiles_minus_one=*/3U,
            /*tile_width=*/1U,
            /*tile_height=*/1U,
            /*map_width=*/2U,
            /*map_height=*/2U,
            /*first_256_char_fill=*/0xAAU,
            /*excess_char_fill=*/0x00U,
            /*attribute_fill=*/0xA5U, // material=0x0A, color=0x05.
            /*map_fill=*/0x00U);
        QBuffer input_buffer(&ctm4);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QVERIFY(state.hasNonDefaultCharMaterials());
        QCOMPARE(state.getCharMaterial(0), uint8_t { 0x0AU });
        QCOMPARE(state.getCharMaterial(15), uint8_t { 0x0AU });
        QCOMPARE(state.getCharMaterial(16), uint8_t { 0U });
    }

    // 4. CTM5 high-nybble material extraction across color_mode 0, 1, 2 (Addendum #1) + lazy-empty when 0.
    for (const uint8_t color_mode : { uint8_t { 0U }, uint8_t { 1U }, uint8_t { 2U } }) {
        QByteArray ctm5 = BuildSyntheticCtm5(
            /*flags=*/0x00U,
            color_mode,
            { 0U, 1U, 2U, 3U },
            /*num_chars_minus_one=*/15U,
            /*num_tiles_minus_one=*/3U,
            /*tile_width=*/1U,
            /*tile_height=*/1U,
            /*map_width=*/2U,
            /*map_height=*/2U,
            /*first_256_char_fill=*/0x55U,
            /*excess_char_fill=*/0x00U,
            /*attribute_fill=*/0x73U, // material=7, color=3.
            std::vector<uint16_t>(4U, uint16_t { 0U }));
        QBuffer input_buffer(&ctm5);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QVERIFY(state.hasNonDefaultCharMaterials());
        QCOMPARE(state.getCharMaterial(0), uint8_t { 7U });
        QCOMPARE(state.getCharMaterial(15), uint8_t { 7U });
    }
    {
        QByteArray ctm5_zero_material = BuildSyntheticCtm5(
            /*flags=*/0x00U,
            /*color_mode=*/2U,
            { 0U, 1U, 2U, 3U },
            /*num_chars_minus_one=*/15U,
            /*num_tiles_minus_one=*/3U,
            /*tile_width=*/1U,
            /*tile_height=*/1U,
            /*map_width=*/2U,
            /*map_height=*/2U,
            /*first_256_char_fill=*/0x55U,
            /*excess_char_fill=*/0x00U,
            /*attribute_fill=*/0x07U, // material=0, color=7.
            std::vector<uint16_t>(4U, uint16_t { 0U }));
        QBuffer input_buffer(&ctm5_zero_material);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QVERIFY(state.charMaterials().empty());
    }
}

void StateImportTest::testVChar64V6PerCharDefAndMetadataChunksValidationAndRejection()
{
    const auto build_base_project = [](uint8_t version, uint8_t color_mode, uint8_t v6_flags) {
        StateImport::VChar64Header header { };
        std::memcpy(header.id, "VChar", 5);
        header.version = version;
        header.vic_res = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
        header.num_chars = qToLittleEndian<quint16>(256U);
        header.tile_width = 2U;
        header.tile_height = 2U;
        header.char_interleaved = 1U;
        header.color_mode = color_mode;
        header.map_width = qToLittleEndian<quint16>(2U);
        header.map_height = qToLittleEndian<quint16>(2U);
        header.export_features = static_cast<uint8_t>(State::EXPORT_FEATURE_CHARSET);
        header.num_maps = 1U;

        StateImport::VChar64V5ExtHeader ext_header = MakeV5ExtHeader(1U, 1U, 4U, 4U);
        if (version >= 6U) {
            ext_header.reserved[0] = 1U;
            ext_header.reserved[1] = 0U;
            qToLittleEndian<quint16>(0x4C00U, &ext_header.reserved[2]);
            ext_header.reserved[4] = v6_flags;
        }

        QByteArray output;
        output.append(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        output.append(reinterpret_cast<const char*>(&ext_header), static_cast<qsizetype>(sizeof(ext_header)));
        output.append(256 * 8, static_cast<char>(0x33U)); // Charset.
        output.append(4, static_cast<char>(0x0BU)); // Tile colors.
        output.append(4 * 4, static_cast<char>(0x00U)); // Arbitrary 2x2 tile table (4 tiles * 4 chars).
        output.append(4, static_cast<char>(0x00U)); // Map.
        output.append(4, static_cast<char>(0x0BU)); // Color map.
        return output;
    };

    const auto append_chunk = [](QByteArray& output, const char fourcc[4], const QByteArray& payload) {
        output.append(fourcc, 4);
        std::array<uint8_t, 4> length_bytes { };
        qToLittleEndian<quint32>(static_cast<quint32>(payload.size()), length_bytes.data());
        output.append(reinterpret_cast<const char*>(length_bytes.data()), 4);
        output.append(payload);
    };

    // 1. color_mode == 3 rejected on v5 (HeaderOutOfBounds).
    {
        QByteArray bad_v5 = build_base_project(5U, 3U, 0U);
        QBuffer input_buffer(&bad_v5);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
    }

    // 2. color_mode == 3 accepted on v6 even without CHCL chunk -> defaults retained.
    {
        QByteArray v6_no_chcl = build_base_project(6U, 3U, 0U);
        QBuffer input_buffer(&v6_no_chcl);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.charColors()[0], State::TILE_COLORS_DEFAULT);
        QVERIFY(!state.hasNonDefaultCharColors());
    }

    // 3. Valid CHCL + CHMT (count == 0 with export flag & custom addr) + TLTG (count == 0) + TLNM.
    {
        QByteArray v6 = build_base_project(6U, 3U, StateImport::kV6FlagHasMetadataChunks);

        QByteArray chcl;
        AppendCtm9Le16(chcl, 4U);
        chcl.append(static_cast<char>(0xF2U)); // Masked -> 2.
        chcl.append(static_cast<char>(0x05U));
        chcl.append(static_cast<char>(0x0EU));
        chcl.append(static_cast<char>(0x09U));
        chcl.append(static_cast<char>(0U)); // has_screen_colors = 0.
        append_chunk(v6, "CHCL", chcl);

        QByteArray chmt;
        chmt.append(static_cast<char>(1U)); // export_enabled = 1.
        AppendCtm9Le16(chmt, 0x6200U); // Custom address_materials.
        AppendCtm9Le16(chmt, 0U); // count == 0 allowed.
        append_chunk(v6, "CHMT", chmt);

        QByteArray tltg;
        tltg.append(static_cast<char>(1U)); // export_enabled = 1.
        AppendCtm9Le16(tltg, 0x6600U); // Custom address_tile_tags.
        AppendCtm9Le16(tltg, 0U); // count == 0 allowed.
        append_chunk(v6, "TLTG", tltg);

        QByteArray tlnm;
        AppendCtm9Le16(tlnm, 2U);
        const QByteArray name_0("  Hero\x02  ");
        AppendCtm9Le16(tlnm, static_cast<uint16_t>(name_0.size()));
        tlnm.append(name_0);
        AppendCtm9Le16(tlnm, 0U);
        append_chunk(v6, "TLNM", tlnm);

        QBuffer input_buffer(&v6);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(v6.size()));
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.charColors()[0], uint8_t { 2U });
        QCOMPARE(state.charColors()[1], uint8_t { 5U });
        QCOMPARE(state.charColors()[2], uint8_t { 14U });
        QCOMPARE(state.charColors()[3], uint8_t { 9U });
        QCOMPARE(state.charColors()[4], State::TILE_COLORS_DEFAULT);
        QVERIFY(state.charMaterials().empty());
        QVERIFY(state.tileTags().empty());
        QVERIFY((state.exportProperties().features & State::EXPORT_FEATURE_CHAR_MATERIALS) != 0U);
        QCOMPARE(state.exportProperties().addresses[6], uint16_t { 0x6200U });
        QVERIFY((state.exportProperties().features & State::EXPORT_FEATURE_TILE_TAGS) != 0U);
        QCOMPARE(state.exportProperties().addresses[7], uint16_t { 0x6600U });
        QCOMPARE(state.getTileName(0), QStringLiteral("Hero"));
        QVERIFY(state.getTileName(1).isEmpty());
    }

    // 4. Adversarial malformed/OOB chunks must be rejected leaving seeded State untouched.
    const auto assert_chunk_rejected = [&](const char fourcc[4], const QByteArray& bad_payload) {
        QByteArray v6 = build_base_project(6U, 3U, StateImport::kV6FlagHasMetadataChunks);
        append_chunk(v6, fourcc, bad_payload);
        State seeded;
        QVERIFY(seeded.replaceMap(QSize(3, 3), State::MapBuffer(9U, uint16_t { 4U })));
        QBuffer input_buffer(&v6);
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(seeded, input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::FileReadFailed);
        QCOMPARE(seeded.mapSize(), QSize(3, 3));
        QCOMPARE(seeded.map(), State::MapBuffer(9U, uint16_t { 4U }));
    };

    // CHCL: count == 0, count > 256, has_screen_colors == 2, truncated screen colors, trailing byte.
    {
        QByteArray payload;
        AppendCtm9Le16(payload, 0U);
        payload.append(static_cast<char>(0U));
        assert_chunk_rejected("CHCL", payload);
    }
    {
        QByteArray payload;
        AppendCtm9Le16(payload, 257U);
        payload.append(257, static_cast<char>(1U));
        payload.append(static_cast<char>(0U));
        assert_chunk_rejected("CHCL", payload);
    }
    {
        QByteArray payload;
        AppendCtm9Le16(payload, 2U);
        payload.append(2, static_cast<char>(1U));
        payload.append(static_cast<char>(2U)); // Invalid has_screen_colors.
        assert_chunk_rejected("CHCL", payload);
    }
    {
        QByteArray payload;
        AppendCtm9Le16(payload, 2U);
        payload.append(2, static_cast<char>(1U));
        payload.append(static_cast<char>(1U));
        payload.append(1, static_cast<char>(0x10U)); // Truncated (needs 2).
        assert_chunk_rejected("CHCL", payload);
    }
    {
        QByteArray payload;
        AppendCtm9Le16(payload, 2U);
        payload.append(2, static_cast<char>(1U));
        payload.append(static_cast<char>(0U));
        payload.append(static_cast<char>(0xFFU)); // Trailing garbage.
        assert_chunk_rejected("CHCL", payload);
    }

    // CHMT: bad export flag, count > 256, trailing byte.
    {
        QByteArray payload;
        payload.append(static_cast<char>(2U));
        AppendCtm9Le16(payload, 0x5400U);
        AppendCtm9Le16(payload, 0U);
        assert_chunk_rejected("CHMT", payload);
    }
    {
        QByteArray payload;
        payload.append(static_cast<char>(0U));
        AppendCtm9Le16(payload, 0x5400U);
        AppendCtm9Le16(payload, 257U);
        payload.append(257, static_cast<char>(1U));
        assert_chunk_rejected("CHMT", payload);
    }
    {
        QByteArray payload;
        payload.append(static_cast<char>(0U));
        AppendCtm9Le16(payload, 0x5400U);
        AppendCtm9Le16(payload, 1U);
        payload.append(2, static_cast<char>(1U)); // Trailing byte.
        assert_chunk_rejected("CHMT", payload);
    }

    // TLTG: bad export flag, count > num_tiles (4), truncated.
    {
        QByteArray payload;
        payload.append(static_cast<char>(2U));
        AppendCtm9Le16(payload, 0x5800U);
        AppendCtm9Le16(payload, 0U);
        assert_chunk_rejected("TLTG", payload);
    }
    {
        QByteArray payload;
        payload.append(static_cast<char>(0U));
        AppendCtm9Le16(payload, 0x5800U);
        AppendCtm9Le16(payload, 5U); // > 4 tiles.
        payload.append(5, static_cast<char>(1U));
        assert_chunk_rejected("TLTG", payload);
    }
    {
        QByteArray payload;
        payload.append(static_cast<char>(0U));
        AppendCtm9Le16(payload, 0x5800U);
        AppendCtm9Le16(payload, 2U);
        payload.append(1, static_cast<char>(1U)); // Truncated.
        assert_chunk_rejected("TLTG", payload);
    }

    // TLNM: count > num_tiles (4), truncated string, trailing byte.
    {
        QByteArray payload;
        AppendCtm9Le16(payload, 5U); // > 4 tiles.
        for (int i = 0; i < 5; ++i) {
            AppendCtm9Le16(payload, 0U);
        }
        assert_chunk_rejected("TLNM", payload);
    }
    {
        QByteArray payload;
        AppendCtm9Le16(payload, 1U);
        AppendCtm9Le16(payload, 10U);
        payload.append("short", 5); // Truncated.
        assert_chunk_rejected("TLNM", payload);
    }
    {
        QByteArray payload;
        AppendCtm9Le16(payload, 1U);
        AppendCtm9Le16(payload, 2U);
        payload.append("ok", 2);
        payload.append(static_cast<char>(0x00U)); // Trailing byte.
        assert_chunk_rejected("TLNM", payload);
    }
}

void StateImportTest::testCtm4AndCtm5MultiCharColorMode2PerCharDef()
{
    // 1. CTM v4 2x2 expanded tile with color_mode == 2: all 4 sub-chars of each tile have distinct colors.
    {
        StateImport::CTMHeader4 header { };
        std::memcpy(header.id, "CTM", 3);
        header.version = 4U;
        header.colors[0] = 0U;
        header.colors[1] = 11U;
        header.colors[2] = 12U;
        header.colors[3] = 1U;
        header.color_mode = 2U; // Per-char foreground color.
        header.vic_res = 1U; // Multicolor.
        header.num_chars = qToLittleEndian<quint16>(7U); // 8 chars (2 tiles of 2x2).
        header.num_tiles = 1U; // 2 tiles.
        header.tile_width = 2U;
        header.tile_height = 2U;
        header.map_width = qToLittleEndian<quint16>(2U);
        header.map_height = qToLittleEndian<quint16>(1U);
        header.expanded = 1U;

        QByteArray raw;
        raw.append(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        raw.append(8 * 8, static_cast<char>(0xAAU)); // 8 chars.

        // Char attributes: low nibble = color, high nibble = material.
        static constexpr std::array<uint8_t, 8> kCharAttributes = { 0x12U, 0x25U, 0x3AU, 0x4EU, 0x53U, 0x67U, 0x79U, 0x8FU };
        raw.append(reinterpret_cast<const char*>(kCharAttributes.data()), static_cast<qsizetype>(kCharAttributes.size()));
        // Cell attributes (2 tiles * 2 * 2 = 8 bytes).
        raw.append(8, static_cast<char>(0x00U));
        // Map (2 bytes: tiles 0 and 1).
        raw.append(static_cast<char>(0U));
        raw.append(static_cast<char>(1U));

        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.tileProperties().size, QSize(2, 2));
        for (int char_index = 0; char_index < 8; ++char_index) {
            QCOMPARE(
                state.charColors()[static_cast<size_t>(char_index)],
                static_cast<uint8_t>(kCharAttributes[static_cast<size_t>(char_index)] & 0x0FU));
            QCOMPARE(
                state.getCharMaterial(char_index),
                static_cast<uint8_t>((kCharAttributes[static_cast<size_t>(char_index)] >> 4U) & 0x0FU));
        }
    }

    // 2. CTM v5 2x2 expanded tile with color_mode == 2 preserves distinct per-char colors.
    {
        StateImport::CTMHeader5 header { };
        std::memcpy(header.id, "CTM", 3);
        header.version = 5U;
        header.colors[0] = 0U;
        header.colors[1] = 11U;
        header.colors[2] = 12U;
        header.colors[3] = 1U;
        header.color_mode = 2U;
        header.flags = 0x05U; // Bit 0: tile system, bit 2: multicolor.
        header.num_chars = qToLittleEndian<quint16>(7U); // 8 chars.
        header.num_tiles = qToLittleEndian<quint16>(1U); // 2 tiles.
        header.tile_width = 2U;
        header.tile_height = 2U;
        header.map_width = qToLittleEndian<quint16>(2U);
        header.map_height = qToLittleEndian<quint16>(1U);

        QByteArray raw;
        raw.append(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        raw.append(8 * 8, static_cast<char>(0x55U)); // 8 chars.
        static constexpr std::array<uint8_t, 8> kCharAttributes = { 0x11U, 0x24U, 0x38U, 0x4CU, 0x52U, 0x66U, 0x7AU, 0x8EU };
        raw.append(reinterpret_cast<const char*>(kCharAttributes.data()), static_cast<qsizetype>(kCharAttributes.size()));
        // Expanded tile data (2 tiles * 4 cells * 2B LE = 16 bytes).
        for (uint16_t char_index = 0U; char_index < 8U; ++char_index) {
            AppendCtm9Le16(raw, char_index);
        }
        // Map (2 cells * 2B LE).
        AppendCtm9Le16(raw, 0U);
        AppendCtm9Le16(raw, 1U);

        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.tileProperties().size, QSize(2, 2));
        for (int char_index = 0; char_index < 8; ++char_index) {
            QCOMPARE(
                state.charColors()[static_cast<size_t>(char_index)],
                static_cast<uint8_t>(kCharAttributes[static_cast<size_t>(char_index)] & 0x0FU));
            QCOMPARE(
                state.getCharMaterial(char_index),
                static_cast<uint8_t>((kCharAttributes[static_cast<size_t>(char_index)] >> 4U) & 0x0FU));
        }
    }
}

void StateImportTest::testPreAllocationEofGuardsRejectHugeTruncatedHeaders()
{
    // 1. Tiny truncated CTM v4 claiming 4096x4096 map must fail immediately before allocating map buffer.
    {
        StateImport::CTMHeader4 header { };
        std::memcpy(header.id, "CTM", 3);
        header.version = 4U;
        header.num_chars = qToLittleEndian<quint16>(0U); // 1 char.
        header.num_tiles = 0U; // 1 tile.
        header.tile_width = 1U;
        header.tile_height = 1U;
        header.map_width = qToLittleEndian<quint16>(4096U);
        header.map_height = qToLittleEndian<quint16>(4096U);
        header.expanded = 1U;

        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        raw.append(8, '\x00'); // 1 char.
        raw.append(1, '\x01'); // 1 char attrib.
        raw.append(1, '\x00'); // 1 cell attrib.
        const qint64 expected_stop_pos = static_cast<qint64>(raw.size());
        raw.append(64, '\x55'); // Unread trailing payload bytes proving pre-allocation reject.

        CountingBufferDevice device(raw);
        QVERIFY(device.open(QIODevice::ReadOnly | QIODevice::Unbuffered));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, device);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::FileReadFailed);
        QCOMPARE(device.pos(), expected_stop_pos);
        // Header peek reads 4 bytes before seeking back to 0; SkipExactBytes seeks past
        // the 1-byte cell_attributes block on random-access devices without calling readData().
        QCOMPARE(device.bytes_read(), expected_stop_pos + 4 - 1);
    }

    // 2. Tiny truncated CTM v5 claiming 4096x4096 map & 1024 tiles must fail before allocating buffers.
    {
        StateImport::CTMHeader5 header { };
        std::memcpy(header.id, "CTM", 3);
        header.version = 5U;
        header.flags = 0x01U; // Expanded tile system.
        header.num_chars = qToLittleEndian<quint16>(0U); // 1 char.
        header.num_tiles = qToLittleEndian<quint16>(1023U); // 1024 tiles.
        header.tile_width = 4U;
        header.tile_height = 4U;
        header.map_width = qToLittleEndian<quint16>(4096U);
        header.map_height = qToLittleEndian<quint16>(4096U);

        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        raw.append(8, '\x00'); // 1 char.
        raw.append(1, '\x01'); // 1 char attrib.
        const qint64 expected_stop_pos = static_cast<qint64>(raw.size());
        raw.append(64, '\x55'); // Unread trailing payload bytes proving pre-allocation reject.

        CountingBufferDevice device(raw);
        QVERIFY(device.open(QIODevice::ReadOnly | QIODevice::Unbuffered));
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, device);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::FileReadFailed);
        QCOMPARE(device.pos(), expected_stop_pos);
        QCOMPARE(device.bytes_read(), expected_stop_pos + 4);
    }
}

void StateImportTest::testVChar64V6VariableMapSizesMap0LargerAndOomGuard()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // 1. Save & reload a v6 project with Map 0 (40x25) larger than Map 1 (20x12).
    {
        State source_state;
        QCOMPARE(source_state.getMapSize(0), QSize(40, 25));
        source_state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
        source_state.mapPaint(QPoint(0, 0), 3, false);
        source_state.mapPaint(QPoint(15, 10), 42, false);
        source_state.mapPaint(QPoint(39, 24), 17, false);

        source_state.mapAdd();
        QCOMPARE(source_state.getMapIndex(), 1);
        source_state.setActiveMapSize(QSize(20, 12));
        QVERIFY(!source_state.hasUniformMapSizes());
        source_state.mapPaint(QPoint(0, 0), 9, false);
        source_state.mapPaint(QPoint(7, 5), 31, false);
        source_state.mapPaint(QPoint(19, 11), 25, false);

        const QString project_path = temp_dir.filePath(QStringLiteral("var_map0_larger.vchar64proj"));
        const vchar64::Result<qint64> save_result = StateExport::saveVChar64(source_state, project_path);
        QVERIFY2(save_result.isOk(), qPrintable(save_result.isOk() ? QString() : save_result.error().detail));

        State reloaded;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(reloaded, project_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(reloaded.getMapCount(), 2);
        QCOMPARE(reloaded.getMapSize(0), QSize(40, 25));
        QCOMPARE(reloaded.getMapSize(1), QSize(20, 12));
        QCOMPARE(reloaded.maps(), source_state.maps());
        QCOMPARE(reloaded.colorMaps(), source_state.colorMaps());
        QCOMPARE(reloaded.getTileIndexFromMap(0, QPoint(0, 0)), 3);
        QCOMPARE(reloaded.getTileIndexFromMap(0, QPoint(15, 10)), 42);
        QCOMPARE(reloaded.getTileIndexFromMap(0, QPoint(39, 24)), 17);
        QCOMPARE(reloaded.getTileIndexFromMap(1, QPoint(0, 0)), 9);
        QCOMPARE(reloaded.getTileIndexFromMap(1, QPoint(7, 5)), 31);
        QCOMPARE(reloaded.getTileIndexFromMap(1, QPoint(19, 11)), 25);
    }

    // 2. Variable-size v6 file where num_maps * header_map_cells > kMaxTotalMapCells
    //    (5 * 4096 * 4096 = 80 MiB > 64 MiB), while actual per-map dimensions are 2x2.
    {
        StateImport::VChar64Header header { };
        std::memcpy(header.id, "VChar", 5);
        header.version = 6U;
        header.num_chars = qToLittleEndian<quint16>(256U);
        header.tile_width = 1U;
        header.tile_height = 1U;
        header.char_interleaved = 1U;
        header.map_width = qToLittleEndian<quint16>(4096U);
        header.map_height = qToLittleEndian<quint16>(4096U);
        header.num_maps = 5U;

        StateImport::VChar64V5ExtHeader ext_header = MakeV5ExtHeader(0U, 1U, 256U, 256U);
        ext_header.reserved[0] = 1U;
        ext_header.reserved[1] = 0U;
        ext_header.reserved[4] = StateImport::kV6FlagVariableMapSizes;

        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        raw.append(reinterpret_cast<const char*>(&ext_header), static_cast<qsizetype>(sizeof(ext_header)));
        raw.append(2048, '\x00');
        raw.append(256, '\x05');
        for (int map_index = 0; map_index < 5; ++map_index) {
            AppendCtm9Le16(raw, 2U);
            AppendCtm9Le16(raw, 2U);
        }
        raw.append(5 * 4, '\x07'); // Map cells.
        raw.append(5 * 4, '\x03'); // Color map cells.

        QBuffer input_buffer(&raw);
        State loaded;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(loaded, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(loaded.getMapCount(), 5);
        for (int map_index = 0; map_index < 5; ++map_index) {
            QCOMPARE(loaded.getMapSize(map_index), QSize(2, 2));
        }
    }

    // 3. Crafted truncated ~2.5 KiB variable-size v6 file with header.map_width=1,
    //    map_height=1 and per-map entry 4096x4096 must be rejected with FileReadFailed
    //    before allocating map buffers, leaving existing state untouched.
    {
        State state;
        QVERIFY(state.replaceMap(QSize(4, 3), State::MapBuffer(12U, uint16_t { 0x2AU })));

        StateImport::VChar64Header header { };
        std::memcpy(header.id, "VChar", 5);
        header.version = 6U;
        header.num_chars = qToLittleEndian<quint16>(256U);
        header.tile_width = 1U;
        header.tile_height = 1U;
        header.char_interleaved = 1U;
        header.map_width = qToLittleEndian<quint16>(1U);
        header.map_height = qToLittleEndian<quint16>(1U);
        header.num_maps = 1U;

        StateImport::VChar64V5ExtHeader ext_header = MakeV5ExtHeader(0U, 1U, 256U, 256U);
        ext_header.reserved[0] = 1U;
        ext_header.reserved[1] = 0U;
        ext_header.reserved[4] = StateImport::kV6FlagVariableMapSizes;

        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        raw.append(reinterpret_cast<const char*>(&ext_header), static_cast<qsizetype>(sizeof(ext_header)));
        raw.append(2048, '\x00');
        raw.append(256, '\x0B');
        AppendCtm9Le16(raw, 4096U);
        AppendCtm9Le16(raw, 4096U);
        const qint64 expected_stop_pos = static_cast<qint64>(raw.size());
        raw.append(128, '\x01'); // Total ~2,484 bytes (< 2.5 KiB) vs 32 MiB required; trailing 128B stay unread.
        QVERIFY(raw.size() < 2600);

        CountingBufferDevice device(raw);
        QVERIFY(device.open(QIODevice::ReadOnly | QIODevice::Unbuffered));
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(state, device);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::FileReadFailed);
        QCOMPARE(device.pos(), expected_stop_pos);
        QCOMPARE(device.bytes_read(), expected_stop_pos);
        QVERIFY(device.bytes_read() < static_cast<qint64>(raw.size()));
        QCOMPARE(state.mapSize(), QSize(4, 3));
        QCOMPARE(state.map(), State::MapBuffer(12U, uint16_t { 0x2AU }));
    }
}

void StateImportTest::testRawAndPrgBoundaryAndWarningCases()
{
    // 1. Empty 0-byte raw stream -> FileTooSmall without mutating state.
    {
        State state;
        State::CharsetBuffer seed = State::makeDefaultCharsetBuffer(256);
        seed[0] = 0x5AU;
        state.setCharsetBytes(seed.data(), seed.size());

        QByteArray empty;
        QBuffer input_buffer(&empty);
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadRaw(state, input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::FileTooSmall);
        QCOMPARE(state.charset()[0], static_cast<uint8_t>(0x5AU));
    }

    // 2. Non-multiple-of-8 raw stream (13 bytes) -> succeeds with warning, zero-pads remainder.
    {
        State state;
        QByteArray raw(13, '\xA5');
        QBuffer input_buffer(&raw);
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadRaw(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.errorMessage()));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(13));
        QCOMPARE(load_result.value().warnings.size(), 1);
        QVERIFY(load_result.value().warnings[0].contains(QStringLiteral("not a multiple of 8")));
        QCOMPARE(state.charset()[12], static_cast<uint8_t>(0xA5U));
        QCOMPARE(state.charset()[13], static_cast<uint8_t>(0x00U));
    }

    // 3. Oversized raw stream (2056 bytes > 2048) -> succeeds with truncation warning and reads 2048 bytes.
    {
        State state;
        QByteArray raw(2056, '\x3C');
        QBuffer input_buffer(&raw);
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadRaw(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.errorMessage()));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(2048));
        QCOMPARE(load_result.value().warnings.size(), 1);
        QVERIFY(load_result.value().warnings[0].contains(QStringLiteral("truncated to 2048 bytes")));
        QCOMPARE(state.charset()[2047], static_cast<uint8_t>(0x3CU));
    }

    // 4. PRG smaller than 10 bytes (9 bytes) -> FileTooSmall without mutating out_address; 10 bytes -> OK.
    {
        State state;
        QByteArray prg_short(9, '\x01');
        QBuffer input_buffer(&prg_short);
        quint16 load_address = 0xFFFFU;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadPRG(state, input_buffer, &load_address);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::FileTooSmall);
        QCOMPARE(load_address, static_cast<quint16>(0xFFFFU));
    }
    {
        State state;
        QByteArray prg_exact;
        prg_exact.append('\x00');
        prg_exact.append('\x38'); // $3800 LE.
        prg_exact.append(8, '\x7E');
        QBuffer input_buffer(&prg_exact);
        quint16 load_address = 0U;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadPRG(state, input_buffer, &load_address);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.errorMessage()));
        QCOMPARE(load_address, static_cast<quint16>(0x3800U));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(8));
        QVERIFY(load_result.value().warnings.isEmpty());
        QCOMPARE(state.charset()[0], static_cast<uint8_t>(0x7EU));
    }
}

void StateImportTest::testCtm6ModesMetadataAndClamping()
{
    // 1. Text_HR (FLAGS = 0x00) + Per-project (color_method = 0) + materials in CHARATTS high nybble.
    {
        SyntheticCtm6Options options;
        options.is_multicolor = false;
        options.has_tile_system = false;
        options.color_method = 0U;
        options.bg_colors = { 0xF2U, 0xF4U, 0xF7U }; // High nybbles must be masked.
        options.char_color = 0xFDU;
        options.num_chars = 6U;
        options.charset_bytes.assign(6U * 8U, 0x3CU);
        options.charset_bytes[5U * 8U + 7U] = 0x99U;
        // High nybble = material, low nybble = ignored in per-project mode.
        options.char_attribs = { 0x5AU, 0x00U, 0xB3U, 0x1CU, 0x00U, 0xF2U };
        options.map_width = 3U;
        options.map_height = 2U;
        options.map_cells = { 0U, 1U, 2U, 3U, 4U, 5U };

        QByteArray raw = BuildSyntheticCtm6(options);
        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(load_result.value().warnings.isEmpty());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
        QVERIFY(!state.isArbitraryTileLayout());
        QCOMPARE(state.tileProperties().size, QSize(1, 1));
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND), 2);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_MULTICOLOR1), 4);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_MULTICOLOR2), 7);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 6); // Default Bg3 in CTM v6.
        QCOMPARE(state.getGlobalColorForPen(State::PEN_FOREGROUND), 13);
        QCOMPARE(state.charset()[5U * 8U + 7U], uint8_t { 0x99U });
        QCOMPARE(state.getCharMaterial(0), uint8_t { 5U });
        QCOMPARE(state.getCharMaterial(1), uint8_t { 0U });
        QCOMPARE(state.getCharMaterial(2), uint8_t { 11U });
        QCOMPARE(state.getCharMaterial(3), uint8_t { 1U });
        QCOMPARE(state.getCharMaterial(5), uint8_t { 15U });
        QCOMPARE(state.mapSize(), QSize(3, 2));
        QCOMPARE(state.getTileIndexFromMap(QPoint(2, 1)), 5);
        QCOMPARE(state.getKeyboardMapping(), State::KEYBOARD_MAPPING_C64);
    }

    // 2. Text_MC + TILESYS (FLAGS = 0x03: bit 0 = MCMODE, bit 1 = TILESYS) + Per-tile (color_method = 1).
    {
        SyntheticCtm6Options options;
        options.is_multicolor = true;
        options.has_tile_system = true;
        options.color_method = 1U;
        options.bg_colors = { 0U, 11U, 12U };
        options.char_color = 1U;
        options.num_chars = 12U;
        options.char_attribs.assign(12U, 0x00U);
        options.char_attribs[7U] = 0x40U;
        options.num_tiles = 3U;
        options.tile_width = 2U;
        options.tile_height = 2U;
        options.tile_data = {
            0U,
            1U,
            2U,
            3U,
            4U,
            5U,
            6U,
            7U,
            8U,
            9U,
            10U,
            11U,
        };
        options.tile_colors = { 0xF9U, 0xF3U, 0xFEU };
        options.tile_tags = { 0x12U, 0x7FU, 0xC8U };
        options.tile_names = { QByteArray("Brick"), QByteArray("Doorway"), QByteArray("") };
        options.map_width = 2U;
        options.map_height = 2U;
        options.map_cells = { 0U, 1U, 2U, 0U };

        QByteArray raw = BuildSyntheticCtm6(options);
        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(load_result.value().warnings.isEmpty());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_TILE);
        QVERIFY(state.isArbitraryTileLayout());
        QCOMPARE(state.tileProperties().size, QSize(2, 2));
        QCOMPARE(state.maxTiles(), 3);
        QCOMPARE(state.getTileCharIndex(1, 1, 1), 7);
        QCOMPARE(state.tileColors()[0], uint8_t { 9U });
        QCOMPARE(state.tileColors()[1], uint8_t { 3U });
        QCOMPARE(state.tileColors()[2], uint8_t { 14U });
        QCOMPARE(state.getTileTag(0), uint8_t { 0x12U });
        QCOMPARE(state.getTileTag(1), uint8_t { 0x7FU });
        QCOMPARE(state.getTileTag(2), uint8_t { 0xC8U });
        QCOMPARE(state.getTileName(0), QStringLiteral("Brick"));
        QCOMPARE(state.getTileName(1), QStringLiteral("Doorway"));
        QVERIFY(state.getTileName(2).isEmpty());
        QCOMPARE(state.getCharMaterial(7), uint8_t { 4U });
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 1)), 2);
    }

    // 3. Text_HR + TILESYS (FLAGS = 0x02: bit 1 only) + Per-char (color_method = 2):
    // verifies combined CHARATTS extracts both colors and materials without a separate color block.
    {
        SyntheticCtm6Options options;
        options.is_multicolor = false;
        options.has_tile_system = true;
        options.color_method = 2U;
        options.num_chars = 4U;
        options.char_attribs = { 0x1AU, 0x2BU, 0x3CU, 0x4DU };
        options.num_tiles = 1U;
        options.tile_width = 2U;
        options.tile_height = 2U;
        options.tile_data = { 0U, 1U, 2U, 3U };
        options.tile_tags = { 0x55U };
        options.tile_names = { QByteArray("Combo") };
        options.map_width = 1U;
        options.map_height = 1U;
        options.map_cells = { 0U };

        QByteArray raw = BuildSyntheticCtm6(options);
        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(load_result.value().warnings.isEmpty());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.charColors()[0], uint8_t { 0x0AU });
        QCOMPARE(state.charColors()[1], uint8_t { 0x0BU });
        QCOMPARE(state.charColors()[2], uint8_t { 0x0CU });
        QCOMPARE(state.charColors()[3], uint8_t { 0x0DU });
        QCOMPARE(state.getCharMaterial(0), uint8_t { 1U });
        QCOMPARE(state.getCharMaterial(1), uint8_t { 2U });
        QCOMPARE(state.getCharMaterial(2), uint8_t { 3U });
        QCOMPARE(state.getCharMaterial(3), uint8_t { 4U });
        QCOMPARE(state.getTileTag(0), uint8_t { 0x55U });
        QCOMPARE(state.getTileName(0), QStringLiteral("Combo"));
    }

    // 4. Text_MC without TILESYS (FLAGS = 0x01: bit 0 only) + Per-char + clamping (>256 chars)
    // followed by a tiled clamping test (>1024 tiles, sub-char > 255, map cell > limit, >4 KiB names).
    {
        SyntheticCtm6Options options;
        options.is_multicolor = true;
        options.has_tile_system = false;
        options.color_method = 2U;
        options.num_chars = 300U;
        options.charset_bytes.assign(300U * 8U, 0xEEU);
        std::fill_n(options.charset_bytes.begin(), 256U * 8U, uint8_t { 0x5AU });
        options.char_attribs.assign(300U, 0x69U);
        options.map_width = 2U;
        options.map_height = 1U;
        options.map_cells = { 255U, 299U };

        QByteArray raw = BuildSyntheticCtm6(options);
        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QVERIFY(!state.isArbitraryTileLayout());
        QCOMPARE(state.charset()[0], uint8_t { 0x5AU });
        QCOMPARE(state.charset()[255U * 8U], uint8_t { 0x5AU });
        QCOMPARE(state.charColors()[0], uint8_t { 9U });
        QCOMPARE(state.getCharMaterial(0), uint8_t { 6U });
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 0)), 255);
        QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), 255);
        QVERIFY(load_result.value().warnings.size() >= 3);
    }
    {
        SyntheticCtm6Options options;
        options.is_multicolor = true;
        options.has_tile_system = true;
        options.color_method = 1U;
        options.num_chars = 260U;
        options.char_attribs.assign(260U, 0x20U);
        options.num_tiles = 1030U;
        options.tile_width = 2U;
        options.tile_height = 1U;
        options.tile_data.assign(1030U * 2U, 1U);
        options.tile_data[3U * 2U + 1U] = 259U;
        options.tile_colors.assign(1030U, 0x0EU);
        options.tile_tags.assign(1030U, 0x33U);
        options.tile_names.reserve(1030U);
        for (size_t i = 0U; i < 1030U; ++i) {
            options.tile_names.emplace_back((i % 2U == 0U) ? "TileName_0123456789" : "");
        }
        options.map_width = 2U;
        options.map_height = 1U;
        options.map_cells = { 1023U, 1029U };

        QByteArray raw = BuildSyntheticCtm6(options);
        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
        QCOMPARE(state.maxTiles(), State::kMaxArbitraryTiles);
        QCOMPARE(state.getTileCharIndex(3, 1, 0), 255);
        QCOMPARE(state.getTileTag(1023), uint8_t { 0x33U });
        QCOMPARE(state.getTileName(1022), QStringLiteral("TileName_0123456789"));
        QVERIFY(state.getTileName(1023).isEmpty());
        QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), 1023);
        QVERIFY(load_result.value().warnings.size() >= 5);
    }
}

void StateImportTest::testCtm7ModesEcmMetadataAndClamping()
{
    // 1. Text_HR + Per-project + $D024 Bg3 preserved + CHARATTS high-nybble materials.
    {
        SyntheticCtm7Options options;
        options.display_mode = 0U;
        options.color_method = 0U;
        options.has_tile_system = false;
        options.bg_colors = { 0xF1U, 0xF3U, 0xF5U, 0xF9U };
        options.char_color = 0xFCU;
        options.num_chars = 5U;
        options.char_attribs = { 0x80U, 0x00U, 0xC4U, 0x00U, 0x71U };
        options.map_width = 2U;
        options.map_height = 2U;
        options.map_cells = { 0U, 2U, 4U, 1U };

        QByteArray raw = BuildSyntheticCtm7(options);
        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(load_result.value().warnings.isEmpty());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND), 1);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_MULTICOLOR1), 3);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_MULTICOLOR2), 5);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 9);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_FOREGROUND), 12);
        QCOMPARE(state.getCharMaterial(0), uint8_t { 8U });
        QCOMPARE(state.getCharMaterial(2), uint8_t { 12U });
        QCOMPARE(state.getCharMaterial(4), uint8_t { 7U });
        QCOMPARE(state.getTileIndexFromMap(QPoint(0, 1)), 4);
    }

    // 2. Text_MC + Per-tile + 2x3 Arbitrary Tile System with colors, tags, and names.
    {
        SyntheticCtm7Options options;
        options.display_mode = 1U;
        options.color_method = 1U;
        options.has_tile_system = true;
        options.bg_colors = { 0U, 8U, 9U, 10U };
        options.char_color = 1U;
        options.num_chars = 12U;
        options.char_attribs.assign(12U, 0x00U);
        options.num_tiles = 2U;
        options.tile_width = 2U;
        options.tile_height = 3U;
        options.tile_data = {
            0U,
            1U,
            2U,
            3U,
            4U,
            5U,
            6U,
            7U,
            8U,
            9U,
            10U,
            11U,
        };
        options.tile_colors = { 0xF4U, 0xFBU };
        options.tile_tags = { 0x09U, 0xE1U };
        options.tile_names = { QByteArray("PillarTop"), QByteArray("PillarBase") };
        options.map_width = 2U;
        options.map_height = 1U;
        options.map_cells = { 0U, 1U };

        QByteArray raw = BuildSyntheticCtm7(options);
        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(load_result.value().warnings.isEmpty());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_TILE);
        QCOMPARE(state.tileProperties().size, QSize(2, 3));
        QCOMPARE(state.getTileCharIndex(1, 1, 2), 11);
        QCOMPARE(state.tileColors()[0], uint8_t { 4U });
        QCOMPARE(state.tileColors()[1], uint8_t { 11U });
        QCOMPARE(state.getTileTag(0), uint8_t { 0x09U });
        QCOMPARE(state.getTileTag(1), uint8_t { 0xE1U });
        QCOMPARE(state.getTileName(0), QStringLiteral("PillarTop"));
        QCOMPARE(state.getTileName(1), QStringLiteral("PillarBase"));
    }

    // 3. Text_EC (ECM, display_mode = 2) + Per-char (color_method = 2) + 2x2 Arbitrary tiles.
    {
        SyntheticCtm7Options options;
        options.display_mode = 2U;
        options.color_method = 2U;
        options.has_tile_system = true;
        options.bg_colors = { 0U, 6U, 2U, 5U };
        options.num_chars = 8U;
        options.char_attribs = { 0x11U, 0x27U, 0x3AU, 0x4EU, 0x52U, 0x63U, 0x74U, 0x85U };
        options.num_tiles = 2U;
        options.tile_width = 2U;
        options.tile_height = 2U;
        options.tile_data = { 0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U };
        options.tile_tags = { 0x10U, 0x20U };
        options.tile_names = { QByteArray("EcmA"), QByteArray("EcmB") };
        options.map_width = 2U;
        options.map_height = 1U;
        options.map_cells = { 0U, 1U };

        QByteArray raw = BuildSyntheticCtm7(options);
        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(load_result.value().warnings.isEmpty());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_EXTENDED_COLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND), 0);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_MULTICOLOR1), 6);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_MULTICOLOR2), 2);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 5);
        QCOMPARE(state.charColors()[0], uint8_t { 1U });
        QCOMPARE(state.charColors()[1], uint8_t { 7U });
        QCOMPARE(state.charColors()[2], uint8_t { 10U });
        QCOMPARE(state.charColors()[3], uint8_t { 14U });
        QCOMPARE(state.getCharMaterial(0), uint8_t { 1U });
        QCOMPARE(state.getCharMaterial(7), uint8_t { 8U });
        QCOMPARE(state.getTileTag(1), uint8_t { 0x20U });
        QCOMPARE(state.getTileName(1), QStringLiteral("EcmB"));
    }

    // 4. Clamping in CTM v7 (num_chars > 256, num_tiles > 1024, map cell > limit).
    {
        SyntheticCtm7Options options;
        options.display_mode = 2U;
        options.color_method = 2U;
        options.has_tile_system = true;
        options.num_chars = 280U;
        options.char_attribs.assign(280U, 0x9CU);
        options.num_tiles = 1028U;
        options.tile_width = 1U;
        options.tile_height = 1U;
        options.map_width = 2U;
        options.map_height = 1U;
        options.map_cells = { 0U, 1027U };

        QByteArray raw = BuildSyntheticCtm7(options);
        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
        QCOMPARE(state.maxTiles(), State::kMaxArbitraryTiles);
        QCOMPARE(state.charColors()[255], uint8_t { 0x0CU });
        QCOMPARE(state.getCharMaterial(255), uint8_t { 0x09U });
        QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), 1023);
        QVERIFY(load_result.value().warnings.size() >= 4);
    }
}

void StateImportTest::testCtm8TextBitmapAndPrototype82()
{
    // 1. CTM v8 Text_HR + Per-project + low-nybble CHARMATRS (high nybble masked).
    {
        SyntheticCtm8Options options;
        options.version = 8U;
        options.display_mode = 0U;
        options.color_method = 0U;
        options.has_tile_system = false;
        options.bg_colors = { 0xF6U, 0xF2U, 0xF5U, 0xF9U };
        options.proj_colors = { 0xFEU, 0xF3U, 0xF7U };
        options.num_chars = 6U;
        options.char_materials = { 0xF4U, 0x00U, 0xA9U, 0x00U, 0x02U, 0xF0U };
        options.map_width = 3U;
        options.map_height = 1U;
        options.map_cells = { 0U, 2U, 5U };

        QByteArray raw = BuildSyntheticCtm8(options);
        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(load_result.value().warnings.isEmpty());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_HIRES);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_GLOBAL);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND), 6);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_MULTICOLOR1), 2);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_MULTICOLOR2), 5);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 9);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_FOREGROUND), 14);
        QCOMPARE(state.getCharMaterial(0), uint8_t { 4U });
        QCOMPARE(state.getCharMaterial(2), uint8_t { 9U });
        QCOMPARE(state.getCharMaterial(5), uint8_t { 0U });
    }

    // 2. CTM v8 Text_MC + Per-char (separate MTRXCOLRS_CHARS) + 2x2 tiles + tags + names.
    {
        SyntheticCtm8Options options;
        options.version = 8U;
        options.display_mode = 1U;
        options.color_method = 2U;
        options.has_tile_system = true;
        options.num_chars = 4U;
        options.char_materials = { 1U, 2U, 3U, 4U };
        options.char_colors = { 0xFAU, 0xFBU, 0xFCU, 0xFDU };
        options.num_tiles = 1U;
        options.tile_width = 2U;
        options.tile_height = 2U;
        options.tile_data = { 0U, 1U, 2U, 3U };
        options.tile_tags = { 0x7AU };
        options.tile_names = { QByteArray("V8Tile") };
        options.map_width = 1U;
        options.map_height = 1U;
        options.map_cells = { 0U };

        QByteArray raw = BuildSyntheticCtm8(options);
        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(load_result.value().warnings.isEmpty());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.charColors()[0], uint8_t { 10U });
        QCOMPARE(state.charColors()[3], uint8_t { 13U });
        QCOMPARE(state.getCharMaterial(0), uint8_t { 1U });
        QCOMPARE(state.getCharMaterial(3), uint8_t { 4U });
        QCOMPARE(state.getTileTag(0), uint8_t { 0x7AU });
        QCOMPARE(state.getTileName(0), QStringLiteral("V8Tile"));
    }

    // 3. CTM v8 prototype version 82 (0x52) Text_EC + Per-tile.
    {
        SyntheticCtm8Options options;
        options.version = 82U;
        options.display_mode = 2U;
        options.color_method = 1U;
        options.has_tile_system = true;
        options.bg_colors = { 0U, 4U, 8U, 12U };
        options.num_chars = 8U;
        options.num_tiles = 2U;
        options.tile_width = 2U;
        options.tile_height = 2U;
        options.tile_data = { 0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U };
        options.tile_colors = { 0xF3U, 0xF7U };
        options.tile_tags = { 0x05U, 0x06U };
        options.tile_names = { QByteArray("ProtoA"), QByteArray("ProtoB") };
        options.map_width = 2U;
        options.map_height = 1U;
        options.map_cells = { 0U, 1U };

        QByteArray raw = BuildSyntheticCtm8(options);
        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(load_result.value().warnings.isEmpty());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_EXTENDED_COLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_TILE);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 12);
        QCOMPARE(state.tileColors()[0], uint8_t { 3U });
        QCOMPARE(state.tileColors()[1], uint8_t { 7U });
        QCOMPARE(state.getTileTag(1), uint8_t { 0x06U });
        QCOMPARE(state.getTileName(1), QStringLiteral("ProtoB"));
    }

    // 4. CTM v8 Bitmap_HR (stride 2: VmxLo, VmxHi), TILESYS = false, 1,000 chars, Per-char.
    {
        SyntheticCtm8Options options;
        options.version = 8U;
        options.display_mode = 3U;
        options.color_method = 2U;
        options.has_tile_system = false;
        options.bg_colors = { 0U, 2U, 3U, 4U };
        options.proj_colors = { 14U, 6U, 1U }; // CmxLo=14, VmxLo=6, VmxHi=1.
        options.num_chars = 1000U;
        options.charset_bytes.assign(1000U * 8U, 0x00U);
        options.charset_bytes[999U * 8U] = 0xC3U;
        options.char_colors.resize(1000U * 2U, 0U);
        for (size_t i = 0U; i < 1000U; ++i) {
            options.char_colors[i * 2U + 0U] = static_cast<uint8_t>((i + 1U) & 0x0FU);
            options.char_colors[i * 2U + 1U] = static_cast<uint8_t>((i + 7U) & 0x0FU);
        }
        options.map_width = 40U;
        options.map_height = 25U;
        options.map_cells.resize(1000U, 0U);
        for (size_t i = 0U; i < 1000U; ++i) {
            options.map_cells[i] = static_cast<uint16_t>(i);
        }

        QByteArray raw = BuildSyntheticCtm8(options);
        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(load_result.value().warnings.isEmpty());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_HIRES);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(state.activeCharCount(), 1000);
        QCOMPARE(state.charset()[999U * 8U], uint8_t { 0xC3U });
        const uint8_t expected_screen_999 = static_cast<uint8_t>((((999U + 7U) & 0x0FU) << 4U) | ((999U + 1U) & 0x0FU));
        QCOMPARE(state.getScreenColorForChar(999), expected_screen_999);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND), 0);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_MULTICOLOR1), 1);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_MULTICOLOR2), 6);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_FOREGROUND), 14);
        QCOMPARE(state.getGlobalColorForPen(State::PEN_BACKGROUND3), 4);
    }

    // 5. CTM v8 prototype version 82 Bitmap_MC (stride 3: CmxLo, VmxLo, VmxHi) + Per-tile + >4096 clamping.
    {
        SyntheticCtm8Options options;
        options.version = 82U;
        options.display_mode = 4U;
        options.color_method = 1U;
        options.has_tile_system = true;
        options.bg_colors = { 6U, 0U, 0U, 9U };
        options.proj_colors = { 13U, 5U, 10U };
        options.num_chars = 320U;
        options.charset_bytes.assign(320U * 8U, 0x55U);
        options.char_materials.assign(320U, 0U);
        options.char_materials[319U] = 0x0EU;
        options.num_tiles = 2U;
        options.tile_width = 2U;
        options.tile_height = 2U;
        options.tile_data = { 0U, 1U, 2U, 3U, 300U, 301U, 302U, 319U };
        options.tile_colors = { 14U, 2U, 7U, 15U, 3U, 8U };
        options.tile_tags = { 0x41U, 0x42U };
        options.tile_names = { QByteArray("Bmp0"), QByteArray("Bmp1") };
        options.map_width = 2U;
        options.map_height = 1U;
        options.map_cells = { 0U, 1U };

        QByteArray raw = BuildSyntheticCtm8(options);
        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
        QVERIFY(load_result.value().warnings.isEmpty());
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(state.getForegroundColorMode(), State::FOREGROUND_COLOR_PER_TILE);
        QCOMPARE(state.activeCharCount(), 320);
        QCOMPARE(state.getTileCharIndex(1, 1, 1), 319);
        QCOMPARE(state.getCharMaterial(319), uint8_t { 0x0EU });
        QCOMPARE(state.tileColors()[0], uint8_t { 14U });
        QCOMPARE(state.getScreenColorForTile(0), uint8_t { 0x72U });
        QCOMPARE(state.tileColors()[1], uint8_t { 15U });
        QCOMPARE(state.getScreenColorForTile(1), uint8_t { 0x83U });
        QCOMPARE(state.getTileTag(1), uint8_t { 0x42U });
        QCOMPARE(state.getTileName(1), QStringLiteral("Bmp1"));
    }
    {
        SyntheticCtm8Options options;
        options.version = 8U;
        options.display_mode = 3U;
        options.color_method = 0U;
        options.has_tile_system = false;
        options.num_chars = 4100U;
        options.charset_bytes.assign(4100U * 8U, 0x33U);
        options.map_width = 2U;
        options.map_height = 1U;
        options.map_cells = { 4095U, 4099U };

        QByteArray raw = BuildSyntheticCtm8(options);
        QBuffer input_buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.isOk() ? QString() : load_result.error().detail));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
        QCOMPARE(state.activeCharCount(), State::kMaxBitmapChars);
        QCOMPARE(state.getTileIndexFromMap(QPoint(1, 0)), 4095);
        QVERIFY(load_result.value().warnings.size() >= 2);
    }
}

void StateImportTest::testCtm678AdversarialRejectionAndStateIsolation()
{
    constexpr qsizetype kCtm6HeaderSize = static_cast<qsizetype>(sizeof(StateImport::CTMHeader6));
    constexpr qsizetype kCtm7HeaderSize = static_cast<qsizetype>(sizeof(StateImport::CTMHeader7));
    constexpr qsizetype kCtm8HeaderSize = static_cast<qsizetype>(sizeof(StateImport::CTMHeader8));

    // 1. Truncated headers (<sizeof(CTMHeader6) for v6, <sizeof(CTMHeader7) for v7,
    //    <sizeof(CTMHeader8) for v8/82) -> FileTooSmall.
    struct TruncatedCase {
        uint8_t version;
        int length;
    };
    constexpr std::array<TruncatedCase, 4> kTruncatedHeaderCases { {
        { 6U, static_cast<int>(sizeof(StateImport::CTMHeader6)) - 1 },
        { 7U, static_cast<int>(sizeof(StateImport::CTMHeader7)) - 1 },
        { 8U, static_cast<int>(sizeof(StateImport::CTMHeader8)) - 1 },
        { 82U, static_cast<int>(sizeof(StateImport::CTMHeader8)) - 1 },
    } };
    for (const TruncatedCase& truncated_case : kTruncatedHeaderCases) {
        State state;
        QVERIFY(SeedIsolationState(state));
        QByteArray raw("CTM", 3);
        raw.append(static_cast<char>(truncated_case.version));
        raw.append(static_cast<qsizetype>(truncated_case.length - 4), '\x00');
        QBuffer input_buffer(&raw);
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::FileTooSmall);
        const QString isolation_error = DescribeIsolationStateMismatch(state);
        QVERIFY2(isolation_error.isEmpty(), qPrintable(isolation_error));
    }

    // 2. Unsupported versions (3, 10, 81, 83) -> UnsupportedVersion.
    for (const uint8_t unsupported_version : { uint8_t { 3U }, uint8_t { 10U }, uint8_t { 81U }, uint8_t { 83U } }) {
        State state;
        QVERIFY(SeedIsolationState(state));
        QByteArray raw("CTM", 3);
        raw.append(static_cast<char>(unsupported_version));
        raw.append(16, '\x00');
        QBuffer input_buffer(&raw);
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
        QVERIFY(!load_result.isOk());
        QCOMPARE(load_result.error().code, vchar64::ErrorCode::UnsupportedVersion);
        const QString isolation_error = DescribeIsolationStateMismatch(state);
        QVERIFY2(isolation_error.isEmpty(), qPrintable(isolation_error));
    }

    // 3. Out-of-bounds header fields across v6, v7 (rejecting Bitmap modes 3 & 4), and v8.
    {
        struct RejectedHeaderCase {
            const char* label;
            QByteArray payload;
        };

        std::vector<RejectedHeaderCase> rejected_cases;
        {
            SyntheticCtm6Options v6_bad_color_options;
            v6_bad_color_options.color_method = 3U;
            rejected_cases.push_back({ "v6_bad_color_method", BuildSyntheticCtm6(v6_bad_color_options) });

            SyntheticCtm6Options v6_per_tile_without_tile_system_options;
            v6_per_tile_without_tile_system_options.color_method = 1U;
            v6_per_tile_without_tile_system_options.has_tile_system = false;
            rejected_cases.push_back({ "v6_per_tile_without_tile_system", BuildSyntheticCtm6(v6_per_tile_without_tile_system_options) });

            for (const uint8_t bad_v7_mode : { uint8_t { 3U }, uint8_t { 4U } }) {
                SyntheticCtm7Options v7_bad_mode_options;
                v7_bad_mode_options.display_mode = bad_v7_mode;
                rejected_cases.push_back({
                    (bad_v7_mode == 3U) ? "v7_bitmap_hires_mode" : "v7_bitmap_multicolor_mode",
                    BuildSyntheticCtm7(v7_bad_mode_options),
                });
            }

            SyntheticCtm7Options v7_per_tile_without_tile_system_options;
            v7_per_tile_without_tile_system_options.color_method = 1U;
            v7_per_tile_without_tile_system_options.has_tile_system = false;
            rejected_cases.push_back({ "v7_per_tile_without_tile_system", BuildSyntheticCtm7(v7_per_tile_without_tile_system_options) });

            SyntheticCtm8Options v8_bad_mode_options;
            v8_bad_mode_options.display_mode = 5U;
            rejected_cases.push_back({ "v8_out_of_bounds_display_mode", BuildSyntheticCtm8(v8_bad_mode_options) });

            SyntheticCtm8Options v8_per_tile_without_tile_system_options;
            v8_per_tile_without_tile_system_options.version = 82U;
            v8_per_tile_without_tile_system_options.color_method = 1U;
            v8_per_tile_without_tile_system_options.has_tile_system = false;
            rejected_cases.push_back({ "v8_proto82_per_tile_without_tile_system", BuildSyntheticCtm8(v8_per_tile_without_tile_system_options) });
        }

        State state;
        QVERIFY(SeedIsolationState(state));
        for (RejectedHeaderCase& rejected_case : rejected_cases) {
            QBuffer input_buffer(&rejected_case.payload);
            const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, input_buffer);
            QVERIFY2(!load_result.isOk(), rejected_case.label);
            QCOMPARE(load_result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
            const QString isolation_error = DescribeIsolationStateMismatch(state);
            QVERIFY2(
                isolation_error.isEmpty(),
                qPrintable(QStringLiteral("%1: %2").arg(QString::fromUtf8(rejected_case.label), isolation_error)));
        }
    }

    // 4. Corrupted block markers -> InvalidMagic in v6, v7, and v8.
    {
        State state;
        QVERIFY(SeedIsolationState(state));

        QByteArray bad_v6_payload = BuildSyntheticCtm6(SyntheticCtm6Options { });
        bad_v6_payload[kCtm6HeaderSize + 1] = static_cast<char>(0xB7U);
        QBuffer v6_buffer(&bad_v6_payload);
        const vchar64::Result<vchar64::ImportReport> v6_result = StateImport::loadCTM(state, v6_buffer);
        QVERIFY(!v6_result.isOk());
        QCOMPARE(v6_result.error().code, vchar64::ErrorCode::InvalidMagic);
        const QString v6_isolation_error = DescribeIsolationStateMismatch(state);
        QVERIFY2(v6_isolation_error.isEmpty(), qPrintable(v6_isolation_error));

        QByteArray bad_v7_payload = BuildSyntheticCtm7(SyntheticCtm7Options { });
        bad_v7_payload[kCtm7HeaderSize] = static_cast<char>(0x00U);
        QBuffer v7_buffer(&bad_v7_payload);
        const vchar64::Result<vchar64::ImportReport> v7_result = StateImport::loadCTM(state, v7_buffer);
        QVERIFY(!v7_result.isOk());
        QCOMPARE(v7_result.error().code, vchar64::ErrorCode::InvalidMagic);
        const QString v7_isolation_error = DescribeIsolationStateMismatch(state);
        QVERIFY2(v7_isolation_error.isEmpty(), qPrintable(v7_isolation_error));

        QByteArray bad_v8_payload = BuildSyntheticCtm8(SyntheticCtm8Options { });
        bad_v8_payload[kCtm8HeaderSize + 1] = static_cast<char>(0xB4U);
        QBuffer v8_buffer(&bad_v8_payload);
        const vchar64::Result<vchar64::ImportReport> v8_result = StateImport::loadCTM(state, v8_buffer);
        QVERIFY(!v8_result.isOk());
        QCOMPARE(v8_result.error().code, vchar64::ErrorCode::InvalidMagic);
        const QString v8_isolation_error = DescribeIsolationStateMismatch(state);
        QVERIFY2(v8_isolation_error.isEmpty(), qPrintable(v8_isolation_error));
    }

    // 5. OOM bomb pre-allocation guards (4096x4096 map on tiny stream) in v6, v7, and v8.
    {
        SyntheticCtm6Options v6_overflow;
        v6_overflow.num_chars = 1U;
        v6_overflow.map_width = 1U;
        v6_overflow.map_height = 1U;
        SyntheticCtm7Options v7_overflow;
        v7_overflow.num_chars = 1U;
        v7_overflow.map_width = 1U;
        v7_overflow.map_height = 1U;
        SyntheticCtm8Options v8_overflow;
        v8_overflow.num_chars = 1U;
        v8_overflow.map_width = 1U;
        v8_overflow.map_height = 1U;
        for (QByteArray raw : {
                 BuildSyntheticCtm6(v6_overflow),
                 BuildSyntheticCtm7(v7_overflow),
                 BuildSyntheticCtm8(v8_overflow),
             }) {
            State state;
            QVERIFY(SeedIsolationState(state));
            const qsizetype map_dimensions_offset = raw.size() - 6;
            qToLittleEndian<quint16>(4096U, reinterpret_cast<uchar*>(raw.data() + map_dimensions_offset));
            qToLittleEndian<quint16>(4096U, reinterpret_cast<uchar*>(raw.data() + map_dimensions_offset + 2));
            const qint64 expected_stop_pos = static_cast<qint64>(map_dimensions_offset + 4);
            raw.append(62, '\x55'); // 64 trailing map payload bytes that must remain unread.
            CountingBufferDevice device(raw);
            QVERIFY(device.open(QIODevice::ReadOnly | QIODevice::Unbuffered));
            const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadCTM(state, device);
            QVERIFY(!load_result.isOk());
            QCOMPARE(load_result.error().code, vchar64::ErrorCode::FileReadFailed);
            QCOMPARE(device.pos(), expected_stop_pos);
            QCOMPARE(device.bytes_read(), expected_stop_pos + 4);
            const QString isolation_error = DescribeIsolationStateMismatch(state);
            QVERIFY2(isolation_error.isEmpty(), qPrintable(isolation_error));
        }
    }

    // 6. Truncated CHARATTS (v6), truncated Bitmap color block (v8), and unterminated TILENAMES (v7).
    {
        State state;
        QVERIFY(SeedIsolationState(state));

        SyntheticCtm6Options v6_options;
        v6_options.num_chars = 8U;
        QByteArray v6_truncated = BuildSyntheticCtm6(v6_options);
        // Header + marker (2) + count (2) + charset (64) + marker (2) + 3 of 8 CHARATTS bytes.
        v6_truncated.truncate(kCtm6HeaderSize + 2 + 2 + 64 + 2 + 3);
        QBuffer v6_buffer(&v6_truncated);
        const vchar64::Result<vchar64::ImportReport> v6_result = StateImport::loadCTM(state, v6_buffer);
        QVERIFY(!v6_result.isOk());
        QCOMPARE(v6_result.error().code, vchar64::ErrorCode::FileReadFailed);
        const QString v6_isolation_error = DescribeIsolationStateMismatch(state);
        QVERIFY2(v6_isolation_error.isEmpty(), qPrintable(v6_isolation_error));

        SyntheticCtm8Options v8_options;
        v8_options.display_mode = 4U;
        v8_options.color_method = 2U;
        v8_options.num_chars = 8U;
        QByteArray v8_truncated = BuildSyntheticCtm8(v8_options);
        // Header + block 0 (2+2+64) + block 1 (2+8) + marker (2) + 10 of 24 bitmap color bytes.
        v8_truncated.truncate(kCtm8HeaderSize + 2 + 2 + 64 + 2 + 8 + 2 + 10);
        QBuffer v8_buffer(&v8_truncated);
        const vchar64::Result<vchar64::ImportReport> v8_result = StateImport::loadCTM(state, v8_buffer);
        QVERIFY(!v8_result.isOk());
        QCOMPARE(v8_result.error().code, vchar64::ErrorCode::FileReadFailed);
        const QString v8_isolation_error = DescribeIsolationStateMismatch(state);
        QVERIFY2(v8_isolation_error.isEmpty(), qPrintable(v8_isolation_error));

        SyntheticCtm7Options v7_options;
        v7_options.has_tile_system = true;
        v7_options.num_chars = 4U;
        v7_options.num_tiles = 2U;
        v7_options.tile_width = 1U;
        v7_options.tile_height = 1U;
        v7_options.tile_names = { QByteArray("First"), QByteArray("Second") };
        QByteArray v7_unterminated = BuildSyntheticCtm7(v7_options);
        const qsizetype first_name_offset = v7_unterminated.indexOf("First");
        QVERIFY(first_name_offset > 0);
        v7_unterminated.truncate(first_name_offset);
        v7_unterminated.append(32, 'Z');
        QBuffer v7_buffer(&v7_unterminated);
        const vchar64::Result<vchar64::ImportReport> v7_result = StateImport::loadCTM(state, v7_buffer);
        QVERIFY(!v7_result.isOk());
        QCOMPARE(v7_result.error().code, vchar64::ErrorCode::FileReadFailed);
        const QString v7_isolation_error = DescribeIsolationStateMismatch(state);
        QVERIFY2(v7_isolation_error.isEmpty(), qPrintable(v7_isolation_error));
    }

    // 7. State::openFile end-to-end into a reused Bitmap + Room Grid State resets bitmap planes and Room Grid.
    {
        State state;
        SyntheticCtm9Options bitmap_seed;
        bitmap_seed.display_mode = 4U;
        bitmap_seed.color_method = 2U;
        bitmap_seed.num_chars = 16U;
        bitmap_seed.map_width = 4U;
        bitmap_seed.map_height = 2U;
        QByteArray raw_v9 = BuildSyntheticCtm9(bitmap_seed);
        // Enable Flexi-Grid (10x8) in CTMHeader9 flexi_grid_width / flexi_grid_height / flexi_grid_config.
        constexpr qsizetype kCtm9FlexiGridWidthOffset = static_cast<qsizetype>(
            offsetof(StateImport::CTMHeader9, flexi_grid_width));
        constexpr qsizetype kCtm9FlexiGridHeightOffset = static_cast<qsizetype>(
            offsetof(StateImport::CTMHeader9, flexi_grid_height));
        constexpr qsizetype kCtm9FlexiGridConfigOffset = static_cast<qsizetype>(
            offsetof(StateImport::CTMHeader9, flexi_grid_config));
        qToLittleEndian<quint16>(10U, reinterpret_cast<uchar*>(raw_v9.data() + kCtm9FlexiGridWidthOffset));
        qToLittleEndian<quint16>(8U, reinterpret_cast<uchar*>(raw_v9.data() + kCtm9FlexiGridHeightOffset));
        raw_v9[kCtm9FlexiGridConfigOffset] = static_cast<char>(0x80U);
        QBuffer v9_buffer(&raw_v9);
        const vchar64::Result<vchar64::ImportReport> v9_result = StateImport::loadCTM(state, v9_buffer);
        QVERIFY2(v9_result.isOk(), qPrintable(v9_result.errorMessage()));
        QVERIFY(state.isBitmapMode());
        QVERIFY(state.roomGrid().enabled);

        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString ctm7_path = temp_dir.filePath(QStringLiteral("reused_target.ctm"));
        SyntheticCtm7Options ctm7_options;
        ctm7_options.display_mode = 2U;
        ctm7_options.color_method = 0U;
        ctm7_options.bg_colors = { 0U, 1U, 2U, 3U };
        ctm7_options.num_chars = 8U;
        ctm7_options.map_width = 3U;
        ctm7_options.map_height = 2U;
        const QByteArray raw_ctm7 = BuildSyntheticCtm7(ctm7_options);
        QFile output_file(ctm7_path);
        QVERIFY(output_file.open(QIODevice::WriteOnly));
        QCOMPARE(output_file.write(raw_ctm7), static_cast<qint64>(raw_ctm7.size()));
        output_file.close();

        const vchar64::Result<vchar64::ImportReport> open_result = state.openFile(ctm7_path);
        QVERIFY2(open_result.isOk(), qPrintable(open_result.errorMessage()));
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_EXTENDED_COLOR);
        QVERIFY(!state.isBitmapMode());
        QVERIFY(!state.hasAnyScreenColorMap());
        QVERIFY(!state.roomGrid().enabled);
        QCOMPARE(state.getUndoStack()->count(), 0);
    }
}

void StateImportTest::testVChar64V6EntityChunkOver1MiBRoundTripAndBounds()
{
    // Regression for B-12: valid multi-map v6 projects whose "ENTY" chunk
    // exceeds 1 MiB must save and reload losslessly, while oversized non-ENTY
    // chunks, >32 MiB ENTY chunks, and truncated >1 MiB ENTY chunks still fail
    // closed before allocation.
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // 1. Build a 36-map project with 3,600 entities per map (~1.17 MiB ENTY payload).
    State source_state;
    source_state.setMapSize(QSize(40, 25));
    constexpr int kMapCount = 36;
    constexpr int kEntitiesPerMap = 3600;
    for (int i = 1; i < kMapCount; ++i) {
        QVERIFY(source_state.canAddMap());
        source_state.mapAdd();
    }
    QCOMPARE(source_state.getMapCount(), kMapCount);

    std::vector<vchar64::MapEntityLayer> layers(static_cast<size_t>(kMapCount));
    for (int map_index = 0; map_index < kMapCount; ++map_index) {
        layers[static_cast<size_t>(map_index)].entities.reserve(static_cast<size_t>(kEntitiesPerMap));
        for (int entity_index = 0; entity_index < kEntitiesPerMap; ++entity_index) {
            vchar64::MapEntity entity;
            entity.x = static_cast<uint16_t>(entity_index % 40);
            entity.y = static_cast<uint16_t>((entity_index / 40) % 25);
            entity.typeId = static_cast<uint8_t>((map_index + entity_index) & 0x03);
            entity.params = {
                static_cast<uint8_t>(map_index & 0xFF),
                static_cast<uint8_t>(entity_index & 0xFF),
                static_cast<uint8_t>((entity_index >> 8) & 0xFF),
                0xA5U,
            };
            layers[static_cast<size_t>(map_index)].entities.push_back(entity);
        }
    }
    source_state.setEntityDataDirect(vchar64::MakeDefaultEntityTypes(), layers);

    const QString project_path = temp_dir.filePath(QStringLiteral("b12_large_entities.vchar64proj"));
    const vchar64::Result<qint64> save_result = StateExport::saveVChar64(source_state, project_path);
    QVERIFY2(save_result.isOk(), qPrintable(save_result.errorMessage()));
    QVERIFY(save_result.value() > static_cast<qint64>(StateImport::kMaxMetadataChunkBytes));

    State reloaded_state;
    const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(
        reloaded_state,
        project_path);
    QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
    QCOMPARE(reloaded_state.getMapCount(), kMapCount);
    QCOMPARE(reloaded_state.entityLayer(0).entities.size(), static_cast<size_t>(kEntitiesPerMap));
    QCOMPARE(reloaded_state.entityLayer(17).entities.size(), static_cast<size_t>(kEntitiesPerMap));
    QCOMPARE(reloaded_state.entityLayer(35).entities.size(), static_cast<size_t>(kEntitiesPerMap));
    QCOMPARE(reloaded_state.entityLayer(17).entities[1234], layers[17].entities[1234]);
    QCOMPARE(reloaded_state.entityLayer(35).entities[3599], layers[35].entities[3599]);

    // 2. Build a minimal valid v6 project baseline so we can append adversarial
    //    metadata chunk headers directly onto it.
    State minimal_state;
    minimal_state.setMapSize(QSize(2, 2));
    minimal_state.setMapNameDirect(0, QStringLiteral("Base"));
    const QString base_v6_path = temp_dir.filePath(QStringLiteral("b12_base_v6.vchar64proj"));
    const vchar64::Result<qint64> base_save = StateExport::saveVChar64(minimal_state, base_v6_path);
    QVERIFY2(base_save.isOk(), qPrintable(base_save.errorMessage()));
    QFile base_file(base_v6_path);
    QVERIFY(base_file.open(QIODevice::ReadOnly));
    const QByteArray base_v6_bytes = base_file.readAll();
    base_file.close();

    auto append_chunk_header = [](QByteArray& target, const char fourcc[4], uint32_t length) {
        target.append(fourcc, 4);
        std::array<char, 4> len_bytes { };
        qToLittleEndian<quint32>(length, reinterpret_cast<uchar*>(len_bytes.data()));
        target.append(len_bytes.data(), 4);
    };

    // 2a. Non-ENTY chunk exceeding 1 MiB fails closed with HeaderOutOfBounds.
    {
        QByteArray bad_non_enty = base_v6_bytes;
        append_chunk_header(bad_non_enty, "XXXX", StateImport::kMaxMetadataChunkBytes + 1U);
        bad_non_enty.append(32, '\x00');
        QBuffer buffer(&bad_non_enty);
        State target;
        const vchar64::Result<vchar64::ImportReport> res = StateImport::loadVChar64(target, buffer);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
    }

    // 2b. ENTY chunk exceeding 32 MiB fails closed with HeaderOutOfBounds.
    {
        QByteArray bad_huge_enty = base_v6_bytes;
        append_chunk_header(bad_huge_enty, "ENTY", StateImport::kMaxEntityMetadataChunkBytes + 1U);
        bad_huge_enty.append(32, '\x00');
        QBuffer buffer(&bad_huge_enty);
        State target;
        const vchar64::Result<vchar64::ImportReport> res = StateImport::loadVChar64(target, buffer);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
    }

    // 2c. Truncated ENTY chunk claiming 2 MiB with only 16 trailing bytes fails
    //     closed before allocation via HasRemainingBytes() without reading the
    //     trailing payload bytes.
    {
        QByteArray truncated_enty = base_v6_bytes;
        append_chunk_header(truncated_enty, "ENTY", 2U * 1024U * 1024U);
        const qint64 expected_header_only_bytes = truncated_enty.size();
        truncated_enty.append(16, '\x55');
        CountingBufferDevice device(truncated_enty);
        QVERIFY(device.open(QIODevice::ReadOnly | QIODevice::Unbuffered));
        State target;
        const vchar64::Result<vchar64::ImportReport> res = StateImport::loadVChar64(target, device);
        QVERIFY(!res.isOk());
        QCOMPARE(res.error().code, vchar64::ErrorCode::FileReadFailed);
        QCOMPARE(device.bytes_read(), expected_header_only_bytes);
    }
}

void StateImportTest::testWave3V5Formulaic16BitClampV6ChclTextAndMnamTrailing()
{
    auto append_chunk = [](QByteArray& target, const char fourcc[4], const QByteArray& payload) {
        target.append(fourcc, 4);
        std::array<char, 4> len_bytes { };
        qToLittleEndian<quint32>(
            static_cast<quint32>(payload.size()),
            reinterpret_cast<uchar*>(len_bytes.data()));
        target.append(len_bytes.data(), 4);
        target.append(payload);
    };

    // 1. VChar64 v5 Formulaic 16-bit map cells exceeding v5_num_tiles (e.g. 0xFFFF)
    //    must clamp to v5_num_tiles - 1 with a warning.
    {
        StateImport::VChar64Header header { };
        std::memcpy(header.id, "VChar", 5);
        header.version = 5U;
        header.num_chars = qToLittleEndian<quint16>(256U);
        header.tile_width = 2U;
        header.tile_height = 2U;
        header.char_interleaved = 1U;
        header.map_width = qToLittleEndian<quint16>(2U);
        header.map_height = qToLittleEndian<quint16>(1U);
        header.num_maps = 1U;

        // Formulaic 2x2 has formulaMaxTiles == 64; use 16-bit map cells (width == 2).
        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        AppendV5ExtHeader(raw, /*layout_mode=*/0U, /*map_cell_width=*/2U, /*num_tiles=*/64U, /*colors_count=*/64U);
        raw.append(2048, '\x00'); // Charset.
        raw.append(64, '\x01'); // Tile colors.
        AppendCtm9Le16(raw, 0x0007U); // Cell 0: valid tile 7.
        AppendCtm9Le16(raw, 0xFFFFU); // Cell 1: out-of-range -> must clamp to 63.
        raw.append(2, '\x03'); // 2 color-map bytes.

        QBuffer buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> result = StateImport::loadVChar64(state, buffer);
        QVERIFY2(result.isOk(), qPrintable(result.isOk() ? QString() : result.error().detail));
        QCOMPARE(state.maxTiles(), 64);
        QCOMPARE(state.map()[0], uint16_t { 7U });
        QCOMPARE(state.map()[1], uint16_t { 63U });
        QVERIFY(!result.value().warnings.isEmpty());
    }

    // 2. VChar64 v6 Text/ECM project with CHCL chunk claiming has_screen_colors == 1
    //    must never populate State::_charScreenColors.
    for (uint8_t vic_res : { uint8_t { 0U }, uint8_t { 2U } }) {
        StateImport::VChar64Header header { };
        std::memcpy(header.id, "VChar", 5);
        header.version = 6U;
        header.vic_res = vic_res; // 0=Hi-Res Text, 2=ECM.
        header.color_mode = 3U; // PER_CHAR_DEF.
        header.num_chars = qToLittleEndian<quint16>(256U);
        header.tile_width = 1U;
        header.tile_height = 1U;
        header.char_interleaved = 1U;
        header.map_width = qToLittleEndian<quint16>(2U);
        header.map_height = qToLittleEndian<quint16>(1U);
        header.num_maps = 1U;

        StateImport::VChar64V5ExtHeader ext_header = MakeV5ExtHeader(0U, 1U, 256U, 256U);
        ext_header.reserved[0] = 1U; // v6 tile_table_cell_width = 1.
        ext_header.reserved[4] = StateImport::kV6FlagHasMetadataChunks;

        QByteArray raw(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        raw.append(reinterpret_cast<const char*>(&ext_header), static_cast<qsizetype>(sizeof(ext_header)));
        raw.append(2048, '\x00'); // Charset.
        raw.append(256, '\x01'); // Tile colors.
        raw.append(2, '\x00'); // Map.
        raw.append(2, '\x01'); // Color map.

        QByteArray chcl;
        AppendCtm9Le16(chcl, 2U); // count = 2.
        chcl.append(static_cast<char>(0x05U));
        chcl.append(static_cast<char>(0x0AU));
        chcl.append(static_cast<char>(1U)); // has_screen_colors = 1 (illegal/ignored for Text/ECM).
        chcl.append(static_cast<char>(0x42U));
        chcl.append(static_cast<char>(0x73U));
        append_chunk(raw, "CHCL", chcl);

        QBuffer buffer(&raw);
        State state;
        const vchar64::Result<vchar64::ImportReport> result = StateImport::loadVChar64(state, buffer);
        QVERIFY2(result.isOk(), qPrintable(result.isOk() ? QString() : result.error().detail));
        QCOMPARE(state.charColors()[0], uint8_t { 5U });
        QCOMPARE(state.charColors()[1], uint8_t { 10U });
        QVERIFY(state.charScreenColors().empty());
    }

    // 3. VChar64 v6 MNAM chunk with an extra trailing garbage byte must fail closed.
    {
        State source;
        source.mapRename(0, QStringLiteral("Overworld"));
        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString saved_path = temp_dir.filePath(QStringLiteral("mnam_valid.vchar64proj"));
        QVERIFY(StateExport::saveVChar64(source, saved_path).isOk());

        QFile saved_file(saved_path);
        QVERIFY(saved_file.open(QIODevice::ReadOnly));
        QByteArray bytes = saved_file.readAll();

        const qsizetype mnam_pos = bytes.indexOf("MNAM");
        QVERIFY(mnam_pos > 0);
        const quint32 orig_len = qFromLittleEndian<quint32>(
            reinterpret_cast<const uchar*>(bytes.constData() + mnam_pos + 4));
        const qsizetype chunk_end = mnam_pos + 8 + static_cast<qsizetype>(orig_len);

        // Append 1 garbage byte to the MNAM chunk payload and bump its length header.
        qToLittleEndian<quint32>(
            orig_len + 1U,
            reinterpret_cast<uchar*>(bytes.data() + mnam_pos + 4));
        bytes.insert(chunk_end, '\xEE');

        QBuffer buffer(&bytes);
        State target;
        const vchar64::Result<vchar64::ImportReport> result = StateImport::loadVChar64(target, buffer);
        QVERIFY(!result.isOk());
        QCOMPARE(result.error().code, vchar64::ErrorCode::FileReadFailed);
    }
}

void StateImportTest::testPonytailAuditWave1And2ImportHardening()
{
    // 1. Finding 3: Unknown v6 chunks coalesce into one summary warning, and
    //    > kMaxMetadataChunks (256) rejects cleanly with HeaderOutOfBounds.
    {
        State source;
        source.mapRename(0, QStringLiteral("Base"));
        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString saved_path = temp_dir.filePath(QStringLiteral("chunks.vchar64proj"));
        QVERIFY(StateExport::saveVChar64(source, saved_path).isOk());

        QFile saved_file(saved_path);
        QVERIFY(saved_file.open(QIODevice::ReadOnly));
        const QByteArray base_bytes = saved_file.readAll();

        QByteArray ten_unknown = base_bytes;
        for (int i = 0; i < 10; ++i) {
            ten_unknown.append("XXXX\0\0\0\0", 8);
        }
        {
            QBuffer buf(&ten_unknown);
            State target;
            const vchar64::Result<vchar64::ImportReport> result = StateImport::loadVChar64(target, buf);
            QVERIFY(result.isOk());
            QCOMPARE(result.value().warnings.size(), 1);
            QVERIFY(result.value().warnings[0].contains(QStringLiteral("10")));
        }

        QByteArray flood = base_bytes;
        for (size_t i = 0U; i <= StateImport::kMaxMetadataChunks; ++i) {
            flood.append("XXXX\0\0\0\0", 8);
        }
        {
            QBuffer buf(&flood);
            State target;
            const vchar64::Result<vchar64::ImportReport> result = StateImport::loadVChar64(target, buf);
            QVERIFY(!result.isOk());
            QCOMPARE(result.error().code, vchar64::ErrorCode::HeaderOutOfBounds);
        }
    }

    // 2. Finding 9: CTM v4, expanded CTM v5, and v5 8-bit Formulaic 2x2 maps
    //    clamp out-of-range tile IDs to [0, maxTiles() - 1] with warnings.
    {
        QByteArray ctm4 = BuildSyntheticCtm4(
            /*expanded=*/1U,
            /*color_mode=*/0U,
            /*vic_res=*/0U,
            { 0U, 1U, 2U, 3U },
            /*num_chars_minus_one=*/255U,
            /*num_tiles_minus_one=*/63U,
            /*tile_width=*/2U,
            /*tile_height=*/2U,
            /*map_width=*/2U,
            /*map_height=*/1U,
            /*first_256_char_fill=*/0x11U,
            /*excess_char_fill=*/0x00U,
            /*attribute_fill=*/0x01U,
            /*map_fill=*/200U);
        QBuffer buf(&ctm4);
        QVERIFY(buf.open(QIODevice::ReadOnly));
        State target;
        const vchar64::Result<vchar64::ImportReport> result = StateImport::loadCTM(target, buf);
        QVERIFY2(result.isOk(), qPrintable(result.errorMessage()));
        QCOMPARE(target.maxTiles(), 64);
        QCOMPARE(target.map()[0], uint16_t { 63U });
        QCOMPARE(target.map()[1], uint16_t { 63U });
        QVERIFY(!result.value().warnings.isEmpty());
    }

    // 3. Finding 10: DeserializeAnimationChunk rejects trailing garbage and
    //    invalid enum values, and prunes out-of-range tile/char indices.
    {
        vchar64::AnimationSet set;
        set.tileAnimations.push_back(vchar64::TileAnimation {
            QStringLiteral("Valid"),
            2U,
            { { 2U, 4U }, { 999U, 4U } },
            false });
        set.tileAnimations.push_back(vchar64::TileAnimation {
            QStringLiteral("OobSource"),
            500U,
            { { 1U, 4U } },
            false });
        set.charCycles.push_back(vchar64::CharCycleAnimation {
            QStringLiteral("OobChar"),
            300U,
            vchar64::CycleDirection::kDown,
            4U,
            false });
        const QByteArray valid_chunk = vchar64::SerializeAnimationChunk(set);

        vchar64::AnimationSet parsed;
        QVERIFY(vchar64::DeserializeAnimationChunk(valid_chunk, &parsed, 64, 256));
        QCOMPARE(parsed.tileAnimations.size(), size_t { 1U });
        QCOMPARE(parsed.tileAnimations[0].frames.size(), size_t { 1U });
        QVERIFY(parsed.charCycles.empty());

        QByteArray with_trailing = valid_chunk;
        with_trailing.append('\x00');
        QVERIFY(!vchar64::DeserializeAnimationChunk(with_trailing, &parsed, 64, 256));

        QByteArray bad_standard = valid_chunk;
        bad_standard[1] = static_cast<char>(99);
        QVERIFY(!vchar64::DeserializeAnimationChunk(bad_standard, &parsed, 64, 256));
    }
}

void StateImportTest::testVChar64V6RoomColorOverridesRoundTripAndRendering()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // 1. Text Multicolor round-trip + per-room pixel verification in DocumentImageRenderer::renderMap().
    {
        State state;
        state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        state.setMapSize(QSize(4, 2));
        state.setPenColorDirect(State::PEN_BACKGROUND, 0U);
        state.setPenColorDirect(State::PEN_MULTICOLOR1, 2U);
        state.setPenColorDirect(State::PEN_MULTICOLOR2, 1U);
        state.setPenColorDirect(State::PEN_FOREGROUND, 9U);

        // Glyph 0: all 00 (BG), Glyph 1: all 01 (MC1).
        State::CharsetBuffer charset = state.charset();
        std::fill_n(charset.begin(), 8, uint8_t { 0x00U });
        std::fill_n(charset.begin() + 8, 8, uint8_t { 0x55U });
        State::MapBuffer map_cells { 1U, 1U, 1U, 1U, 1U, 1U, 1U, 1U };
        QVERIFY(state.assignImportedBuffers(
            charset,
            state.tileColors(),
            QSize(4, 2),
            { map_cells },
            { State::ColorMapBuffer(8U, State::TILE_COLORS_DEFAULT) },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            { },
            State::CHARACTER_MODE_MULTICOLOR));
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);
        state.setPenColorDirect(State::PEN_BACKGROUND, 0U);
        state.setPenColorDirect(State::PEN_MULTICOLOR1, 2U);
        state.setPenColorDirect(State::PEN_MULTICOLOR2, 1U);
        state.setPenColorDirect(State::PEN_FOREGROUND, 9U);

        State::RoomGridConfig grid;
        grid.enabled = true;
        grid.roomSize = QSize(2, 2);
        state.setRoomGridDirect(grid);

        State::RoomColorOverride r1_ov;
        r1_ov.enabled = true;
        r1_ov.penColors = { 6U, 5U, 7U, 13U, 0U };
        state.setRoomColorOverrideDirect(0, 1, r1_ov);

        const QString file_path = temp_dir.filePath(QStringLiteral("rcol_text_mc.vchar64proj"));
        QVERIFY(StateExport::saveVChar64(state, file_path).isOk());

        State loaded;
        const vchar64::Result<vchar64::ImportReport> res = StateImport::loadVChar64(loaded, file_path);
        QVERIFY2(res.isOk(), qPrintable(res.errorMessage()));
        QVERIFY(loaded.hasRoomColorOverrides(0));
        QCOMPARE(loaded.roomColorOverride(0, 0), nullptr);
        QVERIFY(loaded.roomColorOverride(0, 1) != nullptr);
        QCOMPARE(loaded.effectivePenColorForRoom(State::PEN_MULTICOLOR1, 0, 0), uint8_t { 2U });
        QCOMPARE(loaded.effectivePenColorForRoom(State::PEN_MULTICOLOR1, 1, 0), uint8_t { 5U });

        const QImage rendered = DocumentImageRenderer::renderMap(loaded, 0);
        QCOMPARE(rendered.size(), QSize(32, 16));
        // Room 0 (x=0..15) renders MC1=Red (2); Room 1 (x=16..31) renders MC1=Green (5).
        QCOMPARE(rendered.pixel(4, 4), Palette::getColor(2).rgba());
        QCOMPARE(rendered.pixel(20, 4), Palette::getColor(5).rgba());

        // Malformed RCOL chunk (truncated payload) must fail cleanly.
        QFile raw(file_path);
        QVERIFY(raw.open(QIODevice::ReadOnly));
        QByteArray bytes = raw.readAll();
        raw.close();
        const qsizetype rcol_pos = bytes.indexOf("RCOL");
        QVERIFY(rcol_pos > 48);
        bytes.truncate(rcol_pos + 12);
        const QString bad_path = temp_dir.filePath(QStringLiteral("rcol_bad.vchar64proj"));
        QFile bad_file(bad_path);
        QVERIFY(bad_file.open(QIODevice::WriteOnly));
        bad_file.write(bytes);
        bad_file.close();
        State bad_loaded;
        QVERIFY(!StateImport::loadVChar64(bad_loaded, bad_path).isOk());
    }

    // 2. Bitmap Multicolor per-room $D021 background override round-trip + rendering.
    {
        State state;
        State::CharsetBuffer charset(256U * 8U, 0x00U); // Glyph 0 = pure BG (00)
        State::MapBuffer map_cells(8U, 0U);
        QVERIFY(state.assignImportedBuffers(
            charset,
            State::TileColorsBuffer(256U, 1U),
            QSize(4, 2),
            { map_cells },
            { State::ColorMapBuffer(8U, 1U) },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            { },
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            State::TileScreenColorsBuffer(256U, 0x26U),
            { State::ScreenColorMapBuffer(8U, 0x26U) }));
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
        state.setPenColorDirect(State::PEN_BACKGROUND, 15U);

        State::RoomGridConfig grid;
        grid.enabled = true;
        grid.roomSize = QSize(2, 2);
        state.setRoomGridDirect(grid);

        State::RoomColorOverride r1_ov;
        r1_ov.enabled = true;
        r1_ov.penColors = { 0U, 2U, 6U, 1U, 0U };
        state.setRoomColorOverrideDirect(0, 1, r1_ov);

        const QString file_path = temp_dir.filePath(QStringLiteral("rcol_bmp_mc.vchar64proj"));
        QVERIFY(StateExport::saveVChar64(state, file_path).isOk());

        State loaded;
        QVERIFY(StateImport::loadVChar64(loaded, file_path).isOk());
        const QImage rendered = DocumentImageRenderer::renderMap(loaded, 0);
        // Room 0 uses base BG=15 (Light Gray); Room 1 uses RCOL BG=0 (Black).
        QCOMPARE(rendered.pixel(4, 4), Palette::getColor(15).rgba());
        QCOMPARE(rendered.pixel(20, 4), Palette::getColor(0).rgba());
    }
}

void StateImportTest::testVChar64V6CharsetBanksRoundTripAndMultiBankRendering()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    State state;
    state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
    state.setPenColorDirect(State::PEN_BACKGROUND, 0U);
    state.setMapSize(QSize(4, 2));
    state.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 4 });

    State::RoomGridConfig grid;
    grid.enabled = true;
    grid.roomSize = QSize(2, 2);
    state.setRoomGridDirect(grid);

    // Bank 0: char 1 is solid 0xFF, tile 1 -> char 1, color = 1 (White), tag = 7, name = "Sky".
    {
        State::CharsetBuffer buf = state.charset();
        std::fill_n(buf.data() + 8U, 8U, uint8_t { 0xFFU });
        state.setCharsetBytes(buf.data(), buf.size());
    }
    state.setTileCharIndex(1, 0, 0, 1);
    state.setColorForPen(State::PEN_FOREGROUND, 1U, 1);
    state.setTileTag(1, 7U);
    state.setTileName(1, QStringLiteral("Sky"));
    state.setCharMaterial(1, 3U);

    // Add Bank 1 ("Cave", 10 tiles): char 1 is solid 0xFF, tile 1 -> char 1, color = 2 (Red), tag = 9, name = "Lava".
    const int bank1 = state.addCharsetBank(QStringLiteral("Cave"), -1, nullptr, 0, 1);
    QCOMPARE(bank1, 1);
    state.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 10 });
    {
        State::CharsetBuffer buf = state.charset();
        std::fill_n(buf.data() + 8U, 8U, uint8_t { 0xFFU });
        state.setCharsetBytes(buf.data(), buf.size());
    }
    state.setTileCharIndex(1, 0, 0, 1);
    state.setColorForPen(State::PEN_FOREGROUND, 2U, 1);
    state.setTileTag(1, 9U);
    state.setTileName(1, QStringLiteral("Lava"));
    state.setCharMaterial(1, 5U);

    // Add Bank 2 ("Wide", 300 tiles) on Map 1 to exercise 16-bit map_cell_width promotion.
    state.mapAdd();
    const int bank2 = state.addCharsetBank(QStringLiteral("Wide"), -1, nullptr, 1, -1);
    QCOMPARE(bank2, 2);
    state.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 300 });
    state.mapPaint(QPoint(0, 0), 280, false);

    // Map 0: place tile 1 in Room 0 (x=0,y=0 -> Bank 0 White) and Room 1 (x=2,y=0 -> Bank 1 Red).
    state.setMapIndex(0);
    state.mapPaint(QPoint(0, 0), 1, false);
    state.mapPaint(QPoint(2, 0), 1, false);

    // Attach bank-scoped terrain & animation on Bank 1.
    vchar64::TerrainSet terrain;
    terrain.name = QStringLiteral("CaveTerrain");
    terrain.bankIndex = 1;
    terrain.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Wall"), QColor(Qt::red) });
    state.setTerrainSetsDirect({ terrain });

    vchar64::AnimationSet anims;
    anims.tileAnimations.push_back(
        vchar64::TileAnimation { QStringLiteral("LavaPulse"), 1U, { { 1U, 6U }, { 2U, 6U } }, true, 1 });
    anims.charCycles.push_back(
        vchar64::CharCycleAnimation { QStringLiteral("Flow"), 1U, vchar64::CycleDirection::kDown, 4U, false, 1 });
    state.setAnimationSetDirect(anims);

    // Save while Bank 1 is active to verify Bank 0 is still written to the primary body!
    state.setActiveBankIndex(1);
    QCOMPARE(state.activeBankIndex(), 1);
    const QString path = temp_dir.filePath(QStringLiteral("multi_bank_v6.vchar64proj"));
    QVERIFY(StateExport::saveVChar64(state, path).isOk());

    State loaded;
    QVERIFY(StateImport::loadVChar64(loaded, path).isOk());
    QCOMPARE(loaded.bankCount(), 3);
    QCOMPARE(loaded.activeBankIndex(), 0);
    QCOMPARE(loaded.bankName(1), QStringLiteral("Cave"));
    QCOMPARE(loaded.bankName(2), QStringLiteral("Wide"));
    QCOMPARE(loaded.maxTilesForBank(0), 4);
    QCOMPARE(loaded.maxTilesForBank(1), 10);
    QCOMPARE(loaded.maxTilesForBank(2), 300);
    QCOMPARE(loaded.roomBankOverride(1, 0), 1);
    QCOMPARE(loaded.mapBankIndex(1), 2);
    QCOMPARE(loaded.getTileTagInBank(0, 1), uint8_t { 7U });
    QCOMPARE(loaded.getTileNameInBank(0, 1), QStringLiteral("Sky"));
    QCOMPARE(loaded.getCharMaterialInBank(0, 1), uint8_t { 3U });
    QCOMPARE(loaded.getTileTagInBank(1, 1), uint8_t { 9U });
    QCOMPARE(loaded.getTileNameInBank(1, 1), QStringLiteral("Lava"));
    QCOMPARE(loaded.getCharMaterialInBank(1, 1), uint8_t { 5U });
    QCOMPARE(loaded.getTileIndexFromMap(1, QPoint(0, 0)), 280);
    QCOMPARE(loaded.terrainSets().size(), size_t { 1U });
    QCOMPARE(loaded.terrainSets()[0].bankIndex, 1);
    QCOMPARE(loaded.animationSet().tileAnimations.size(), size_t { 1U });
    QCOMPARE(loaded.animationSet().tileAnimations[0].bankIndex, 1);
    QCOMPARE(loaded.animationSet().charCycles.size(), size_t { 1U });
    QCOMPARE(loaded.animationSet().charCycles[0].bankIndex, 1);

    // Render Map 0: Room 0 (x=4,y=4) must render White (Bank 0) and Room 1 (x=20,y=4) Red (Bank 1)!
    const QImage rendered = DocumentImageRenderer::renderMap(loaded, 0);
    QCOMPARE(rendered.pixel(4, 4), Palette::getColor(1).rgba());
    QCOMPARE(rendered.pixel(20, 4), Palette::getColor(2).rgba());
}

void StateImportTest::testWave1MultiBankTerrainAndFontKerningRoundTrip()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    State state;
    state.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    state.setMapSize(QSize(4, 2));
    // Bank 0 has only 4 tiles.
    state.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 4 });

    State::RoomGridConfig grid;
    grid.enabled = true;
    grid.roomSize = QSize(2, 2);
    state.setRoomGridDirect(grid);

    // Bank 1 (assigned to Room 1) has 32 tiles (> Bank 0's 4 tiles).
    const int bank1 = state.addCharsetBank(QStringLiteral("LargeBank"), -1, nullptr, 0, 1);
    QCOMPARE(bank1, 1);
    state.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 32 });
    QCOMPARE(state.maxTilesForBank(0), 4);
    QCOMPARE(state.maxTilesForBank(1), 32);

    // Attach a TerrainSet on Bank 1 referencing tile 25 (>= Bank 0's 4 tiles).
    vchar64::TerrainSet terrain;
    terrain.name = QStringLiteral("LargeBankTerrain");
    terrain.bankIndex = 1;
    terrain.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Bridge"), QColor(Qt::yellow) });
    terrain.tileMasks[25U] = vchar64::TerrainTileMask { 1U, { 1U, 1U, 1U, 1U } };
    state.setTerrainSetsDirect({ terrain });

    // Enable Font Kerning across all 32 tiles (glyph 25 & pair (20, 25)).
    vchar64::FontKerningTable kerning;
    kerning.enabled = true;
    kerning.defaultTrackingPx = 1U;
    kerning.glyphs.assign(32U, vchar64::GlyphSpacingMetric { 0, 8U, U' ' });
    kerning.glyphs[25U] = vchar64::GlyphSpacingMetric { 1, 6U, U'P' };
    kerning.setPairDelta(20U, 25U, -2);
    state.setFontKerningDirect(kerning);

    // Save while the larger Bank 1 is active!
    state.setActiveBankIndex(1);
    QCOMPARE(state.activeBankIndex(), 1);
    const QString path = temp_dir.filePath(QStringLiteral("multi_bank_kern_terrain.vchar64proj"));
    const vchar64::Result<qint64> save_res = StateExport::saveVChar64(state, path);
    QVERIFY2(save_res.isOk(), qPrintable(save_res.errorMessage()));

    // Reload into a fresh State: must succeed and preserve both Bank 1 TerrainSet
    // tile 25 and all 32 Font Kerning glyphs & pairs.
    State loaded;
    const vchar64::Result<vchar64::ImportReport> load_res = StateImport::loadVChar64(loaded, path);
    QVERIFY2(load_res.isOk(), qPrintable(load_res.errorMessage()));

    QCOMPARE(loaded.bankCount(), 2);
    QCOMPARE(loaded.maxTilesForBank(0), 4);
    QCOMPARE(loaded.maxTilesForBank(1), 32);

    QCOMPARE(loaded.terrainSets().size(), size_t { 1U });
    QCOMPARE(loaded.terrainSets()[0].bankIndex, 1);
    QVERIFY(loaded.terrainSets()[0].tileMasks.count(25U) == 1U);

    QVERIFY(loaded.fontKerning().enabled);
    QCOMPARE(loaded.fontKerning().glyphs.size(), size_t { 32U });
    QCOMPARE(loaded.fontKerning().glyphs[25U].leftMargin, int16_t { 1 });
    QCOMPARE(loaded.fontKerning().glyphs[25U].advanceWidth, uint16_t { 6U });
    QCOMPARE(loaded.fontKerning().glyphs[25U].codePoint, U'P');
    QCOMPARE(loaded.fontKerning().pairDelta(20U, 25U), -2);
}

void StateImportTest::testWave3V6BankChunksAdversarialRejection()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    State source;
    source.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
    source.setMapSize(QSize(4, 4));
    State::RoomGridConfig grid;
    grid.enabled = true;
    grid.roomSize = QSize(2, 2);
    source.setRoomGridDirect(grid);
    source.mapAdd();
    const int bank1 = source.addCharsetBank(QStringLiteral("Bank1"), -1, nullptr, 1, -1);
    QCOMPARE(bank1, 1);
    source.setRoomBankOverride(0, 1, 1);

    const QString path = temp_dir.filePath(QStringLiteral("valid_banks.vchar64proj"));
    QVERIFY(StateExport::saveVChar64(source, path).isOk());

    QFile saved_file(path);
    QVERIFY(saved_file.open(QIODevice::ReadOnly));
    const QByteArray valid_bytes = saved_file.readAll();

    const auto replace_chunk = [&](const char tag[4], const QByteArray& new_payload) -> QByteArray {
        QByteArray out = valid_bytes;
        const qsizetype pos = out.indexOf(QByteArray(tag, 4));
        if (pos < 0) {
            return { };
        }
        const quint32 orig_len = qFromLittleEndian<quint32>(
            reinterpret_cast<const uchar*>(out.constData() + pos + 4));
        QByteArray header(8, '\0');
        std::memcpy(header.data(), tag, 4);
        qToLittleEndian<quint32>(
            static_cast<quint32>(new_payload.size()),
            reinterpret_cast<uchar*>(header.data() + 4));
        out.replace(pos, 8 + static_cast<qsizetype>(orig_len), header + new_payload);
        return out;
    };

    const auto load_expect_error = [](QByteArray data) {
        QVERIFY(!data.isEmpty());
        QBuffer buffer(&data);
        State target;
        const vchar64::Result<vchar64::ImportReport> res = StateImport::loadVChar64(target, buffer);
        QVERIFY(!res.isOk());
    };

    // 1. BNKS v2 adversarial cases: truncated header, retired v1, bad version (0 & 3),
    //    truncated v2 header, bank_count == 0, bank_count > kMaxCharsetBanks,
    //    truncated bank payload, illegal flags, and trailing garbage byte.
    load_expect_error(replace_chunk("BNKS", QByteArray(1, '\x02')));
    load_expect_error(replace_chunk("BNKS", QByteArray::fromRawData("\x00\x01\x00\x00", 4)));
    load_expect_error(replace_chunk("BNKS", QByteArray::fromRawData("\x01\x01\x00\x00", 4)));
    load_expect_error(replace_chunk("BNKS", QByteArray::fromRawData("\x03\x01\x00\x00", 4)));
    load_expect_error(replace_chunk("BNKS", QByteArray::fromRawData("\x02\x01", 2)));
    load_expect_error(replace_chunk("BNKS", QByteArray::fromRawData("\x02\x00", 2)));
    {
        QByteArray overflow(2, '\x02');
        overflow[1] = static_cast<char>(State::kMaxCharsetBanks + 1);
        load_expect_error(replace_chunk("BNKS", overflow));
    }
    {
        const qsizetype pos = valid_bytes.indexOf("BNKS");
        QVERIFY(pos > 0);
        const quint32 orig_len = qFromLittleEndian<quint32>(
            reinterpret_cast<const uchar*>(valid_bytes.constData() + pos + 4));
        QByteArray bnks_payload = valid_bytes.mid(pos + 8, static_cast<qsizetype>(orig_len));
        // Truncate payload by 1 byte -> fail.
        load_expect_error(replace_chunk("BNKS", bnks_payload.left(bnks_payload.size() - 1)));
        // Corrupt bank 1 flags byte (last byte of BNKS when no optional tables present) with illegal bit 0x80 -> fail.
        QByteArray bad_flags = bnks_payload;
        bad_flags[bad_flags.size() - 1] = static_cast<char>(0x80U);
        load_expect_error(replace_chunk("BNKS", bad_flags));
        // Append trailing garbage byte -> fail.
        QByteArray with_trailing = bnks_payload;
        with_trailing.append('\xEE');
        load_expect_error(replace_chunk("BNKS", with_trailing));
    }

    // 2. MBNK adversarial cases: truncated header, bad version, truncated entry count,
    //    count > kMaxMaps, and trailing byte.
    load_expect_error(replace_chunk("MBNK", QByteArray(2, '\x01')));
    load_expect_error(replace_chunk("MBNK", QByteArray::fromRawData("\x02\x02\x00\x00\x01", 5)));
    load_expect_error(replace_chunk("MBNK", QByteArray::fromRawData("\x01\x03\x00\x00\x01", 5)));
    {
        QByteArray mbnk_overflow(3 + State::kMaxMaps + 1, '\x00');
        mbnk_overflow[0] = '\x01';
        qToLittleEndian<quint16>(
            static_cast<quint16>(State::kMaxMaps + 1),
            reinterpret_cast<uchar*>(mbnk_overflow.data() + 1));
        load_expect_error(replace_chunk("MBNK", mbnk_overflow));
    }
    load_expect_error(replace_chunk("MBNK", QByteArray::fromRawData("\x01\x02\x00\x00\x01\xEE", 6)));

    // 3. RBNK adversarial cases: truncated header, bad version, truncated record,
    //    out-of-range map_index, and trailing garbage byte.
    load_expect_error(replace_chunk("RBNK", QByteArray(3, '\x01')));
    load_expect_error(replace_chunk("RBNK", QByteArray::fromRawData("\x02\x00\x00\x00\x00", 5)));
    load_expect_error(replace_chunk("RBNK", QByteArray::fromRawData("\x01\x01\x00\x00\x00\x00\x00", 7)));
    {
        // map_index = 99 (>= 2 maps) must fail.
        QByteArray bad_map_idx(10, '\x00');
        bad_map_idx[0] = '\x01';
        qToLittleEndian<quint32>(1U, reinterpret_cast<uchar*>(bad_map_idx.data() + 1));
        qToLittleEndian<quint16>(99U, reinterpret_cast<uchar*>(bad_map_idx.data() + 5));
        qToLittleEndian<quint16>(0U, reinterpret_cast<uchar*>(bad_map_idx.data() + 7));
        bad_map_idx[9] = '\x01';
        load_expect_error(replace_chunk("RBNK", bad_map_idx));
    }
    {
        // Valid 1-record RBNK + 1 trailing byte must fail.
        QByteArray trailing_rbnk(11, '\x00');
        trailing_rbnk[0] = '\x01';
        qToLittleEndian<quint32>(1U, reinterpret_cast<uchar*>(trailing_rbnk.data() + 1));
        qToLittleEndian<quint16>(0U, reinterpret_cast<uchar*>(trailing_rbnk.data() + 5));
        qToLittleEndian<quint16>(1U, reinterpret_cast<uchar*>(trailing_rbnk.data() + 7));
        trailing_rbnk[9] = '\x01';
        trailing_rbnk[10] = '\xEE';
        load_expect_error(replace_chunk("RBNK", trailing_rbnk));
    }
}

void StateImportTest::testPonytailAuditV6AnimClampingAndLargeBnksBudget()
{
    // 1. #4: kMaxBanksMetadataChunkBytes accommodates large legal multi-bank 32x32 Arbitrary projects (> 16 MiB).
    QVERIFY(StateImport::kMaxBanksMetadataChunkBytes >= 64U * 1024U * 1024U);
    {
        State big_banks;
        big_banks.setCharacterModeDirect(State::CHARACTER_MODE_HIRES);
        QVERIFY(big_banks.setTilePropertiesDirect(
            State::TileProperties { QSize(32, 32), 1, State::TILE_LAYOUT_ARBITRARY, State::kMaxArbitraryTiles }));
        for (int bank_index = 1; bank_index < 18; ++bank_index) {
            QCOMPARE(big_banks.addCharsetBank(QStringLiteral("Bank%1").arg(bank_index), 0), bank_index);
        }
        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString path = temp_dir.filePath(QStringLiteral("large_banks.vchar64proj"));
        const vchar64::Result<void> saved = big_banks.saveProject(path);
        QVERIFY2(saved.isOk(), qPrintable(saved.isOk() ? QString() : saved.error().detail));

        State reloaded;
        const vchar64::Result<vchar64::ImportReport> loaded = reloaded.openFile(path);
        QVERIFY2(loaded.isOk(), qPrintable(loaded.isOk() ? QString() : loaded.error().detail));
        QCOMPARE(reloaded.bankCount(), 18);
        QCOMPARE(reloaded.maxTilesForBank(17), State::kMaxArbitraryTiles);
    }

    // 1b. Full kMaxCharsetBanks (128 banks) round-trip save/load + cap enforcement.
    {
        QCOMPARE(State::kMaxCharsetBanks, 128);
        State max_bank_state;
        max_bank_state.setCharacterModeDirect(State::CHARACTER_MODE_MULTICOLOR);
        max_bank_state.setMapSize(QSize(4, 4));
        for (int bank_index = 1; bank_index < State::kMaxCharsetBanks; ++bank_index) {
            QCOMPARE(max_bank_state.addCharsetBank(QStringLiteral("Bank %1").arg(bank_index)), bank_index);
        }
        QCOMPARE(max_bank_state.bankCount(), State::kMaxCharsetBanks);
        QCOMPARE(max_bank_state.addCharsetBank(QStringLiteral("OverflowBank")), -1);
        max_bank_state.setActiveBankIndex(State::kMaxCharsetBanks - 1);
        State::CharsetBuffer last_bank_charset(static_cast<size_t>(State::CHAR_BUFFER_SIZE), 0U);
        last_bank_charset[0] = uint8_t { 0xA5U };
        max_bank_state.setCharsetBytes(last_bank_charset.data(), last_bank_charset.size());
        max_bank_state.setMapBankIndex(0, State::kMaxCharsetBanks - 1);

        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString path = temp_dir.filePath(QStringLiteral("max_128_banks.vchar64proj"));
        const vchar64::Result<void> saved = max_bank_state.saveProject(path);
        QVERIFY2(saved.isOk(), qPrintable(saved.isOk() ? QString() : saved.error().detail));

        State reloaded;
        const vchar64::Result<vchar64::ImportReport> loaded = reloaded.openFile(path);
        QVERIFY2(loaded.isOk(), qPrintable(loaded.isOk() ? QString() : loaded.error().detail));
        QCOMPARE(reloaded.bankCount(), State::kMaxCharsetBanks);
        QCOMPARE(reloaded.bankName(State::kMaxCharsetBanks - 1), QStringLiteral("Bank 127"));
        QCOMPARE(reloaded.mapBankIndex(0), State::kMaxCharsetBanks - 1);
        QCOMPARE(reloaded.getCharsetBufferForBank(State::kMaxCharsetBanks - 1)[0], uint8_t { 0xA5U });
    }

    // 2. #6: Crafted v6 ANIM chunk with out-of-range bankIndex and frame.tileIndex is clamped on load.
    {
        State baseline;
        QVERIFY(baseline.setTilePropertiesDirect(State::TileProperties { QSize(4, 4), 1, State::TILE_LAYOUT_FORMULA, 0 }));
        QCOMPARE(baseline.maxTiles(), 16);

        QTemporaryDir temp_dir;
        QVERIFY(temp_dir.isValid());
        const QString base_path = temp_dir.filePath(QStringLiteral("anim_clamp.vchar64proj"));
        QVERIFY(baseline.saveProject(base_path).isOk());

        QFile file(base_path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QByteArray raw = file.readAll();
        file.close();

        vchar64::AnimationSet crafted;
        vchar64::TileAnimation bad_bank;
        bad_bank.bankIndex = 5;
        bad_bank.sourceTile = 0U;
        bad_bank.frames.push_back(vchar64::TileAnimationFrame { 1U, 4U });
        crafted.tileAnimations.push_back(bad_bank);

        vchar64::TileAnimation bad_tile;
        bad_tile.bankIndex = 0;
        bad_tile.sourceTile = 0U;
        bad_tile.frames.push_back(vchar64::TileAnimationFrame { 999U, 8U });
        crafted.tileAnimations.push_back(bad_tile);

        const QByteArray anim_payload = vchar64::SerializeAnimationChunk(crafted);
        raw.append("ANIM", 4);
        std::array<char, 4> length_bytes { };
        qToLittleEndian<quint32>(static_cast<quint32>(anim_payload.size()), length_bytes.data());
        raw.append(length_bytes.data(), 4);
        raw.append(anim_payload);

        QBuffer buffer(&raw);
        State loaded_state;
        const vchar64::Result<vchar64::ImportReport> result = StateImport::loadVChar64(loaded_state, buffer);
        QVERIFY2(result.isOk(), qPrintable(result.isOk() ? QString() : result.error().detail));
        QVERIFY(loaded_state.animationSet().tileAnimations.empty());
    }
}

void StateImportTest::testPerBankV6BnksV2AndMscrRoundTripBothOrderings()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    const auto find_chunk_payload = [](const QByteArray& raw, const char tag[4]) -> std::pair<bool, QByteArray> {
        const qsizetype pos = raw.indexOf(QByteArray::fromRawData(tag, 4));
        if (pos < 48 || pos + 8 > raw.size()) {
            return { false, QByteArray() };
        }
        const quint32 len = qFromLittleEndian<quint32>(reinterpret_cast<const uchar*>(raw.constData() + pos + 4));
        if (pos + 8 + static_cast<qsizetype>(len) > raw.size()) {
            return { false, QByteArray() };
        }
        return { true, raw.mid(pos + 8, static_cast<qsizetype>(len)) };
    };

    // Ordering A: Bank 0 Bitmap MC 1x1 (600 chars, PER_CHAR) + Bank 1 Text MC 2x2 Arbitrary
    // (120 metatiles, PER_CHAR_DEF) + Bank 2 Text Hi-Res 1x1 Formulaic (GLOBAL) + Bank 3 compatible
    // with Bank 1 (Text MC 2x2 Formulaic, PER_CHAR_DEF) used via RBNK.
    {
        State state;
        state.setCharacterMode(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        state.setForegroundColorMode(State::FOREGROUND_COLOR_PER_CHAR);
        state.setMapSize(QSize(40, 25));
        {
            State::CharsetBuffer bitmap_chars = State::makeDefaultCharsetBuffer(600);
            for (int c = 0; c < 600; ++c) {
                bitmap_chars[static_cast<size_t>(c) * 8U] = static_cast<uint8_t>((c * 13 + 7) & 0xFF);
            }
            State::TileColorsBuffer bitmap_tile_colors = State::makeDefaultTileColorsBuffer(State::kMaxBitmapTiles);
            State::TileScreenColorsBuffer bitmap_tile_screen = State::makeDefaultTileScreenColorsBuffer(State::kMaxBitmapTiles);
            bitmap_tile_screen[17U] = 0x5AU;
            std::vector<State::MapBuffer> maps { State::MapBuffer(40U * 25U, 0U) };
            maps[0][0U] = 550U;
            maps[0][999U] = 17U;
            std::vector<State::ColorMapBuffer> color_maps { State::ColorMapBuffer(40U * 25U, 3U) };
            std::vector<State::ScreenColorMapBuffer> screen_maps { State::ScreenColorMapBuffer(40U * 25U, 0x24U) };
            screen_maps[0][0U] = 0xE7U;
            screen_maps[0][999U] = 0x91U;
            QVERIFY(state.assignImportedBuffers(
                bitmap_chars,
                bitmap_tile_colors,
                QSize(40, 25),
                std::move(maps),
                std::move(color_maps),
                State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
                { },
                State::CHARACTER_MODE_BITMAP_MULTICOLOR,
                std::move(bitmap_tile_screen),
                std::move(screen_maps)));
        }
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
        state.renameCharsetBank(0, QStringLiteral("Title Screen"));
        state.setCharColorDirect(500, 0x0BU);
        state.setCharScreenColorDirect(500, 0x6CU);
        state.setCharMaterial(500, 5U);
        state.setTileTag(550, 0x33U);
        state.setTileName(550, QStringLiteral("LogoTile"));

        const int bank1 = state.addCharsetBank(
            QStringLiteral("Gameplay"),
            -1,
            nullptr,
            -1,
            -1,
            State::CHARACTER_MODE_MULTICOLOR,
            State::FOREGROUND_COLOR_PER_CHAR_DEF,
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 120 });
        QCOMPARE(bank1, 1);
        state.setActiveBankIndex(1);
        {
            State::CharsetBuffer text_chars = State::makeDefaultCharsetBuffer(256);
            text_chars[42U * 8U] = 0xA5U;
            state.setCharsetBytes(text_chars.data(), text_chars.size());
        }
        state.setTileCharIndex(119, 0, 0, 42);
        state.setTileCharIndex(119, 1, 1, 43);
        state.setCharColorDirect(42, 0x0DU);
        state.setCharMaterial(42, 3U);
        state.setTileTag(119, 0x77U);
        state.setTileName(119, QStringLiteral("BrickWall"));

        const int bank2 = state.addCharsetBank(
            QStringLiteral("HUD"),
            -1,
            nullptr,
            -1,
            -1,
            State::CHARACTER_MODE_HIRES,
            State::FOREGROUND_COLOR_GLOBAL,
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
        QCOMPARE(bank2, 2);

        const int bank3 = state.addCharsetBank(
            QStringLiteral("GameplayAlt"),
            -1,
            nullptr,
            -1,
            -1,
            State::CHARACTER_MODE_MULTICOLOR,
            State::FOREGROUND_COLOR_PER_CHAR_DEF,
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_FORMULA, 0 });
        QCOMPARE(bank3, 3);

        state.mapAdd();
        state.setMapIndex(1);
        state.setActiveMapSize(QSize(16, 10));
        state.setMapBankIndex(1, 1);
        state.setTileIndex(119);
        state.mapPaint(QPoint(1, 1), 119, false);

        state.mapAdd();
        state.setMapIndex(2);
        state.setActiveMapSize(QSize(40, 25));
        state.setMapBankIndex(2, 2);

        State::RoomGridConfig grid;
        grid.enabled = true;
        grid.roomSize = QSize(8, 5);
        state.setRoomGridDirect(grid);
        state.setRoomBankOverride(1, 1, 3);
        QCOMPARE(state.effectiveBankForRoom(1, 1), 3);

        // Critical Landmine #23 check: save while Bank 1 (Text 2x2!) is active!
        state.setActiveBankIndex(1);
        QCOMPARE(state.activeBankIndex(), 1);
        QCOMPARE(state.characterMode(), State::CHARACTER_MODE_MULTICOLOR);

        const QString path_a = temp_dir.filePath(QStringLiteral("ordering_a.vchar64proj"));
        const vchar64::Result<qint64> save_res = StateExport::saveVChar64(state, path_a);
        QVERIFY2(save_res.isOk(), qPrintable(save_res.isOk() ? QString() : save_res.error().detail));

        QFile saved_file(path_a);
        QVERIFY(saved_file.open(QIODevice::ReadOnly));
        const QByteArray raw_a = saved_file.readAll();
        saved_file.close();
        QCOMPARE(static_cast<qint64>(raw_a.size()), save_res.value());

        // Inspect primary header & ext_header: must anchor strictly to Bank 0 (Bitmap MC 1x1).
        StateImport::VChar64Header hdr { };
        StateImport::VChar64V5ExtHeader ext { };
        std::memcpy(&hdr, raw_a.constData(), sizeof(hdr));
        std::memcpy(&ext, raw_a.constData() + sizeof(hdr), sizeof(ext));
        QCOMPARE(hdr.version, uint8_t { 6U });
        QCOMPARE(hdr.vic_res, static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR));
        QCOMPARE(hdr.color_mode, static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR));
        QCOMPARE(hdr.tile_width, uint8_t { 1U });
        QCOMPARE(hdr.tile_height, uint8_t { 1U });
        QCOMPARE(qFromLittleEndian<quint16>(hdr.num_chars), quint16 { 600U });
        QCOMPARE(ext.reserved[1], uint8_t { 1U });
        QVERIFY((ext.reserved[4] & StateImport::kV6FlagPerMapScreenColors) != 0U);

        const auto [has_bnks, bnks_payload] = find_chunk_payload(raw_a, "BNKS");
        QVERIFY(has_bnks);
        QCOMPARE(static_cast<uint8_t>(bnks_payload[0]), uint8_t { 2U });
        QCOMPARE(static_cast<uint8_t>(bnks_payload[1]), uint8_t { 4U });

        const auto [has_mscr, mscr_payload] = find_chunk_payload(raw_a, "MSCR");
        QVERIFY(has_mscr);
        QCOMPARE(static_cast<uint8_t>(mscr_payload[0]), uint8_t { 1U });
        QCOMPARE(qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(mscr_payload.constData() + 1)), quint16 { 1U });
        QCOMPARE(qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(mscr_payload.constData() + 3)), quint16 { 0U });

        State reloaded;
        const vchar64::Result<vchar64::ImportReport> load_res = StateImport::loadVChar64(reloaded, path_a);
        QVERIFY2(load_res.isOk(), qPrintable(load_res.isOk() ? QString() : load_res.error().detail));
        QVERIFY(load_res.value().warnings.isEmpty());
        QCOMPARE(reloaded.bankCount(), 4);
        QCOMPARE(reloaded.bankName(0), QStringLiteral("Title Screen"));
        QCOMPARE(reloaded.bankName(1), QStringLiteral("Gameplay"));
        QCOMPARE(reloaded.bankName(2), QStringLiteral("HUD"));
        QCOMPARE(reloaded.bankName(3), QStringLiteral("GameplayAlt"));

        QCOMPARE(reloaded.characterModeForBank(0), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(reloaded.foregroundColorModeForBank(0), State::FOREGROUND_COLOR_PER_CHAR);
        QCOMPARE(reloaded.activeCharCountForBank(0), 600);
        QCOMPARE(reloaded.tilePropertiesForBank(0).size, QSize(1, 1));
        QCOMPARE(reloaded.getScreenColorForTileInBank(0, 17), uint8_t { 0x5AU });
        QCOMPARE(reloaded.getColorForCharInBank(0, 500), uint8_t { 0x0BU });
        QCOMPARE(reloaded.getScreenColorForCharInBank(0, 500), uint8_t { 0x6CU });
        QCOMPARE(reloaded.getCharMaterialInBank(0, 500), uint8_t { 5U });
        QCOMPARE(reloaded.getTileTagInBank(0, 550), uint8_t { 0x33U });
        QCOMPARE(reloaded.getTileNameInBank(0, 550), QStringLiteral("LogoTile"));

        QCOMPARE(reloaded.characterModeForBank(1), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(reloaded.foregroundColorModeForBank(1), State::FOREGROUND_COLOR_PER_CHAR_DEF);
        QCOMPARE(reloaded.activeCharCountForBank(1), 256);
        QCOMPARE(reloaded.tilePropertiesForBank(1).size, QSize(2, 2));
        QCOMPARE(reloaded.tilePropertiesForBank(1).layoutMode, State::TILE_LAYOUT_ARBITRARY);
        QCOMPARE(reloaded.maxTilesForBank(1), 120);
        QCOMPARE(reloaded.getCharsetBufferForBank(1)[42U * 8U], uint8_t { 0xA5U });
        QCOMPARE(reloaded.getTileCharIndexForBank(1, 119, 0, 0), 42);
        QCOMPARE(reloaded.getTileCharIndexForBank(1, 119, 1, 1), 43);
        QCOMPARE(reloaded.getColorForCharInBank(1, 42), uint8_t { 0x0DU });
        QCOMPARE(reloaded.getCharMaterialInBank(1, 42), uint8_t { 3U });
        QCOMPARE(reloaded.getTileTagInBank(1, 119), uint8_t { 0x77U });
        QCOMPARE(reloaded.getTileNameInBank(1, 119), QStringLiteral("BrickWall"));

        QCOMPARE(reloaded.characterModeForBank(2), State::CHARACTER_MODE_HIRES);
        QCOMPARE(reloaded.foregroundColorModeForBank(2), State::FOREGROUND_COLOR_GLOBAL);
        QCOMPARE(reloaded.characterModeForBank(3), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(reloaded.tilePropertiesForBank(3).layoutMode, State::TILE_LAYOUT_FORMULA);

        QCOMPARE(reloaded.mapBankIndex(0), 0);
        QCOMPARE(reloaded.mapBankIndex(1), 1);
        QCOMPARE(reloaded.mapBankIndex(2), 2);
        QCOMPARE(reloaded.effectiveBankForRoom(1, 1), 3);
        QCOMPARE(reloaded.mapAt(0)[0U], uint16_t { 550U });
        QCOMPARE(reloaded.mapAt(1)[1U * 16U + 1U], uint16_t { 119U });

        QVERIFY(reloaded.screenColorMapAt(0) != nullptr);
        QCOMPARE(reloaded.screenColorMapAt(0)->size(), size_t { 40U * 25U });
        QCOMPARE((*reloaded.screenColorMapAt(0))[0U], uint8_t { 0xE7U });
        QCOMPARE((*reloaded.screenColorMapAt(0))[999U], uint8_t { 0x91U });
        QCOMPARE(reloaded.screenColorMapAt(1), nullptr);
        QCOMPARE(reloaded.screenColorMapAt(2), nullptr);
    }

    // Ordering B: Bank 0 Text MC 4x4 Arbitrary + Bank 1 Bitmap MC 1x1 (500 chars) +
    // Bank 2 Bitmap Hi-Res 1x1 (300 chars). Save while Bank 1 (Bitmap) is active!
    {
        State state;
        state.setCharacterMode(State::CHARACTER_MODE_MULTICOLOR);
        state.setForegroundColorMode(State::FOREGROUND_COLOR_PER_TILE);
        state.setTileProperties(State::TileProperties { QSize(4, 4), 1, State::TILE_LAYOUT_ARBITRARY, 20 });
        state.setMapSize(QSize(10, 6));

        State::CharsetBuffer bank1_chars = State::makeDefaultCharsetBuffer(500);
        bank1_chars[499U * 8U] = 0x5CU;
        const int bank1 = state.addCharsetBank(
            QStringLiteral("TitleMC"),
            -1,
            &bank1_chars,
            -1,
            -1,
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            State::FOREGROUND_COLOR_PER_CHAR,
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
        QCOMPARE(bank1, 1);
        state.setActiveBankIndex(1);
        state.setCharColorDirect(499, 0x0EU);
        state.setCharScreenColorDirect(499, 0x72U);

        State::CharsetBuffer bank2_chars = State::makeDefaultCharsetBuffer(300);
        bank2_chars[299U * 8U] = 0x3DU;
        const int bank2 = state.addCharsetBank(
            QStringLiteral("EndingHR"),
            -1,
            &bank2_chars,
            -1,
            -1,
            State::CHARACTER_MODE_BITMAP_HIRES,
            State::FOREGROUND_COLOR_PER_CHAR,
            State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 4 });
        QCOMPARE(bank2, 2);
        state.setActiveBankIndex(2);
        state.setTileCharIndex(3, 0, 0, 299);
        state.setTileCharIndex(3, 1, 1, 260);

        state.mapAdd();
        state.setMapBankIndex(1, 1);
        state.setMapIndex(1);
        state.screenColorMapPaint(QPoint(3, 2), 0xABU);

        state.mapAdd();
        state.setMapBankIndex(2, 2);
        state.setMapIndex(2);
        state.screenColorMapPaint(QPoint(4, 1), 0xCDU);

        // Save while Bank 1 (Bitmap 1x1) is active; header must still describe Bank 0 (Text 4x4)!
        state.setActiveBankIndex(1);
        const QString path_b = temp_dir.filePath(QStringLiteral("ordering_b.vchar64proj"));
        QVERIFY(StateExport::saveVChar64(state, path_b).isOk());

        QFile saved_file(path_b);
        QVERIFY(saved_file.open(QIODevice::ReadOnly));
        const QByteArray raw_b = saved_file.readAll();
        saved_file.close();
        StateImport::VChar64Header hdr { };
        StateImport::VChar64V5ExtHeader ext { };
        std::memcpy(&hdr, raw_b.constData(), sizeof(hdr));
        std::memcpy(&ext, raw_b.constData() + sizeof(hdr), sizeof(ext));
        QCOMPARE(hdr.vic_res, static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
        QCOMPARE(hdr.tile_width, uint8_t { 4U });
        QCOMPARE(hdr.tile_height, uint8_t { 4U });
        QCOMPARE(ext.reserved[1], uint8_t { 0U });
        QVERIFY((ext.reserved[4] & StateImport::kV6FlagPerMapScreenColors) != 0U);

        const auto [has_mscr, mscr_payload] = find_chunk_payload(raw_b, "MSCR");
        QVERIFY(has_mscr);
        QCOMPARE(qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(mscr_payload.constData() + 1)), quint16 { 2U });

        State reloaded;
        const vchar64::Result<vchar64::ImportReport> load_res = StateImport::loadVChar64(reloaded, path_b);
        QVERIFY2(load_res.isOk(), qPrintable(load_res.isOk() ? QString() : load_res.error().detail));
        QVERIFY(load_res.value().warnings.isEmpty());
        QCOMPARE(reloaded.bankCount(), 3);
        QCOMPARE(reloaded.characterModeForBank(0), State::CHARACTER_MODE_MULTICOLOR);
        QCOMPARE(reloaded.tilePropertiesForBank(0).size, QSize(4, 4));
        QCOMPARE(reloaded.characterModeForBank(1), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(reloaded.activeCharCountForBank(1), 500);
        QCOMPARE(reloaded.getCharsetBufferForBank(1)[499U * 8U], uint8_t { 0x5CU });
        QCOMPARE(reloaded.getColorForCharInBank(1, 499), uint8_t { 0x0EU });
        QCOMPARE(reloaded.getScreenColorForCharInBank(1, 499), uint8_t { 0x72U });
        QCOMPARE(reloaded.characterModeForBank(2), State::CHARACTER_MODE_BITMAP_HIRES);
        QCOMPARE(reloaded.activeCharCountForBank(2), 300);
        QCOMPARE(reloaded.tilePropertiesForBank(2).layoutMode, State::TILE_LAYOUT_ARBITRARY);
        QCOMPARE(reloaded.tilePropertiesForBank(2).size, QSize(2, 2));
        QCOMPARE(reloaded.maxTilesForBank(2), 4);
        QCOMPARE(reloaded.getCharsetBufferForBank(2)[299U * 8U], uint8_t { 0x3DU });
        QCOMPARE(reloaded.getTileCharIndexForBank(2, 3, 0, 0), 299);
        QCOMPARE(reloaded.getTileCharIndexForBank(2, 3, 1, 1), 260);

        QCOMPARE(reloaded.screenColorMapAt(0), nullptr);
        QVERIFY(reloaded.screenColorMapAt(1) != nullptr);
        QCOMPARE((*reloaded.screenColorMapAt(1))[2U * 10U + 3U], uint8_t { 0xABU });
        QVERIFY(reloaded.screenColorMapAt(2) != nullptr);
        QCOMPARE((*reloaded.screenColorMapAt(2))[1U * 10U + 4U], uint8_t { 0xCDU });
    }

    // Bitmap bank present, 0 maps referencing it: kV6FlagPerMapScreenColors set, MSCR omitted.
    {
        State state;
        state.setCharacterMode(State::CHARACTER_MODE_HIRES);
        state.addCharsetBank(
            QStringLiteral("UnusedBitmap"),
            -1,
            nullptr,
            -1,
            -1,
            State::CHARACTER_MODE_BITMAP_MULTICOLOR,
            State::FOREGROUND_COLOR_PER_CHAR,
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
        QCOMPARE(state.mapBankIndex(0), 0);
        QCOMPARE(state.screenColorMapAt(0), nullptr);

        const QString path_unused = temp_dir.filePath(QStringLiteral("unused_bitmap_bank.vchar64proj"));
        QVERIFY(StateExport::saveVChar64(state, path_unused).isOk());
        QFile f(path_unused);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray raw = f.readAll();
        f.close();
        StateImport::VChar64V5ExtHeader ext { };
        std::memcpy(&ext, raw.constData() + sizeof(StateImport::VChar64Header), sizeof(ext));
        QVERIFY((ext.reserved[4] & StateImport::kV6FlagPerMapScreenColors) != 0U);
        QVERIFY(!find_chunk_payload(raw, "MSCR").first);

        State reloaded;
        const vchar64::Result<vchar64::ImportReport> load_res = StateImport::loadVChar64(reloaded, path_unused);
        QVERIFY2(load_res.isOk(), qPrintable(load_res.isOk() ? QString() : load_res.error().detail));
        QVERIFY(load_res.value().warnings.isEmpty());
        QCOMPARE(reloaded.bankCount(), 2);
        QCOMPARE(reloaded.characterModeForBank(1), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(reloaded.screenColorMapAt(0), nullptr);
    }

    // Single-bank Bitmap v6 (including custom Bank 0 name): kV6FlagPerMapScreenColors == 0, no MSCR.
    {
        State state;
        state.setCharacterMode(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        state.renameCharsetBank(0, QStringLiteral("SoloBitmap"));
        const QString path_solo = temp_dir.filePath(QStringLiteral("solo_bitmap.vchar64proj"));
        QVERIFY(StateExport::saveVChar64(state, path_solo).isOk());
        QFile f(path_solo);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray raw = f.readAll();
        f.close();
        StateImport::VChar64V5ExtHeader ext { };
        std::memcpy(&ext, raw.constData() + sizeof(StateImport::VChar64Header), sizeof(ext));
        QCOMPARE(static_cast<uint8_t>(ext.reserved[4] & StateImport::kV6FlagPerMapScreenColors), uint8_t { 0U });
        QVERIFY(!find_chunk_payload(raw, "MSCR").first);

        State reloaded;
        const vchar64::Result<vchar64::ImportReport> load_res = StateImport::loadVChar64(reloaded, path_solo);
        QVERIFY2(load_res.isOk(), qPrintable(load_res.isOk() ? QString() : load_res.error().detail));
        QCOMPARE(reloaded.bankCount(), 1);
        QCOMPARE(reloaded.bankName(0), QStringLiteral("SoloBitmap"));
        QVERIFY(reloaded.screenColorMapAt(0) != nullptr);
    }
}

void StateImportTest::testPerBankV6PreBnksKernTrrnAnimBounds()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // Bank 0: 1x1 Text Hi-Res (64 tiles, 8px wide)
    // Bank 1: 1x1 Bitmap MC (1,500 chars/tiles)
    // Bank 2: 2x2 Text MC (16px wide, 120 Arbitrary tiles)
    State state;
    state.setCharacterMode(State::CHARACTER_MODE_HIRES);
    state.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 64 });
    state.setMapSize(QSize(8, 4));

    State::CharsetBuffer bank1_chars = State::makeDefaultCharsetBuffer(1500);
    bank1_chars[900U * 8U] = 0xAAU;
    const int bank1 = state.addCharsetBank(
        QStringLiteral("BigBitmap"),
        -1,
        &bank1_chars,
        -1,
        -1,
        State::CHARACTER_MODE_BITMAP_MULTICOLOR,
        State::FOREGROUND_COLOR_PER_CHAR,
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
    QCOMPARE(bank1, 1);
    QCOMPARE(state.maxTilesForBank(1), 1500);

    const int bank2 = state.addCharsetBank(
        QStringLiteral("WideFont"),
        -1,
        nullptr,
        -1,
        -1,
        State::CHARACTER_MODE_MULTICOLOR,
        State::FOREGROUND_COLOR_GLOBAL,
        State::TileProperties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 120 });
    QCOMPARE(bank2, 2);

    // Map 1 references Bank 1 and stores tile 1,499 (> Bank 0's 64 tiles).
    state.mapAdd();
    state.setMapBankIndex(1, 1);
    state.setMapIndex(1);
    state.setTileIndex(1499);
    state.mapPaint(QPoint(2, 1), 1499, false);

    // KERN: glyph 1,400 with advanceWidth = 14 (exceeds Bank 0's 64 tiles AND 8px width).
    vchar64::FontKerningTable kerning;
    kerning.enabled = true;
    kerning.glyphs.assign(1401U, vchar64::GlyphSpacingMetric { 0, 8U, 0U });
    kerning.glyphs[1400U] = vchar64::GlyphSpacingMetric { 1, 14U, U'W' };
    state.setFontKerningDirect(kerning);

    // TRRN on Bank 1 referencing emptyTile = 1,200 and mask tile = 1,450 (> 1,024).
    vchar64::TerrainSet terrain;
    terrain.name = QStringLiteral("BitmapTerrain");
    terrain.bankIndex = 1;
    terrain.emptyTile = 1200U;
    terrain.terrains.push_back(vchar64::TerrainEntry { QStringLiteral("Rock"), QColor(120, 120, 120) });
    terrain.tileMasks[1450U] = vchar64::TerrainTileMask { 1U, { 1U, 0U, 1U, 0U } };
    state.setTerrainSetsDirect({ terrain });

    // ANIM on Bank 1: TileAnimation (1,300 -> 1,301) and CharCycleAnimation (char 900).
    vchar64::AnimationSet anims;
    vchar64::TileAnimation tile_anim;
    tile_anim.name = QStringLiteral("Waterfall");
    tile_anim.bankIndex = 1;
    tile_anim.sourceTile = 1300U;
    tile_anim.frames.push_back(vchar64::TileAnimationFrame { 1300U, 4U });
    tile_anim.frames.push_back(vchar64::TileAnimationFrame { 1301U, 4U });
    anims.tileAnimations.push_back(tile_anim);

    vchar64::CharCycleAnimation char_cycle;
    char_cycle.name = QStringLiteral("Sparkle");
    char_cycle.bankIndex = 1;
    char_cycle.charIndex = 900U;
    char_cycle.direction = vchar64::CycleDirection::kRight;
    char_cycle.intervalFrames = 6U;
    anims.charCycles.push_back(char_cycle);
    state.setAnimationSetDirect(anims);

    const QString path = temp_dir.filePath(QStringLiteral("pre_bnks_bounds.vchar64proj"));
    QVERIFY(StateExport::saveVChar64(state, path).isOk());

    State reloaded;
    const vchar64::Result<vchar64::ImportReport> load_res = StateImport::loadVChar64(reloaded, path);
    QVERIFY2(load_res.isOk(), qPrintable(load_res.isOk() ? QString() : load_res.error().detail));
    QVERIFY(load_res.value().warnings.isEmpty());

    QCOMPARE(reloaded.mapAt(1)[1U * 8U + 2U], uint16_t { 1499U });
    QVERIFY(reloaded.hasFontKerning());
    QCOMPARE(reloaded.fontKerning().glyphs.size(), size_t { 1500U });
    QCOMPARE(reloaded.fontKerning().glyphs[1400U].advanceWidth, uint16_t { 14U });
    QCOMPARE(reloaded.terrainSets().size(), size_t { 1U });
    QCOMPARE(reloaded.terrainSets()[0].emptyTile, uint16_t { 1200U });
    QVERIFY(reloaded.terrainSets()[0].tileMasks.contains(1450U));
    QCOMPARE(reloaded.animationSet().tileAnimations.size(), size_t { 1U });
    QCOMPARE(reloaded.animationSet().tileAnimations[0].sourceTile, uint16_t { 1300U });
    QCOMPARE(reloaded.animationSet().tileAnimations[0].frames.size(), size_t { 2U });
    QCOMPARE(reloaded.animationSet().tileAnimations[0].frames[1].tileIndex, uint16_t { 1301U });
    QCOMPARE(reloaded.animationSet().charCycles.size(), size_t { 1U });
    QCOMPARE(reloaded.animationSet().charCycles[0].charIndex, uint16_t { 900U });
}

void StateImportTest::testPerBankBnksV2MscrAndRbnkAdversarialRejection()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // Build a valid 2-bank mixed project: Bank 0 Text Hi-Res 1x1 + Bank 1 Bitmap MC 1x1,
    // Map 0 -> Bank 0 (Text), Map 1 -> Bank 1 (Bitmap, emits MSCR).
    State baseline;
    baseline.setCharacterMode(State::CHARACTER_MODE_HIRES);
    baseline.setForegroundColorMode(State::FOREGROUND_COLOR_GLOBAL);
    baseline.setMapSize(QSize(4, 3));
    baseline.addCharsetBank(
        QStringLiteral("Bmp"),
        -1,
        nullptr,
        -1,
        -1,
        State::CHARACTER_MODE_BITMAP_MULTICOLOR,
        State::FOREGROUND_COLOR_PER_CHAR,
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
    baseline.mapAdd();
    baseline.setMapBankIndex(1, 1);
    baseline.setMapIndex(1);
    baseline.screenColorMapPaint(QPoint(0, 0), 0x7AU);

    const QString base_path = temp_dir.filePath(QStringLiteral("adv_mixed.vchar64proj"));
    QVERIFY(StateExport::saveVChar64(baseline, base_path).isOk());
    QFile file(base_path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray valid_bytes = file.readAll();
    file.close();

    const auto replace_chunk = [&valid_bytes](const char tag[4], const QByteArray& new_payload) -> QByteArray {
        QByteArray out = valid_bytes;
        const qsizetype pos = out.indexOf(QByteArray::fromRawData(tag, 4));
        if (pos < 48 || pos + 8 > out.size()) {
            return QByteArray();
        }
        const quint32 orig_len = qFromLittleEndian<quint32>(
            reinterpret_cast<const uchar*>(out.constData() + pos + 4));
        QByteArray header(8, '\0');
        std::memcpy(header.data(), tag, 4);
        qToLittleEndian<quint32>(
            static_cast<quint32>(new_payload.size()),
            reinterpret_cast<uchar*>(header.data() + 4));
        out.replace(pos, 8 + static_cast<qsizetype>(orig_len), header + new_payload);
        return out;
    };

    const auto append_chunk = [](QByteArray raw, const char tag[4], const QByteArray& payload) -> QByteArray {
        QByteArray header(8, '\0');
        std::memcpy(header.data(), tag, 4);
        qToLittleEndian<quint32>(
            static_cast<quint32>(payload.size()),
            reinterpret_cast<uchar*>(header.data() + 4));
        raw.append(header);
        raw.append(payload);
        return raw;
    };

    // Transactional rollback verifier: target State must remain untouched on every load error.
    const auto load_expect_error_transactional = [](QByteArray data) {
        QVERIFY(!data.isEmpty());
        State target;
        target.setMapSize(QSize(5, 5));
        target.setPenColorDirect(State::PEN_BACKGROUND, 9U);
        QBuffer buffer(&data);
        const vchar64::Result<vchar64::ImportReport> res = StateImport::loadVChar64(target, buffer);
        QVERIFY(!res.isOk());
        QCOMPARE(target.getMapSize(), QSize(5, 5));
        QCOMPARE(target.basePenColor(State::PEN_BACKGROUND), uint8_t { 9U });
    };

    // Helper to synthesize a single-extra-bank BNKS v2 payload for targeted corruption.
    const auto make_bnks_v2 = [](
                                  uint8_t mode,
                                  uint8_t fg_mode,
                                  uint8_t tw,
                                  uint8_t th,
                                  uint8_t interleaved,
                                  uint8_t layout,
                                  uint16_t char_count,
                                  uint16_t tile_count,
                                  uint16_t colors_count,
                                  uint8_t flags,
                                  bool include_tile_screen_colors) -> QByteArray {
        QByteArray p;
        const auto u16 = [&p](uint16_t v) {
            std::array<char, 2> b { };
            qToLittleEndian<quint16>(v, reinterpret_cast<uchar*>(b.data()));
            p.append(b.data(), 2);
        };
        p.append('\x02'); // version 2
        p.append('\x02'); // 2 banks
        u16(0U); // Bank 0 name len
        u16(0U); // Bank 1 name len
        p.append(static_cast<char>(mode));
        p.append(static_cast<char>(fg_mode));
        p.append(static_cast<char>(tw));
        p.append(static_cast<char>(th));
        p.append(static_cast<char>(interleaved));
        p.append(static_cast<char>(layout));
        u16(char_count);
        p.append(static_cast<qsizetype>(char_count) * 8, '\x00');
        u16(tile_count);
        u16(colors_count);
        p.append(static_cast<qsizetype>(colors_count), '\x01');
        if (include_tile_screen_colors) {
            p.append(static_cast<qsizetype>(colors_count), '\x10');
        }
        if (layout == static_cast<uint8_t>(State::TILE_LAYOUT_ARBITRARY)) {
            const uint8_t cell_w = (char_count > 256U) ? 2U : 1U;
            p.append(static_cast<char>(cell_w));
            p.append(static_cast<qsizetype>(tile_count) * tw * th * cell_w, '\x00');
        }
        p.append(static_cast<char>(flags));
        return p;
    };

    // 1. BNKS v2 field validation failures.
    // Retired version = 1, invalid version = 0, future version = 3.
    load_expect_error_transactional(replace_chunk("BNKS", QByteArray::fromRawData("\x01\x01\x00\x00", 4)));
    load_expect_error_transactional(replace_chunk("BNKS", QByteArray::fromRawData("\x00\x01\x00\x00", 4)));
    load_expect_error_transactional(replace_chunk("BNKS", QByteArray::fromRawData("\x03\x01\x00\x00", 4)));
    // character_mode = 5 (out of range).
    load_expect_error_transactional(replace_chunk("BNKS", make_bnks_v2(5U, 0U, 1U, 1U, 1U, 0U, 256U, 256U, 256U, 0U, false)));
    // foreground_color_mode = 4 (out of range).
    load_expect_error_transactional(replace_chunk("BNKS", make_bnks_v2(0U, 4U, 1U, 1U, 1U, 0U, 256U, 256U, 256U, 0U, false)));
    // tile_width = 0 and tile_width = 33.
    load_expect_error_transactional(replace_chunk("BNKS", make_bnks_v2(0U, 0U, 0U, 1U, 1U, 0U, 256U, 256U, 256U, 0U, false)));
    load_expect_error_transactional(replace_chunk("BNKS", make_bnks_v2(0U, 0U, 33U, 1U, 1U, 0U, 256U, 256U, 256U, 0U, false)));
    // char_interleaved = 0.
    load_expect_error_transactional(replace_chunk("BNKS", make_bnks_v2(0U, 0U, 1U, 1U, 0U, 0U, 256U, 256U, 256U, 0U, false)));
    // TILE_LAYOUT_FORMULA_SHEET (2) on a Bitmap bank.
    load_expect_error_transactional(replace_chunk("BNKS", make_bnks_v2(4U, 0U, 1U, 1U, 1U, 2U, 256U, 256U, 256U, 0U, true)));
    // char_count > 256 on a Text bank.
    load_expect_error_transactional(replace_chunk("BNKS", make_bnks_v2(0U, 0U, 1U, 1U, 1U, 0U, 257U, 256U, 256U, 0U, false)));
    // tile_count > 1024 on Text Arbitrary.
    load_expect_error_transactional(replace_chunk("BNKS", make_bnks_v2(0U, 0U, 1U, 1U, 1U, 1U, 256U, 1025U, 1025U, 0U, false)));
    // flags unknown bits 0x20 and 0x80.
    load_expect_error_transactional(replace_chunk("BNKS", make_bnks_v2(0U, 0U, 1U, 1U, 1U, 0U, 256U, 256U, 256U, 0x20U, false)));
    load_expect_error_transactional(replace_chunk("BNKS", make_bnks_v2(0U, 0U, 1U, 1U, 1U, 0U, 256U, 256U, 256U, 0x80U, false)));
    // flags & 0x10 (has_char_screen_colors) on a Text bank.
    {
        QByteArray bad_text_screen_flag = make_bnks_v2(0U, 0U, 1U, 1U, 1U, 0U, 256U, 256U, 256U, 0x10U, false);
        std::array<char, 2> count_b { };
        qToLittleEndian<quint16>(256U, reinterpret_cast<uchar*>(count_b.data()));
        bad_text_screen_flag.append(count_b.data(), 2);
        bad_text_screen_flag.append(256, '\x10');
        load_expect_error_transactional(replace_chunk("BNKS", bad_text_screen_flag));
    }
    // Truncated tile_screen_colors on a Bitmap bank.
    load_expect_error_transactional(replace_chunk("BNKS", make_bnks_v2(4U, 0U, 1U, 1U, 1U, 0U, 256U, 256U, 256U, 0U, false)));
    // Bitmap Arbitrary bank with char_count = 300 (> 256) but tile_table_cell_width == 1 -> reject.
    {
        QByteArray bad_cell_w;
        const auto u16 = [&bad_cell_w](uint16_t v) {
            std::array<char, 2> b { };
            qToLittleEndian<quint16>(v, reinterpret_cast<uchar*>(b.data()));
            bad_cell_w.append(b.data(), 2);
        };
        bad_cell_w.append('\x02'); // version 2
        bad_cell_w.append('\x02'); // 2 banks
        u16(0U);
        u16(0U);
        bad_cell_w.append(static_cast<char>(State::CHARACTER_MODE_BITMAP_MULTICOLOR));
        bad_cell_w.append(static_cast<char>(State::FOREGROUND_COLOR_PER_CHAR));
        bad_cell_w.append('\x02'); // tile_width
        bad_cell_w.append('\x02'); // tile_height
        bad_cell_w.append('\x01'); // interleaved
        bad_cell_w.append(static_cast<char>(State::TILE_LAYOUT_ARBITRARY));
        u16(300U); // char_count > 256
        bad_cell_w.append(300 * 8, '\x00');
        u16(2U); // tile_count
        u16(2U); // colors_count
        bad_cell_w.append(2, '\x01'); // tile_colors
        bad_cell_w.append(2, '\x10'); // tile_screen_colors
        bad_cell_w.append('\x01'); // ILLEGAL tile_table_cell_width == 1 for char_count > 256
        bad_cell_w.append(2 * 4, '\x00');
        bad_cell_w.append('\x00'); // flags
        load_expect_error_transactional(replace_chunk("BNKS", bad_cell_w));
    }
    // Trailing garbage byte on valid Bitmap bank.
    {
        QByteArray valid_bmp_bnks = make_bnks_v2(4U, 2U, 1U, 1U, 1U, 0U, 256U, 256U, 256U, 0U, true);
        valid_bmp_bnks.append('\xEE');
        load_expect_error_transactional(replace_chunk("BNKS", valid_bmp_bnks));
    }

    // 2. MSCR adversarial failures (transactional rollback).
    // Bad version = 2.
    load_expect_error_transactional(replace_chunk("MSCR", QByteArray::fromRawData("\x02\x00\x00", 3)));
    // Truncated header (2 bytes).
    load_expect_error_transactional(replace_chunk("MSCR", QByteArray::fromRawData("\x01\x00", 2)));
    // map_index >= num_maps (map_index = 2 when num_maps == 2).
    {
        QByteArray bad_idx(3 + 2 + 12, '\x00');
        bad_idx[0] = '\x01';
        qToLittleEndian<quint16>(1U, reinterpret_cast<uchar*>(bad_idx.data() + 1));
        qToLittleEndian<quint16>(2U, reinterpret_cast<uchar*>(bad_idx.data() + 3));
        load_expect_error_transactional(replace_chunk("MSCR", bad_idx));
    }
    // Duplicate map_index ([1, 1]).
    {
        QByteArray dup_idx(3 + 2 * (2 + 12), '\x00');
        dup_idx[0] = '\x01';
        qToLittleEndian<quint16>(2U, reinterpret_cast<uchar*>(dup_idx.data() + 1));
        qToLittleEndian<quint16>(1U, reinterpret_cast<uchar*>(dup_idx.data() + 3));
        qToLittleEndian<quint16>(1U, reinterpret_cast<uchar*>(dup_idx.data() + 3 + 14));
        load_expect_error_transactional(replace_chunk("MSCR", dup_idx));
    }
    // Non-increasing map_index ([1, 0]).
    {
        QByteArray unsorted_idx(3 + 2 * (2 + 12), '\x00');
        unsorted_idx[0] = '\x01';
        qToLittleEndian<quint16>(2U, reinterpret_cast<uchar*>(unsorted_idx.data() + 1));
        qToLittleEndian<quint16>(1U, reinterpret_cast<uchar*>(unsorted_idx.data() + 3));
        qToLittleEndian<quint16>(0U, reinterpret_cast<uchar*>(unsorted_idx.data() + 3 + 14));
        load_expect_error_transactional(replace_chunk("MSCR", unsorted_idx));
    }
    // Wrong payload length (1 byte short & 1 byte long).
    {
        QByteArray short_mscr(3 + 2 + 11, '\x00');
        short_mscr[0] = '\x01';
        qToLittleEndian<quint16>(1U, reinterpret_cast<uchar*>(short_mscr.data() + 1));
        qToLittleEndian<quint16>(1U, reinterpret_cast<uchar*>(short_mscr.data() + 3));
        load_expect_error_transactional(replace_chunk("MSCR", short_mscr));

        QByteArray long_mscr(3 + 2 + 13, '\x00');
        long_mscr[0] = '\x01';
        qToLittleEndian<quint16>(1U, reinterpret_cast<uchar*>(long_mscr.data() + 1));
        qToLittleEndian<quint16>(1U, reinterpret_cast<uchar*>(long_mscr.data() + 3));
        load_expect_error_transactional(replace_chunk("MSCR", long_mscr));
    }

    // 3. MSCR missing-map recovery: empty MSCR (entry_count = 0) omits Bitmap Map 1 ->
    //    loads cleanly with warning and default-filled screenColorMapAt(1).
    {
        QByteArray empty_mscr = replace_chunk("MSCR", QByteArray::fromRawData("\x01\x00\x00", 3));
        QBuffer buffer(&empty_mscr);
        State recovered;
        const vchar64::Result<vchar64::ImportReport> res = StateImport::loadVChar64(recovered, buffer);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QVERIFY(!res.value().warnings.isEmpty());
        QCOMPARE(recovered.screenColorMapAt(0), nullptr);
        QVERIFY(recovered.screenColorMapAt(1) != nullptr);
        QCOMPARE(recovered.screenColorMapAt(1)->size(), size_t { 12U });
        QCOMPARE((*recovered.screenColorMapAt(1))[0U], State::kDefaultScreenColor);
    }

    // 4. RBNK incompatible override recovery: inject RBNK assigning Bitmap Bank 1 to
    //    room 0 of Text Map 0 -> loads cleanly with warning and discards override.
    {
        QByteArray rbnk_payload(10, '\x00');
        rbnk_payload[0] = '\x01';
        qToLittleEndian<quint32>(1U, reinterpret_cast<uchar*>(rbnk_payload.data() + 1));
        qToLittleEndian<quint16>(0U, reinterpret_cast<uchar*>(rbnk_payload.data() + 5)); // map 0 (Text)
        qToLittleEndian<quint16>(0U, reinterpret_cast<uchar*>(rbnk_payload.data() + 7)); // room 0
        rbnk_payload[9] = '\x01'; // bank 1 (Bitmap)
        QByteArray with_bad_rbnk = append_chunk(valid_bytes, "RBNK", rbnk_payload);

        QBuffer buffer(&with_bad_rbnk);
        State recovered;
        const vchar64::Result<vchar64::ImportReport> res = StateImport::loadVChar64(recovered, buffer);
        QVERIFY2(res.isOk(), qPrintable(res.isOk() ? QString() : res.error().detail));
        QVERIFY(!res.value().warnings.isEmpty());
        QVERIFY(recovered.roomBankOverridesForMap(0).empty());
    }
}

void StateImportTest::testV6NonBitmapWithScreenColorsReconcilesAndResaves()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    const auto build_crafted_non_bitmap_v6 = [](bool with_metadata_chunk, bool variable_map_sizes) -> QByteArray {
        const uint8_t num_maps = variable_map_sizes ? 2U : 1U;
        StateImport::VChar64Header header { };
        std::memcpy(header.id, "VChar", 5);
        header.version = 6U;
        header.colors[0] = 0U;
        header.colors[1] = 11U;
        header.colors[2] = 12U;
        header.colors[3] = 1U;
        header.vic_res = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
        header.num_chars = qToLittleEndian<quint16>(256U);
        header.tile_width = 1U;
        header.tile_height = 1U;
        header.char_interleaved = 1U;
        header.color_mode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR);
        header.map_width = qToLittleEndian<quint16>(4U);
        header.map_height = qToLittleEndian<quint16>(3U);
        header.export_features = static_cast<uint8_t>(State::EXPORT_FEATURE_ALL);
        header.export_format = static_cast<uint8_t>(State::EXPORT_FORMAT_RAW);
        header.keyboard_mapping = static_cast<uint8_t>(State::KEYBOARD_MAPPING_C64);
        header.bg_color_3 = 6U;
        header.num_maps = num_maps;

        StateImport::VChar64V5ExtHeader ext_header { };
        ext_header.tile_layout_mode = static_cast<uint8_t>(State::TILE_LAYOUT_FORMULA);
        ext_header.map_cell_width = 1U;
        ext_header.num_tiles = qToLittleEndian<quint16>(256U);
        ext_header.colors_count = qToLittleEndian<quint16>(256U);
        ext_header.address_tiles = qToLittleEndian<quint16>(0x4800U);
        ext_header.map_export_width = static_cast<uint8_t>(State::MapExportWidth::kAuto);
        ext_header.reserved[0] = 1U;
        ext_header.reserved[1] = 1U; // Unexpected has_screen_colors on Text Hi-Res.
        qToLittleEndian<quint16>(0x4C00U, &ext_header.reserved[2]);
        uint8_t v6_flags = 0U;
        if (with_metadata_chunk) {
            v6_flags = static_cast<uint8_t>(v6_flags | StateImport::kV6FlagHasMetadataChunks);
        }
        if (variable_map_sizes) {
            v6_flags = static_cast<uint8_t>(v6_flags | StateImport::kV6FlagVariableMapSizes);
        }
        ext_header.reserved[4] = v6_flags;

        QByteArray data;
        data.append(reinterpret_cast<const char*>(&header), static_cast<qsizetype>(sizeof(header)));
        data.append(reinterpret_cast<const char*>(&ext_header), static_cast<qsizetype>(sizeof(ext_header)));
        data.append(2048, '\x55'); // Charset
        data.append(256, '\x07'); // Tile colors
        if (variable_map_sizes) {
            std::array<uint8_t, 8> dims { };
            qToLittleEndian<quint16>(4U, dims.data() + 0);
            qToLittleEndian<quint16>(3U, dims.data() + 2);
            qToLittleEndian<quint16>(5U, dims.data() + 4);
            qToLittleEndian<quint16>(2U, dims.data() + 6);
            data.append(reinterpret_cast<const char*>(dims.data()), 8);
        }
        data.append(12, '\x11'); // Map 0 cells (4x3)
        if (variable_map_sizes) {
            data.append(10, '\x22'); // Map 1 cells (5x2)
        }
        data.append(12, '\x03'); // Color map 0
        if (variable_map_sizes) {
            data.append(10, '\x05'); // Color map 1
        }
        data.append(256, static_cast<char>(0xABU)); // Crafted tile screen colors
        data.append(12, static_cast<char>(0xCDU)); // Crafted dense screen-color map 0
        if (variable_map_sizes) {
            data.append(10, static_cast<char>(0xEFU)); // Crafted dense screen-color map 1
        }
        if (with_metadata_chunk) {
            QByteArray mnam_payload;
            std::array<uint8_t, 2> count_bytes { };
            qToLittleEndian<quint16>(1U, count_bytes.data());
            mnam_payload.append(reinterpret_cast<const char*>(count_bytes.data()), 2);
            const QByteArray name_utf8 = QByteArrayLiteral("Town");
            std::array<uint8_t, 2> len_bytes { };
            qToLittleEndian<quint16>(static_cast<quint16>(name_utf8.size()), len_bytes.data());
            mnam_payload.append(reinterpret_cast<const char*>(len_bytes.data()), 2);
            mnam_payload.append(name_utf8);

            std::array<uint8_t, 4> chunk_len_bytes { };
            qToLittleEndian<quint32>(static_cast<quint32>(mnam_payload.size()), chunk_len_bytes.data());
            data.append("MNAM", 4);
            data.append(reinterpret_cast<const char*>(chunk_len_bytes.data()), 4);
            data.append(mnam_payload);
        }
        return data;
    };

    // 1. Single-bank Text Hi-Res with has_screen_colors=1 and NO metadata chunks.
    {
        QByteArray raw = build_crafted_non_bitmap_v6(/*with_metadata_chunk=*/false, /*variable_map_sizes=*/false);
        QBuffer buffer(&raw);
        State loaded;
        const vchar64::Result<vchar64::ImportReport> load_res = StateImport::loadVChar64(loaded, buffer);
        QVERIFY2(load_res.isOk(), qPrintable(load_res.isOk() ? QString() : load_res.error().detail));
        QCOMPARE(load_res.value().warnings.size(), 1);
        QVERIFY(load_res.value().warnings[0].contains(QStringLiteral("screen-color")));
        QCOMPARE(loaded.screenColorMapAt(0), nullptr);
        QVERIFY(!loaded.hasAnyScreenColorMap());
        QCOMPARE(loaded.getScreenColorForTile(0), State::kDefaultScreenColor);

        const QString resaved_path = temp_dir.filePath(QStringLiteral("reconciled_no_chunks.vchar64proj"));
        const vchar64::Result<qint64> save_res = StateExport::saveVChar64(loaded, resaved_path);
        QVERIFY2(save_res.isOk(), qPrintable(save_res.isOk() ? QString() : save_res.error().detail));

        State round_tripped;
        const vchar64::Result<vchar64::ImportReport> reload_res = StateImport::loadVChar64(round_tripped, resaved_path);
        QVERIFY2(reload_res.isOk(), qPrintable(reload_res.isOk() ? QString() : reload_res.error().detail));
        QVERIFY(reload_res.value().warnings.isEmpty());
        QCOMPARE(round_tripped.screenColorMapAt(0), nullptr);
    }

    // 2. Single-bank Text Hi-Res with has_screen_colors=1 AND a metadata chunk ("MNAM").
    {
        QByteArray raw = build_crafted_non_bitmap_v6(/*with_metadata_chunk=*/true, /*variable_map_sizes=*/false);
        QBuffer buffer(&raw);
        State loaded;
        const vchar64::Result<vchar64::ImportReport> load_res = StateImport::loadVChar64(loaded, buffer);
        QVERIFY2(load_res.isOk(), qPrintable(load_res.isOk() ? QString() : load_res.error().detail));
        QCOMPARE(load_res.value().warnings.size(), 1);
        QCOMPARE(loaded.getMapName(0), QStringLiteral("Town"));
        QCOMPARE(loaded.screenColorMapAt(0), nullptr);
        QVERIFY(!loaded.hasAnyScreenColorMap());

        const QString resaved_path = temp_dir.filePath(QStringLiteral("reconciled_with_mnam.vchar64proj"));
        QVERIFY(StateExport::saveVChar64(loaded, resaved_path).isOk());
    }

    // 3. Single-bank Text Hi-Res with has_screen_colors=1 AND variable map sizes (2 maps, no chunks).
    {
        QByteArray raw = build_crafted_non_bitmap_v6(/*with_metadata_chunk=*/false, /*variable_map_sizes=*/true);
        QBuffer buffer(&raw);
        State loaded;
        const vchar64::Result<vchar64::ImportReport> load_res = StateImport::loadVChar64(loaded, buffer);
        QVERIFY2(load_res.isOk(), qPrintable(load_res.isOk() ? QString() : load_res.error().detail));
        QCOMPARE(load_res.value().warnings.size(), 1);
        QCOMPARE(loaded.getMapCount(), 2);
        QCOMPARE(loaded.getMapSize(0), QSize(4, 3));
        QCOMPARE(loaded.getMapSize(1), QSize(5, 2));
        QCOMPARE(loaded.screenColorMapAt(0), nullptr);
        QCOMPARE(loaded.screenColorMapAt(1), nullptr);
        QVERIFY(!loaded.hasAnyScreenColorMap());

        const QString resaved_path = temp_dir.filePath(QStringLiteral("reconciled_var_maps.vchar64proj"));
        QVERIFY(StateExport::saveVChar64(loaded, resaved_path).isOk());
    }

    // 4. Legitimate single-bank Bitmap v6 dense round-trip still emits zero warnings.
    {
        State bitmap_state;
        bitmap_state.setCharacterMode(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        bitmap_state.setForegroundColorMode(State::FOREGROUND_COLOR_PER_CHAR);
        bitmap_state.setMapSize(QSize(4, 3));
        bitmap_state.screenColorMapPaint(QPoint(2, 1), 0x6AU);

        const QString bitmap_path = temp_dir.filePath(QStringLiteral("valid_single_bitmap.vchar64proj"));
        QVERIFY(StateExport::saveVChar64(bitmap_state, bitmap_path).isOk());

        State reloaded;
        const vchar64::Result<vchar64::ImportReport> reload_res = StateImport::loadVChar64(reloaded, bitmap_path);
        QVERIFY2(reload_res.isOk(), qPrintable(reload_res.isOk() ? QString() : reload_res.error().detail));
        QVERIFY(reload_res.value().warnings.isEmpty());
        QVERIFY(reloaded.screenColorMapAt(0) != nullptr);
        QCOMPARE((*reloaded.screenColorMapAt(0))[1U * 4U + 2U], uint8_t { 0x6AU });
    }
}

void StateImportTest::testV6MultiBankInPlaceClampingAndWarnings()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // Build a 3-bank variable-map-size project with distinct per-bank tile limits:
    // - Bank 0: 1x1 Text Hi-Res Arbitrary, 10 tiles (0..9)
    // - Bank 1: 1x1 Text Hi-Res Arbitrary, 300 tiles (0..299) -> 16-bit map cells
    // - Bank 2: 1x1 Text Hi-Res Arbitrary, 40 tiles (0..39)
    // Map 0 (4x2, default Bank 0, 2x2 rooms): R0 -> Bank 0 (10), R1 -> Bank 2 (40) via RBNK
    // Map 1 (6x2, default Bank 1, 2x2 rooms): R0/R1 -> Bank 1 (300), R2 -> Bank 0 (10) via RBNK
    State source;
    source.setCharacterMode(State::CHARACTER_MODE_HIRES);
    source.setForegroundColorMode(State::FOREGROUND_COLOR_GLOBAL);
    source.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 10 });
    source.setMapSize(QSize(4, 2));

    const int bank1 = source.addCharsetBank(
        QStringLiteral("LargeBank"),
        -1,
        nullptr,
        -1,
        -1,
        State::CHARACTER_MODE_HIRES,
        State::FOREGROUND_COLOR_GLOBAL,
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 300 });
    QCOMPARE(bank1, 1);

    const int bank2 = source.addCharsetBank(
        QStringLiteral("MediumBank"),
        -1,
        nullptr,
        -1,
        -1,
        State::CHARACTER_MODE_HIRES,
        State::FOREGROUND_COLOR_GLOBAL,
        State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 40 });
    QCOMPARE(bank2, 2);

    source.mapAdd();
    source.setMapIndex(1);
    source.setActiveMapSize(QSize(6, 2));
    source.setMapBankIndex(1, 1);

    State::RoomGridConfig grid;
    grid.enabled = true;
    grid.roomSize = QSize(2, 2);
    source.setRoomGridDirect(grid);
    source.setRoomBankOverride(0, 1, 2);
    source.setRoomBankOverride(1, 2, 0);

    // Clear both maps to tile 0 and plant distinct sentinel tiles at known coordinates
    // to verify map buffer offsets and avoid default 0x20 fill polluting clamp counts.
    source.setMapIndex(0);
    source.mapClear(0);
    source.setActiveBankIndex(0);
    source.mapPaint(QPoint(0, 0), 7, false);
    source.setActiveBankIndex(2);
    source.mapPaint(QPoint(2, 0), 35, false);
    source.mapPaint(QPoint(3, 0), 36, false);

    source.setMapIndex(1);
    source.mapClear(0);
    source.setActiveBankIndex(1);
    source.mapPaint(QPoint(0, 0), 280, false);
    source.mapPaint(QPoint(1, 0), 281, false);
    source.setActiveBankIndex(0);
    source.mapPaint(QPoint(4, 0), 5, false);

    const QString base_path = temp_dir.filePath(QStringLiteral("multibank_clamp.vchar64proj"));
    QVERIFY(StateExport::saveVChar64(source, base_path).isOk());

    // Baseline round-trips cleanly with zero warnings.
    {
        State baseline_reloaded;
        const vchar64::Result<vchar64::ImportReport> baseline_res = StateImport::loadVChar64(
            baseline_reloaded,
            base_path);
        QVERIFY2(
            baseline_res.isOk(),
            qPrintable(baseline_res.isOk() ? QString() : baseline_res.error().detail));
        QVERIFY(baseline_res.value().warnings.isEmpty());
    }

    QFile saved_file(base_path);
    QVERIFY(saved_file.open(QIODevice::ReadOnly));
    const QByteArray baseline_bytes = saved_file.readAll();
    saved_file.close();

    // Baseline offset: 32 (hdr) + 16 (ext) + 2048 (charset) + 10 (colors) + 10 (tile table) + 8 (var map sizes).
    constexpr qsizetype kMap0Offset = 32 + 16 + 2048 + 10 + 10 + 8;
    constexpr qsizetype kMap1Offset = kMap0Offset + 8 * 2;
    const auto read_u16_le = [](const QByteArray& bytes, qsizetype offset) -> uint16_t {
        return qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(bytes.constData() + offset));
    };
    const auto write_u16_le = [](QByteArray& bytes, qsizetype offset, uint16_t value) {
        qToLittleEndian<quint16>(value, reinterpret_cast<uchar*>(bytes.data() + offset));
    };
    QCOMPARE(read_u16_le(baseline_bytes, kMap0Offset + 0 * 2), uint16_t { 7U });
    QCOMPARE(read_u16_le(baseline_bytes, kMap0Offset + 2 * 2), uint16_t { 35U });
    QCOMPARE(read_u16_le(baseline_bytes, kMap1Offset + 0 * 2), uint16_t { 280U });
    QCOMPARE(read_u16_le(baseline_bytes, kMap1Offset + 4 * 2), uint16_t { 5U });

    const auto assert_state_cell_parity = [](const State& loaded) {
        for (int map_index = 0; map_index < loaded.getMapCount(); ++map_index) {
            const QSize map_size = loaded.getMapSize(map_index);
            const State::MapBuffer& map_buffer = loaded.mapAt(map_index);
            for (int y = 0; y < map_size.height(); ++y) {
                for (int x = 0; x < map_size.width(); ++x) {
                    const uint16_t cell = map_buffer[static_cast<size_t>(y) * static_cast<size_t>(map_size.width())
                        + static_cast<size_t>(x)];
                    const int limit = loaded.maxTilesForCell(QPoint(x, y), map_index);
                    QVERIFY2(
                        static_cast<int>(cell) < limit,
                        qPrintable(QStringLiteral("Map %1 cell (%2,%3)=%4 >= limit %5")
                                .arg(map_index)
                                .arg(x)
                                .arg(y)
                                .arg(cell)
                                .arg(limit)));
                }
            }
        }
    };

    // 1. Over-range cells in both map-default and room-override regions clamp with warning while
    //    valid larger-bank tiles (35 in Bank 2, 280 in Bank 1) remain intact.
    {
        QByteArray patched = baseline_bytes;
        write_u16_le(patched, kMap0Offset + 0 * 2, 25U); // Map 0 R0 (Bank 0, max 9) -> 9
        write_u16_le(patched, kMap0Offset + 3 * 2, 99U); // Map 0 R1 (Bank 2, max 39) -> 39
        write_u16_le(patched, kMap1Offset + 1 * 2, 500U); // Map 1 R0 (Bank 1, max 299) -> 299
        write_u16_le(patched, kMap1Offset + 4 * 2, 75U); // Map 1 R2 (Bank 0, max 9) -> 9

        QBuffer buffer(&patched);
        State loaded;
        const vchar64::Result<vchar64::ImportReport> load_res = StateImport::loadVChar64(loaded, buffer);
        QVERIFY2(load_res.isOk(), qPrintable(load_res.isOk() ? QString() : load_res.error().detail));
        QCOMPARE(load_res.value().warnings.size(), 1);
        QVERIFY(load_res.value().warnings[0].contains(QStringLiteral("Clamped 4")));
        QVERIFY(load_res.value().warnings[0].contains(QStringLiteral("bank tile limits")));

        QCOMPARE(loaded.mapAt(0)[0U], uint16_t { 9U });
        QCOMPARE(loaded.mapAt(0)[2U], uint16_t { 35U });
        QCOMPARE(loaded.mapAt(0)[3U], uint16_t { 39U });
        QCOMPARE(loaded.mapAt(1)[0U], uint16_t { 280U });
        QCOMPARE(loaded.mapAt(1)[1U], uint16_t { 299U });
        QCOMPARE(loaded.mapAt(1)[4U], uint16_t { 9U });
        assert_state_cell_parity(loaded);
    }

    // 2. Same patched maps with ROOM grid disabled: RBNK overrides do not apply, so Map 0 R1
    //    clamps to Bank 0 (9) and Map 1 R2 preserves value 75 under Bank 1 (300).
    {
        QByteArray patched = baseline_bytes;
        write_u16_le(patched, kMap0Offset + 0 * 2, 25U);
        write_u16_le(patched, kMap0Offset + 3 * 2, 99U);
        write_u16_le(patched, kMap1Offset + 1 * 2, 500U);
        write_u16_le(patched, kMap1Offset + 4 * 2, 75U);

        const qsizetype room_pos = patched.indexOf(QByteArrayLiteral("ROOM"), kMap1Offset);
        QVERIFY(room_pos > 0);
        // ROOM chunk: 4-byte tag + 4-byte len + [0]=version(1), [1]=enabled(1->0).
        patched[room_pos + 8 + 1] = '\x00';

        QBuffer buffer(&patched);
        State loaded;
        const vchar64::Result<vchar64::ImportReport> load_res = StateImport::loadVChar64(loaded, buffer);
        QVERIFY2(load_res.isOk(), qPrintable(load_res.isOk() ? QString() : load_res.error().detail));
        QCOMPARE(load_res.value().warnings.size(), 1);
        QVERIFY(load_res.value().warnings[0].contains(QStringLiteral("Clamped 4")));

        QCOMPARE(loaded.mapAt(0)[0U], uint16_t { 9U });
        QCOMPARE(loaded.mapAt(0)[2U], uint16_t { 9U });
        QCOMPARE(loaded.mapAt(0)[3U], uint16_t { 9U });
        QCOMPARE(loaded.mapAt(1)[0U], uint16_t { 280U });
        QCOMPARE(loaded.mapAt(1)[1U], uint16_t { 299U });
        QCOMPARE(loaded.mapAt(1)[4U], uint16_t { 75U });
        assert_state_cell_parity(loaded);
    }

    // 3. Out-of-range MBNK bank ID (200) clamps to the LAST bank (Bank 2, 40 tiles), matching State.
    {
        QByteArray patched = baseline_bytes;
        write_u16_le(patched, kMap1Offset + 0 * 2, 35U); // Valid in Bank 2 (40 tiles)
        write_u16_le(patched, kMap1Offset + 1 * 2, 100U); // Exceeds Bank 2 -> clamps to 39
        const qsizetype room_pos = patched.indexOf(QByteArrayLiteral("ROOM"), kMap1Offset);
        QVERIFY(room_pos > 0);
        patched[room_pos + 8 + 1] = '\x00';
        const qsizetype mbnk_pos = patched.indexOf(QByteArrayLiteral("MBNK"), kMap1Offset);
        QVERIFY(mbnk_pos > 0);
        // MBNK payload: [0]=version(1), [1..2]=count(2), [3]=map0_bank(0), [4]=map1_bank(1->200).
        patched[mbnk_pos + 8 + 4] = static_cast<char>(200U);

        QBuffer buffer(&patched);
        State loaded;
        const vchar64::Result<vchar64::ImportReport> load_res = StateImport::loadVChar64(loaded, buffer);
        QVERIFY2(load_res.isOk(), qPrintable(load_res.isOk() ? QString() : load_res.error().detail));
        QCOMPARE(load_res.value().warnings.size(), 1);
        QCOMPARE(loaded.mapBankIndex(1), 2);
        QCOMPARE(loaded.mapAt(1)[0U], uint16_t { 35U });
        QCOMPARE(loaded.mapAt(1)[1U], uint16_t { 39U });
        assert_state_cell_parity(loaded);
    }

    // 4. RBNK chunk present WITHOUT BNKS (single-bank project): clamps cleanly against
    //    Bank 0's tile limit (10) with the single-bank warning and no crash.
    {
        State single_bank;
        single_bank.setCharacterMode(State::CHARACTER_MODE_HIRES);
        single_bank.setTileProperties(State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 10 });
        single_bank.setMapSize(QSize(4, 2));
        single_bank.mapClear(0);
        const QString single_path = temp_dir.filePath(QStringLiteral("rbnk_no_bnks.vchar64proj"));
        QVERIFY(StateExport::saveVChar64(single_bank, single_path).isOk());

        QFile single_file(single_path);
        QVERIFY(single_file.open(QIODevice::ReadOnly));
        QByteArray raw = single_file.readAll();
        single_file.close();

        // Set kV6FlagHasMetadataChunks on ext_header.reserved[4], corrupt map
        // cell 0 to 42 (> 9), and append a valid RBNK chunk referencing bank 1.
        constexpr qsizetype kV6FlagsOffset = static_cast<qsizetype>(
            sizeof(StateImport::VChar64Header)
            + offsetof(StateImport::VChar64V5ExtHeader, reserved)
            + 4U);
        raw[kV6FlagsOffset] = static_cast<char>(
            static_cast<uint8_t>(raw[kV6FlagsOffset]) | StateImport::kV6FlagHasMetadataChunks);
        constexpr qsizetype kSingleMapOffset = 32 + 16 + 2048 + 10 + 10;
        QCOMPARE(static_cast<uint8_t>(raw[kSingleMapOffset]), uint8_t { 0U });
        raw[kSingleMapOffset] = static_cast<char>(42U);

        QByteArray rbnk_payload(10, '\x00');
        rbnk_payload[0] = '\x01';
        qToLittleEndian<quint32>(1U, reinterpret_cast<uchar*>(rbnk_payload.data() + 1));
        qToLittleEndian<quint16>(0U, reinterpret_cast<uchar*>(rbnk_payload.data() + 5));
        qToLittleEndian<quint16>(0U, reinterpret_cast<uchar*>(rbnk_payload.data() + 7));
        rbnk_payload[9] = '\x01';
        QByteArray chunk_hdr(8, '\0');
        std::memcpy(chunk_hdr.data(), "RBNK", 4);
        qToLittleEndian<quint32>(
            static_cast<quint32>(rbnk_payload.size()),
            reinterpret_cast<uchar*>(chunk_hdr.data() + 4));
        raw.append(chunk_hdr);
        raw.append(rbnk_payload);

        QBuffer buffer(&raw);
        State loaded;
        const vchar64::Result<vchar64::ImportReport> load_res = StateImport::loadVChar64(loaded, buffer);
        QVERIFY2(load_res.isOk(), qPrintable(load_res.isOk() ? QString() : load_res.error().detail));
        QCOMPARE(load_res.value().warnings.size(), 1);
        QVERIFY(load_res.value().warnings[0].contains(QStringLiteral("exceeding tile count 10")));
        QCOMPARE(loaded.mapAt(0)[0U], uint16_t { 9U });
        assert_state_cell_parity(loaded);
    }
}

QTEST_GUILESS_MAIN(StateImportTest)
#include "tst_stateimport.moc"
