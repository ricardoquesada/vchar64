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

// Headless QTEST_GUILESS_MAIN suite for vchar64::FontKerningTable, optical
// silhouette kerning across all five VIC-II modes and UBSan clamp boundaries,
// sample-text tile mapping, adaptive binary serialization, State and undo
// lifecycle hooks, all five AssetOptimizer stages, v6 "KERN" persistence,
// and RAW/PRG/ASM/C kerning exporters.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <vector>

#include <QBuffer>
#include <QByteArray>
#include <QChar>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QObject>
#include <QSignalSpy>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>

#include "core/assetoptimizer.h"
#include "core/fontkerning.h"
#include "core/result.h"
#include "state.h"
#include "stateexport.h"
#include "stateimport.h"
#include "test_helpers.h"

namespace {

using ::vchar64::test::FindC17Compiler;
using ::vchar64::test::ReadWholeFile;
using ::vchar64::test::VerifyC17SyntaxWithHostCompiler;

// Sets a single 1bpp display pixel `(pixel_x, pixel_y)` inside a `tile_width_chars x tile_height_chars`
// glyph laid out contiguously starting at `base_char_index` inside `charset`.
void PlotOneBppTilePixel(
    State::CharsetBuffer& charset,
    int base_char_index,
    int tile_width_chars,
    int pixel_x,
    int pixel_y) noexcept
{
    const int sub_x = pixel_x / 8;
    const int sub_y = pixel_y / 8;
    const int local_x = pixel_x % 8;
    const int local_y = pixel_y % 8;
    const int char_index = base_char_index + sub_y * tile_width_chars + sub_x;
    const size_t byte_offset = static_cast<size_t>(char_index) * 8U + static_cast<size_t>(local_y);
    if (byte_offset < charset.size()) {
        charset[byte_offset] = static_cast<uint8_t>(
            charset[byte_offset] | (0x80U >> static_cast<unsigned int>(local_x)));
    }
}

// Sets a 2bpp multicolor pixel pair (`pair_bits in 1..3`) covering display columns
// `[multicolor_pixel_x * 2, multicolor_pixel_x * 2 + 1]` at row `pixel_y` inside a contiguous tile block.
void PlotTwoBppTilePixel(
    State::CharsetBuffer& charset,
    int base_char_index,
    int tile_width_chars,
    int multicolor_pixel_x,
    int pixel_y,
    uint8_t pair_bits) noexcept
{
    const int sub_x = multicolor_pixel_x / 4;
    const int sub_y = pixel_y / 8;
    const int local_multicolor_x = multicolor_pixel_x % 4;
    const int local_y = pixel_y % 8;
    const int char_index = base_char_index + sub_y * tile_width_chars + sub_x;
    const size_t byte_offset = static_cast<size_t>(char_index) * 8U + static_cast<size_t>(local_y);
    if (byte_offset < charset.size()) {
        const unsigned int shift = static_cast<unsigned int>(6 - local_multicolor_x * 2);
        const uint8_t mask = static_cast<uint8_t>(0x03U << shift);
        charset[byte_offset] = static_cast<uint8_t>(
            (charset[byte_offset] & ~mask)
            | ((static_cast<unsigned int>(pair_bits) & 0x03U) << shift));
    }
}

// Stamps a filled 1bpp axis-aligned rectangle `[min_x..max_x] x [min_y..max_y]` inclusive.
void FillOneBppRect(
    State::CharsetBuffer& charset,
    int base_char_index,
    int tile_width_chars,
    int min_x,
    int min_y,
    int max_x,
    int max_y) noexcept
{
    for (int y = min_y; y <= max_y; ++y) {
        for (int x = min_x; x <= max_x; ++x) {
            PlotOneBppTilePixel(charset, base_char_index, tile_width_chars, x, y);
        }
    }
}

// Builds a deterministic contiguous Arbitrary tile table where tile `t` owns
// `tile_width_chars * tile_height_chars` sequential chars starting at `t * tile_area`.
[[nodiscard]] std::vector<uint16_t> BuildContiguousTileTable(
    int tile_count,
    int tile_width_chars,
    int tile_height_chars)
{
    const int tile_area = tile_width_chars * tile_height_chars;
    std::vector<uint16_t> tile_table(static_cast<size_t>(tile_count * tile_area), uint16_t { 0U });
    for (int i = 0; i < tile_count * tile_area; ++i) {
        tile_table[static_cast<size_t>(i)] = static_cast<uint16_t>(i);
    }
    return tile_table;
}

// Writes an 8-byte glyph pattern directly into `charset` at `char_index`.
void WriteCharGlyph(
    State::CharsetBuffer& charset,
    int char_index,
    const State::CharGlyph& glyph) noexcept
{
    const size_t offset = static_cast<size_t>(char_index) * 8U;
    if (offset + 8U <= charset.size()) {
        std::copy_n(glyph.data(), 8U, charset.data() + offset);
    }
}

// Creates an Arbitrary `1x1` Hi-Res state with `tile_count` distinct non-zero glyphs.
void SetupDistinctArbitraryOneByOneState(State& state, int tile_count)
{
    State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(256);
    std::vector<uint16_t> tile_table(static_cast<size_t>(tile_count), uint16_t { 0U });
    for (int tile_index = 0; tile_index < tile_count; ++tile_index) {
        const uint8_t pattern = static_cast<uint8_t>(0x10U + static_cast<unsigned int>(tile_index));
        State::CharGlyph glyph { pattern, pattern, pattern, pattern, pattern, pattern, pattern, pattern };
        WriteCharGlyph(charset, tile_index, glyph);
        tile_table[static_cast<size_t>(tile_index)] = static_cast<uint16_t>(tile_index);
    }
    State::TileProperties tile_properties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, tile_count };
    State::MapBuffer map_buffer(16U, uint16_t { 0U });
    for (int i = 0; i < std::min(tile_count, 16); ++i) {
        map_buffer[static_cast<size_t>(i)] = static_cast<uint16_t>(i);
    }
    const bool assigned = state.assignImportedBuffers(
        charset,
        State::makeDefaultTileColorsBuffer(),
        QSize(4, 4),
        { map_buffer },
        { },
        tile_properties,
        tile_table,
        State::CHARACTER_MODE_HIRES);
    QVERIFY(assigned);
}

// Wraps `payload` in a v6 trailing FourCC metadata chunk frame (`4B FourCC + u32 LE len + payload`).
[[nodiscard]] QByteArray BuildMetadataChunkFrame(const char fourcc[4], const QByteArray& payload)
{
    QByteArray frame;
    frame.reserve(8 + payload.size());
    frame.append(fourcc, 4);
    std::array<uint8_t, 4> length_bytes { };
    qToLittleEndian<quint32>(static_cast<quint32>(payload.size()), length_bytes.data());
    frame.append(reinterpret_cast<const char*>(length_bytes.data()), 4);
    frame.append(payload);
    return frame;
}

// Constructs a raw "KERN" payload with caller-specified header fields so tests can
// inject valid, malformed, or surrogate-bearing payloads directly.
[[nodiscard]] QByteArray BuildRawKernPayload(
    uint8_t chunk_version,
    uint8_t flags,
    uint8_t tracking_pixels,
    uint16_t address_kerning,
    uint16_t declared_glyph_count,
    uint16_t declared_pair_count,
    const std::vector<vchar64::GlyphSpacingMetric>& glyphs,
    const std::vector<vchar64::KerningPair>& pairs)
{
    const size_t total_bytes = 10U + glyphs.size() * 8U + pairs.size() * 6U;
    QByteArray payload(static_cast<qsizetype>(total_bytes), '\0');
    uchar* const destination = reinterpret_cast<uchar*>(payload.data());

    destination[0] = chunk_version;
    destination[1] = flags;
    destination[2] = tracking_pixels;
    destination[3] = 0U;
    qToLittleEndian<quint16>(address_kerning, destination + 4);
    qToLittleEndian<quint16>(declared_glyph_count, destination + 6);
    qToLittleEndian<quint16>(declared_pair_count, destination + 8);

    size_t offset = 10U;
    for (const vchar64::GlyphSpacingMetric& glyph : glyphs) {
        qToLittleEndian<quint16>(static_cast<quint16>(glyph.leftMargin), destination + offset);
        qToLittleEndian<quint16>(glyph.advanceWidth, destination + offset + 2U);
        qToLittleEndian<quint32>(static_cast<quint32>(glyph.codePoint), destination + offset + 4U);
        offset += 8U;
    }
    for (const vchar64::KerningPair& pair : pairs) {
        qToLittleEndian<quint16>(pair.leftTile, destination + offset);
        qToLittleEndian<quint16>(pair.rightTile, destination + offset + 2U);
        qToLittleEndian<quint16>(static_cast<quint16>(pair.deltaPx), destination + offset + 4U);
        offset += 6U;
    }
    return payload;
}

// Parses every `.byte` and `.word` directive in 6502 assembly output into raw little-endian bytes.
[[nodiscard]] std::vector<uint8_t> ParseAsmDirectivesToBytes(const QString& asm_text, bool* out_ok)
{
    std::vector<uint8_t> bytes;
    *out_ok = true;

    const QStringList lines = asm_text.split(QLatin1Char('\n'));
    for (const QString& raw_line : lines) {
        const qsizetype comment_pos = raw_line.indexOf(QLatin1Char(';'));
        const QString line = (comment_pos >= 0 ? raw_line.left(comment_pos) : raw_line).trimmed();
        if (line.isEmpty()) {
            continue;
        }
        bool is_byte = false;
        bool is_word = false;
        QString operand_list;
        if (line.startsWith(QStringLiteral(".byte "))) {
            is_byte = true;
            operand_list = line.mid(6).trimmed();
        } else if (line.startsWith(QStringLiteral(".word "))) {
            is_word = true;
            operand_list = line.mid(6).trimmed();
        } else {
            continue;
        }

        const QStringList tokens = operand_list.split(QLatin1Char(','));
        for (const QString& raw_token : tokens) {
            const QString token = raw_token.trimmed();
            if (!token.startsWith(QLatin1Char('$'))) {
                *out_ok = false;
                return { };
            }
            const QString hex_digits = token.mid(1);
            bool parsed_ok = false;
            const uint parsed_value = hex_digits.toUInt(&parsed_ok, 16);
            if (!parsed_ok) {
                *out_ok = false;
                return { };
            }
            if (is_byte) {
                if (hex_digits.size() != 2 || parsed_value > 0xFFU) {
                    *out_ok = false;
                    return { };
                }
                bytes.push_back(static_cast<uint8_t>(parsed_value));
            } else if (is_word) {
                if (hex_digits.size() != 4 || parsed_value > 0xFFFFU) {
                    *out_ok = false;
                    return { };
                }
                bytes.push_back(static_cast<uint8_t>(parsed_value & 0xFFU));
                bytes.push_back(static_cast<uint8_t>((parsed_value >> 8U) & 0xFFU));
            }
        }
    }
    return bytes;
}

} // namespace

class TestFontKerning : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void testFontKerningTableInvariantsAndMutations();
    void testOpticalContourAllFiveVicModesAndEdgeCases();
    void testMapSampleTextToTiles();
    void testStateCommandsLifecycleAndAssetOptimizerAllFiveStages();
    void testVChar64V6KernChunkRoundTripAndHardening();
    void testKerningExportersAllFourLayoutsAndFailFastErrors();
    void testOpticalKerningMixedPerCharDefMulticolorSubCells();
    void testOpticalKerningEightPxBitmapAndCharCellModes();
    void testMapSampleTextRespectsCustomKeyMaps();
};

void TestFontKerning::initTestCase()
{
    QVERIFY(QCoreApplication::instance() != nullptr);
    QVERIFY(qobject_cast<QGuiApplication*>(QCoreApplication::instance()) == nullptr);
}

void TestFontKerning::testFontKerningTableInvariantsAndMutations()
{
    // 1. isEmpty() semantics.
    {
        vchar64::FontKerningTable table;
        QVERIFY(table.isEmpty());

        table.enabled = true;
        QVERIFY(table.isEmpty());

        table.glyphs.push_back(vchar64::GlyphSpacingMetric { 0, 8U, U'A' });
        QVERIFY(!table.isEmpty());
        QVERIFY(table.pairs.empty());
    }

    // 2. normalize() contract: disabled / non-positive tileCount, truncate/pad, clamp, UTF-32 sanitization, pair canonicalization.
    {
        vchar64::FontKerningTable disabled;
        disabled.enabled = false;
        disabled.defaultTrackingPx = 200U;
        disabled.glyphs.push_back(vchar64::GlyphSpacingMetric { 1, 8U, U'A' });
        disabled.pairs.push_back(vchar64::KerningPair { 0U, 0U, -2 });
        disabled.normalize(4, 16);
        QVERIFY(!disabled.enabled);
        QVERIFY(disabled.isEmpty());
        QVERIFY(disabled.glyphs.empty());
        QVERIFY(disabled.pairs.empty());
        QCOMPARE(disabled.defaultTrackingPx, static_cast<uint8_t>(vchar64::FontKerningTable::kMaxTrackingPx));

        for (const int bad_count : { 0, -4 }) {
            vchar64::FontKerningTable bad;
            bad.enabled = true;
            bad.glyphs.push_back(vchar64::GlyphSpacingMetric { 0, 8U, U'A' });
            bad.pairs.push_back(vchar64::KerningPair { 0U, 0U, -1 });
            bad.normalize(bad_count, 8);
            QVERIFY(!bad.enabled);
            QVERIFY(bad.glyphs.empty());
            QVERIFY(bad.pairs.empty());
        }

        // Pad up from 2 -> 6 glyphs, clamp values, sanitize UTF-32 scalars, canonicalize pairs.
        vchar64::FontKerningTable table;
        table.enabled = true;
        table.defaultTrackingPx = 99U;
        table.glyphs = {
            vchar64::GlyphSpacingMetric { -500, 999U, U'A' },
            vchar64::GlyphSpacingMetric { 500, 12U, U'\u00E9' },
        };
        table.normalize(6, 700);
        QCOMPARE(table.defaultTrackingPx, uint8_t { 64U });
        QCOMPARE(table.glyphs.size(), size_t { 6U });
        QCOMPARE(table.glyphs[0], (vchar64::GlyphSpacingMetric { -256, 512U, U'A' }));
        QCOMPARE(table.glyphs[1], (vchar64::GlyphSpacingMetric { 256, 12U, U'\u00E9' }));
        for (size_t i = 2U; i < 6U; ++i) {
            QCOMPARE(table.glyphs[i], (vchar64::GlyphSpacingMetric { 0, 512U, 0U }));
        }

        // UTF-32 scalar preservation & invalid surrogate / >0x10FFFF sanitization.
        table.glyphs[0].codePoint = 0U;
        table.glyphs[1].codePoint = U'\U0001F600';
        table.glyphs[2].codePoint = 0x10FFFFU;
        table.glyphs[3].codePoint = 0xD800U;
        table.glyphs[4].codePoint = 0xDBFFU;
        table.glyphs[5].codePoint = 0xDFFFU;
        table.glyphs.push_back(vchar64::GlyphSpacingMetric { 0, 8U, 0x110000U });
        table.glyphs.push_back(vchar64::GlyphSpacingMetric { 0, 8U, 0xFFFFFFFFU });
        table.pairs = {
            vchar64::KerningPair { 2U, 1U, -400 },
            vchar64::KerningPair { 0U, 1U, 0 },
            vchar64::KerningPair { 7U, 1U, -3 },
            vchar64::KerningPair { 1U, 2U, 400 },
            vchar64::KerningPair { 1U, 2U, -5 },
            vchar64::KerningPair { 0U, 9U, -2 },
        };
        table.normalize(8, 16);
        QCOMPARE(table.glyphs[0].codePoint, char32_t { 0U });
        QCOMPARE(table.glyphs[1].codePoint, char32_t { U'\U0001F600' });
        QCOMPARE(table.glyphs[2].codePoint, char32_t { 0x10FFFFU });
        QCOMPARE(table.glyphs[3].codePoint, char32_t { 0U });
        QCOMPARE(table.glyphs[4].codePoint, char32_t { 0U });
        QCOMPARE(table.glyphs[5].codePoint, char32_t { 0U });
        QCOMPARE(table.glyphs[6].codePoint, char32_t { 0U });
        QCOMPARE(table.glyphs[7].codePoint, char32_t { 0U });

        // Truncate 8 -> 4: drops (7, 1) and keeps sorted deduplicated pairs.
        table.normalize(4, 16);
        QCOMPARE(table.glyphs.size(), size_t { 4U });
        QCOMPARE(table.pairs.size(), size_t { 2U });
        QCOMPARE(table.pairs[0], (vchar64::KerningPair { 1U, 2U, 256 }));
        QCOMPARE(table.pairs[1], (vchar64::KerningPair { 2U, 1U, -256 }));

        // Cap pairs at kMaxPairs in normalize().
        vchar64::FontKerningTable capped;
        capped.enabled = true;
        capped.glyphs.assign(257U, vchar64::GlyphSpacingMetric { 0, 8U, 0U });
        capped.pairs.reserve(65600U);
        for (uint16_t left = 0U; left < 257U && capped.pairs.size() < 65600U; ++left) {
            for (uint16_t right = 0U; right < 257U && capped.pairs.size() < 65600U; ++right) {
                capped.pairs.push_back(vchar64::KerningPair { left, right, -1 });
            }
        }
        capped.normalize(257, 8);
        QCOMPARE(capped.pairs.size(), static_cast<size_t>(vchar64::FontKerningTable::kMaxPairs));
    }

    // 3. pairDelta(), setPairDelta(), kMaxPairs cap, findTileForCodePoint().
    {
        vchar64::FontKerningTable table;
        // Disabled no-ops.
        table.setPairDelta(0U, 1U, -4);
        QVERIFY(table.pairs.empty());
        QCOMPARE(table.pairDelta(0U, 1U), int16_t { 0 });
        QCOMPARE(table.findTileForCodePoint(U'A'), -1);

        table.enabled = true;
        table.glyphs = {
            vchar64::GlyphSpacingMetric { 1, 10U, U'A' },
            vchar64::GlyphSpacingMetric { 2, 12U, U'V' },
            vchar64::GlyphSpacingMetric { 0, 6U, 0U },
        };
        table.setPairDelta(1U, 0U, -300);
        table.setPairDelta(0U, 1U, -4);
        table.setPairDelta(0U, 2U, 300);
        table.setPairDelta(3U, 0U, -2); // Out of range: no-op.
        table.setPairDelta(0U, 3U, -2); // Out of range: no-op.
        QCOMPARE(table.pairs.size(), size_t { 3U });
        QCOMPARE(table.pairs[0], (vchar64::KerningPair { 0U, 1U, -4 }));
        QCOMPARE(table.pairs[1], (vchar64::KerningPair { 0U, 2U, 256 }));
        QCOMPARE(table.pairs[2], (vchar64::KerningPair { 1U, 0U, -256 }));

        // Update existing and erase on 0.
        table.setPairDelta(0U, 1U, -6);
        QCOMPARE(table.pairDelta(0U, 1U), int16_t { -6 });
        QCOMPARE(table.pairDelta(2U, 0U), int16_t { 0 });
        table.setPairDelta(0U, 2U, 0);
        QCOMPARE(table.pairs.size(), size_t { 2U });
        QCOMPARE(table.pairDelta(0U, 2U), int16_t { 0 });

        QCOMPARE(table.findTileForCodePoint(U'A'), 0);
        QCOMPARE(table.findTileForCodePoint(U'V'), 1);
        QCOMPARE(table.findTileForCodePoint(0U), -1);
        QCOMPARE(table.findTileForCodePoint(U'Z'), -1);

        // kMaxPairs (65,535) cap enforcement on setPairDelta().
        vchar64::FontKerningTable full;
        full.enabled = true;
        full.glyphs.assign(257U, vchar64::GlyphSpacingMetric { 0, 8U, 0U });
        full.pairs.reserve(static_cast<size_t>(vchar64::FontKerningTable::kMaxPairs));
        for (uint16_t left = 0U; left < 257U && full.pairs.size() < 65535U; ++left) {
            for (uint16_t right = 0U; right < 257U && full.pairs.size() < 65535U; ++right) {
                full.pairs.push_back(vchar64::KerningPair { left, right, -2 });
            }
        }
        QCOMPARE(full.pairs.size(), size_t { 65535U });
        // 65,536th distinct non-zero pair is ignored.
        full.setPairDelta(256U, 256U, -5);
        QCOMPARE(full.pairs.size(), size_t { 65535U });
        QCOMPARE(full.pairDelta(256U, 256U), int16_t { 0 });
        // Updating existing pair succeeds in place.
        full.setPairDelta(0U, 0U, -9);
        QCOMPARE(full.pairs.size(), size_t { 65535U });
        QCOMPARE(full.pairDelta(0U, 0U), int16_t { -9 });
        // Setting existing pair to 0 erases it.
        full.setPairDelta(0U, 0U, 0);
        QCOMPARE(full.pairs.size(), size_t { 65534U });
        QCOMPARE(full.pairDelta(0U, 0U), int16_t { 0 });
    }

    // 4. onTileInserted() and onTileRemoved() at 0, middle, and tail, plus disabled no-ops.
    {
        vchar64::FontKerningTable disabled;
        disabled.onTileInserted(0, vchar64::GlyphSpacingMetric { 0, 8U, 0U }, 1);
        disabled.onTileRemoved(0, 1);
        QVERIFY(disabled.isEmpty());

        vchar64::FontKerningTable table;
        table.enabled = true;
        table.glyphs = {
            vchar64::GlyphSpacingMetric { 1, 10U, U'A' },
            vchar64::GlyphSpacingMetric { 2, 11U, U'B' },
            vchar64::GlyphSpacingMetric { 3, 12U, U'C' },
        };
        table.setPairDelta(0U, 1U, -2);
        table.setPairDelta(0U, 2U, -3);
        table.setPairDelta(1U, 2U, -4);

        // Insert at 0 -> old 0,1,2 become 1,2,3.
        table.onTileInserted(0, vchar64::GlyphSpacingMetric { 0, 8U, U'0' }, 4);
        QCOMPARE(table.glyphs.size(), size_t { 4U });
        QCOMPARE(table.glyphs[0].codePoint, char32_t { U'0' });
        QCOMPARE(table.pairDelta(1U, 2U), int16_t { -2 });
        QCOMPARE(table.pairDelta(1U, 3U), int16_t { -3 });
        QCOMPARE(table.pairDelta(2U, 3U), int16_t { -4 });

        // Insert at middle (index 2) -> old 2,3 become 3,4.
        table.onTileInserted(2, vchar64::GlyphSpacingMetric { 0, 9U, U'M' }, 5);
        QCOMPARE(table.glyphs[2].codePoint, char32_t { U'M' });
        QCOMPARE(table.pairDelta(1U, 3U), int16_t { -2 });
        QCOMPARE(table.pairDelta(1U, 4U), int16_t { -3 });
        QCOMPARE(table.pairDelta(3U, 4U), int16_t { -4 });

        // Insert at tail (index 5) -> existing pairs unchanged.
        table.onTileInserted(5, vchar64::GlyphSpacingMetric { 0, 7U, U'Z' }, 6);
        QCOMPARE(table.glyphs[5].codePoint, char32_t { U'Z' });
        QCOMPARE(table.pairs.size(), size_t { 3U });
        QCOMPARE(table.pairDelta(1U, 3U), int16_t { -2 });
        QCOMPARE(table.pairDelta(1U, 4U), int16_t { -3 });
        QCOMPARE(table.pairDelta(3U, 4U), int16_t { -4 });

        // Remove tail (index 5).
        table.onTileRemoved(5, 5);
        QCOMPARE(table.glyphs.size(), size_t { 5U });
        QCOMPARE(table.pairs.size(), size_t { 3U });

        // Remove middle (index 3 = 'B') -> drops (1,3) and (3,4); keeps (1,4) -> (1,3).
        table.onTileRemoved(3, 4);
        QCOMPARE(table.glyphs.size(), size_t { 4U });
        QCOMPARE(table.pairs.size(), size_t { 1U });
        QCOMPARE(table.pairDelta(1U, 3U), int16_t { -3 });

        // Remove index 0 -> (1,3) becomes (0,2).
        table.onTileRemoved(0, 3);
        QCOMPARE(table.glyphs.size(), size_t { 3U });
        QCOMPARE(table.pairs.size(), size_t { 1U });
        QCOMPARE(table.pairDelta(0U, 2U), int16_t { -3 });
        QCOMPARE(table.glyphs[0].codePoint, char32_t { U'A' });
        QCOMPARE(table.glyphs[2].codePoint, char32_t { U'C' });

        // Out-of-range remove_index (-1 and glyphs.size()) must NOT drop tile 0 pairs or shift indices.
        const vchar64::FontKerningTable before_oob_remove = table;
        table.onTileRemoved(-1, static_cast<int>(table.glyphs.size()));
        QCOMPARE(table, before_oob_remove);
        table.onTileRemoved(static_cast<int>(table.glyphs.size()), static_cast<int>(table.glyphs.size()));
        QCOMPARE(table, before_oob_remove);
    }

    // 5. remapTilesFromSurvivors(): non-monotonic permutation, dropped duplicates, -1 sentinels.
    {
        vchar64::FontKerningTable table;
        table.enabled = true;
        table.glyphs = {
            vchar64::GlyphSpacingMetric { 1, 10U, U'A' },
            vchar64::GlyphSpacingMetric { 2, 11U, U'B' },
            vchar64::GlyphSpacingMetric { 3, 12U, U'C' },
            vchar64::GlyphSpacingMetric { 4, 13U, U'D' },
        };
        table.setPairDelta(0U, 3U, -2);
        table.setPairDelta(1U, 2U, -5);
        table.setPairDelta(3U, 0U, -7);

        // Non-monotonic permutation: new[0]=3, new[1]=1, new[2]=0, new[3]=2.
        table.remapTilesFromSurvivors({ 3, 1, 0, 2 }, 4, 16);
        QCOMPARE(table.glyphs[0].codePoint, char32_t { U'D' });
        QCOMPARE(table.glyphs[1].codePoint, char32_t { U'B' });
        QCOMPARE(table.glyphs[2].codePoint, char32_t { U'A' });
        QCOMPARE(table.glyphs[3].codePoint, char32_t { U'C' });
        QVERIFY(std::is_sorted(
            table.pairs.cbegin(),
            table.pairs.cend(),
            [](const vchar64::KerningPair& lhs, const vchar64::KerningPair& rhs) {
                return (lhs.leftTile != rhs.leftTile) ? (lhs.leftTile < rhs.leftTile) : (lhs.rightTile < rhs.rightTile);
            }));
        QCOMPARE(table.pairDelta(0U, 2U), int16_t { -7 }); // old (3, 0)
        QCOMPARE(table.pairDelta(1U, 3U), int16_t { -5 }); // old (1, 2)
        QCOMPARE(table.pairDelta(2U, 0U), int16_t { -2 }); // old (0, 3)

        // Dropped duplicate exclusion + -1 sentinel default metric.
        vchar64::FontKerningTable dedup;
        dedup.enabled = true;
        dedup.glyphs = {
            vchar64::GlyphSpacingMetric { 1, 9U, U'S' },
            vchar64::GlyphSpacingMetric { 5, 20U, U'X' }, // Dropped duplicate.
            vchar64::GlyphSpacingMetric { 2, 10U, U'T' },
        };
        dedup.setPairDelta(0U, 2U, -3);
        dedup.setPairDelta(1U, 2U, -9); // Must be dropped, not collide with survivor 0.
        dedup.remapTilesFromSurvivors({ 0, 2, -1 }, 3, 24);
        QCOMPARE(dedup.glyphs[0], (vchar64::GlyphSpacingMetric { 1, 9U, U'S' }));
        QCOMPARE(dedup.glyphs[1], (vchar64::GlyphSpacingMetric { 2, 10U, U'T' }));
        QCOMPARE(dedup.glyphs[2], (vchar64::GlyphSpacingMetric { 0, 24U, 0U }));
        QCOMPARE(dedup.pairs.size(), size_t { 1U });
        QCOMPARE(dedup.pairDelta(0U, 1U), int16_t { -3 });
    }

    // 6. serializeKerningBinary() adaptive widths across all 4 layouts + filenameFixSuffix("-kerning").
    {
        // Invalid/disabled inputs produce empty vector.
        vchar64::FontKerningTable disabled;
        QVERIFY(vchar64::serializeKerningBinary(disabled, 1, 1).empty());
        disabled.enabled = true;
        QVERIFY(vchar64::serializeKerningBinary(disabled, 1, 1).empty());
        disabled.glyphs.push_back(vchar64::GlyphSpacingMetric { 0, 8U, U'A' });
        QVERIFY(vchar64::serializeKerningBinary(disabled, 0, 1).empty());
        QVERIFY(vchar64::serializeKerningBinary(disabled, 33, 1).empty());

        // Layout (0, 0): 8-bit indices & 8-bit metrics, boundary values (-128, 127, 255).
        vchar64::FontKerningTable table_8_8;
        table_8_8.enabled = true;
        table_8_8.defaultTrackingPx = 2U;
        table_8_8.glyphs.assign(256U, vchar64::GlyphSpacingMetric { 0, 255U, 0U });
        table_8_8.glyphs[0].leftMargin = -128;
        table_8_8.glyphs[1].leftMargin = 127;
        table_8_8.setPairDelta(0U, 1U, -6);
        const std::vector<uint8_t> binary_8_8 = vchar64::serializeKerningBinary(table_8_8, 4, 4);
        QCOMPARE(binary_8_8.size(), size_t { 8U + 2U * 256U + 3U });
        QCOMPARE(qFromLittleEndian<quint16>(binary_8_8.data()), quint16 { 256U });
        QCOMPARE(qFromLittleEndian<quint16>(binary_8_8.data() + 2), quint16 { 1U });
        QCOMPARE(binary_8_8[4], uint8_t { 0x00U });
        QCOMPARE(binary_8_8[5], uint8_t { 2U });
        QCOMPARE(binary_8_8[6], uint8_t { 4U });
        QCOMPARE(binary_8_8[7], uint8_t { 4U });
        QCOMPARE(binary_8_8[8], uint8_t { 0x80U }); // -128 two's complement
        QCOMPARE(binary_8_8[9], uint8_t { 0x7FU }); // +127
        QCOMPARE(binary_8_8[binary_8_8.size() - 1U], uint8_t { 0xFAU }); // -6 two's complement

        // Layout (0, 1): 8-bit indices, 16-bit metrics triggered by each boundary value.
        static constexpr std::array<std::pair<int, int>, 5> kMetricPromotionTriggers = { {
            { -129, 0 }, // leftMargin < -128
            { 128, 0 }, // leftMargin > 127
            { 0, 256 }, // advanceWidth > 255
            { 0, -129 }, // deltaPx < -128
            { 0, 128 }, // deltaPx > 127
        } };
        for (const auto& [left_margin_trigger, secondary_trigger] : kMetricPromotionTriggers) {
            vchar64::FontKerningTable probe;
            probe.enabled = true;
            probe.glyphs.assign(4U, vchar64::GlyphSpacingMetric { 0, 16U, 0U });
            if (left_margin_trigger != 0) {
                probe.glyphs[0].leftMargin = static_cast<int16_t>(left_margin_trigger);
            } else if (secondary_trigger == 256) {
                probe.glyphs[0].advanceWidth = 256U;
            } else {
                probe.setPairDelta(0U, 1U, static_cast<int16_t>(secondary_trigger));
            }
            const std::vector<uint8_t> raw_probe = vchar64::serializeKerningBinary(probe, 4, 4);
            QCOMPARE(raw_probe[4], uint8_t { 0x02U });
        }

        vchar64::FontKerningTable table_8_16 = table_8_8;
        table_8_16.setPairDelta(0U, 1U, -200);
        const std::vector<uint8_t> binary_8_16 = vchar64::serializeKerningBinary(table_8_16, 4, 4);
        QCOMPARE(binary_8_16.size(), size_t { 8U + 4U * 256U + 4U });
        QCOMPARE(binary_8_16[4], uint8_t { 0x02U });
        QCOMPARE(
            static_cast<int16_t>(qFromLittleEndian<quint16>(binary_8_16.data() + binary_8_16.size() - 2U)),
            int16_t { -200 });

        // Layout (1, 0): 16-bit indices (N = 257), 8-bit metrics.
        vchar64::FontKerningTable table_16_8;
        table_16_8.enabled = true;
        table_16_8.glyphs.assign(257U, vchar64::GlyphSpacingMetric { 0, 10U, 0U });
        table_16_8.setPairDelta(256U, 0U, -4);
        const std::vector<uint8_t> binary_16_8 = vchar64::serializeKerningBinary(table_16_8, 2, 2);
        QCOMPARE(binary_16_8.size(), size_t { 8U + 2U * 257U + 5U });
        QCOMPARE(binary_16_8[4], uint8_t { 0x01U });
        QCOMPARE(qFromLittleEndian<quint16>(binary_16_8.data() + binary_16_8.size() - 5U), quint16 { 256U });
        QCOMPARE(binary_16_8[binary_16_8.size() - 1U], uint8_t { 0xFCU }); // -4

        // Layout (1, 1): 16-bit indices (N = 257), 16-bit metrics (leftMargin = -150, delta = -200).
        vchar64::FontKerningTable table_16_16 = table_16_8;
        table_16_16.glyphs[0].leftMargin = -150;
        table_16_16.setPairDelta(256U, 1U, -200);
        const std::vector<uint8_t> binary_16_16 = vchar64::serializeKerningBinary(table_16_16, 32, 32);
        QCOMPARE(binary_16_16.size(), size_t { 8U + 4U * 257U + 6U * 2U });
        QCOMPARE(binary_16_16[4], uint8_t { 0x03U });
        QCOMPARE(static_cast<int16_t>(qFromLittleEndian<quint16>(binary_16_16.data() + 8U)), int16_t { -150 });

        // filenameFixSuffix("-kerning") and suffix replacement.
        QCOMPARE(
            State::filenameFixSuffix(QStringLiteral("font.bin"), State::EXPORT_FEATURE_KERNING),
            QStringLiteral("font-kerning.bin"));
        QCOMPARE(
            State::filenameFixSuffix(QStringLiteral("font-kerning.bin"), State::EXPORT_FEATURE_CHARSET),
            QStringLiteral("font-charset.bin"));
        QCOMPARE(
            State::filenameFixSuffix(QStringLiteral("font-screen-colors01.bin"), State::EXPORT_FEATURE_KERNING),
            QStringLiteral("font-kerning.bin"));
    }
}

void TestFontKerning::testOpticalContourAllFiveVicModesAndEdgeCases()
{
    // 1. Hi-Res 4x4 (32x32 px) concrete "AVITo '." fixture.
    {
        State state;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(256);
        constexpr int kTileCount = 8;
        constexpr int kTileWidthChars = 4;
        constexpr int kTileHeightChars = 4;
        constexpr int kTileArea = kTileWidthChars * kTileHeightChars;

        // Tile 0: 'A' (minX = 3, maxX = 28 -> inkWidth = 26, smooth diagonal right slope).
        for (int y = 0; y < 32; ++y) {
            const int right_x = 13 + (y * 15) / 31;
            FillOneBppRect(charset, 0 * kTileArea, kTileWidthChars, 3, y, right_x, y);
        }

        // Tile 1: 'V' (minX = 3, maxX = 28 -> inkWidth = 26, smooth diagonal left slope).
        for (int y = 0; y < 32; ++y) {
            const int left_x = 3 + (y * 15) / 31;
            FillOneBppRect(charset, 1 * kTileArea, kTileWidthChars, left_x, y, 28, y);
        }

        // Tile 2: 'I' (minX = 13, maxX = 18 -> inkWidth = 6, full height vertical bar).
        FillOneBppRect(charset, 2 * kTileArea, kTileWidthChars, 13, 0, 18, 31);

        // Tile 3: 'T' (minX = 2, maxX = 29 -> inkWidth = 28; crossbar y = 0..3, stem y = 4..31 x = 13..18).
        FillOneBppRect(charset, 3 * kTileArea, kTileWidthChars, 2, 0, 29, 3);
        FillOneBppRect(charset, 3 * kTileArea, kTileWidthChars, 13, 4, 18, 31);

        // Tile 4: 'o' (minX = 7, maxX = 24 -> inkWidth = 18; lowercase body y = 12..31).
        FillOneBppRect(charset, 4 * kTileArea, kTileWidthChars, 7, 12, 24, 31);

        // Tile 5: ' ' (blank Space).

        // Tile 6: '\'' (minX = 0, maxX = 3 -> tests column x == 0 vs -1 sentinel; y = 0..5).
        FillOneBppRect(charset, 6 * kTileArea, kTileWidthChars, 0, 0, 3, 5);

        // Tile 7: '.' (minX = 0, maxX = 3; bottom-only y = 26..31; vertical gap from '\'' is 20 > V=2).
        FillOneBppRect(charset, 7 * kTileArea, kTileWidthChars, 0, 26, 3, 31);

        const State::TileProperties tile_properties { QSize(kTileWidthChars, kTileHeightChars), 1, State::TILE_LAYOUT_ARBITRARY, kTileCount };
        QVERIFY(state.assignImportedBuffers(
            charset,
            State::makeDefaultTileColorsBuffer(),
            QSize(4, 2),
            { State::MapBuffer(8U, uint16_t { 0U }) },
            { },
            tile_properties,
            BuildContiguousTileTable(kTileCount, kTileWidthChars, kTileHeightChars),
            State::CHARACTER_MODE_HIRES));

        const std::vector<char32_t> labels = { U'A', U'V', U'I', U'T', U'o', U' ', U'\'', 0xD800U };
        vchar64::OpticalKerningOptions options;
        options.trackingPx = 2;
        const vchar64::OpticalKerningResult result = vchar64::computeOpticalFontKerning(state, options, &labels);
        QVERIFY(!result.pairSearchTruncated);
        QVERIFY(!result.pairCountTruncated);
        QVERIFY(result.table.enabled);
        QCOMPARE(result.table.defaultTrackingPx, uint8_t { 2U });
        QCOMPARE(result.table.glyphs.size(), size_t { 8U });

        // Exact leftMargin and advanceWidth checks.
        QCOMPARE(result.table.glyphs[0], (vchar64::GlyphSpacingMetric { 3, 28U, U'A' }));
        QCOMPARE(result.table.glyphs[1], (vchar64::GlyphSpacingMetric { 3, 28U, U'V' }));
        QCOMPARE(result.table.glyphs[2], (vchar64::GlyphSpacingMetric { 13, 8U, U'I' }));
        QCOMPARE(result.table.glyphs[3], (vchar64::GlyphSpacingMetric { 2, 30U, U'T' }));
        QCOMPARE(result.table.glyphs[4], (vchar64::GlyphSpacingMetric { 7, 20U, U'o' }));
        QCOMPARE(result.table.glyphs[6], (vchar64::GlyphSpacingMetric { 0, 6U, U'\'' }));
        // Invalid surrogate label sanitized to 0.
        QCOMPARE(result.table.glyphs[7], (vchar64::GlyphSpacingMetric { 0, 6U, 0U }));
        QVERIFY(result.table.glyphs[2].advanceWidth < result.table.glyphs[0].advanceWidth);

        // Blank Space: non-blank ink widths sorted = { 4, 4, 6, 18, 26, 26, 28 } -> median = 18 -> qRound(0.35 * 18) = 6.
        QCOMPARE(result.table.glyphs[5].leftMargin, int16_t { 0 });
        QCOMPARE(result.table.glyphs[5].advanceWidth, uint16_t { 6U });
        QCOMPARE(result.table.glyphs[5].codePoint, char32_t { U' ' });

        // Exact analytical check for 'A' + 'V' with V = clamp(32 / 16, 1, 3) = 2:
        int expected_av_tightest = -1000;
        for (int y = 0; y < 32; ++y) {
            const int dilated_y = std::min(31, y + 2);
            const int dilated_right_a = (13 + (dilated_y * 15) / 31) - 3;
            const int left_v = (3 + (y * 15) / 31) - 3;
            expected_av_tightest = std::max(expected_av_tightest, dilated_right_a + 1 + 2 - left_v);
        }
        const int16_t expected_av_delta = static_cast<int16_t>(expected_av_tightest - 28);
        QVERIFY(expected_av_delta < 0);
        QCOMPARE(result.table.pairDelta(0U, 1U), expected_av_delta);

        // Exact 'T' + 'o':
        // 'T' crossbar ends at y = 3, dilated_right_T(y >= 6) = 16 (18 - 2).
        // 'o' starts at y = 12 with left_o(12..31) = 0 -> tightest_x = 16 + 1 + 2 - 0 = 19 -> delta = 19 - 30 = -11!
        QCOMPARE(result.table.pairDelta(3U, 4U), int16_t { -11 });

        // 'T' + '.' punctuation tucking: dilated_right_T(26..31) = 16, left_dot = 0 -> req = 19 -> delta = -11.
        // maxTuck = (28 * 2) / 3 = 18; advance_T + delta = 30 - 11 = 19 >= max(1, 2).
        QCOMPARE(result.table.pairDelta(3U, 7U), int16_t { -11 });

        // Non-overhanging pairs ('V' + 'I' and 'I' + 'T') yield delta == 0 and are omitted from sparse pairs.
        QCOMPARE(result.table.pairDelta(1U, 2U), int16_t { 0 });
        QCOMPARE(result.table.pairDelta(2U, 3U), int16_t { 0 });
        // Non-overlap vertical guard: '\'' (y=0..5) + '.' (y=26..31) -> zero overlap -> delta == 0 (omitted).
        QCOMPARE(result.table.pairDelta(6U, 7U), int16_t { 0 });

        // minAbsDeltaPx pruning check: prunes smaller pairs while keeping larger |delta| pairs.
        vchar64::OpticalKerningOptions prune_options;
        prune_options.trackingPx = 2;
        prune_options.minAbsDeltaPx = std::abs(static_cast<int>(expected_av_delta)) + 1;
        const vchar64::OpticalKerningResult pruned_result = vchar64::computeOpticalFontKerning(state, prune_options);
        QCOMPARE(pruned_result.table.pairDelta(0U, 1U), int16_t { 0 });
        if (std::abs(static_cast<int>(expected_av_delta)) + 1 <= 11) {
            QCOMPARE(pruned_result.table.pairDelta(3U, 4U), int16_t { -11 });
        }

        // computePairs = false: identical per-glyph metrics (including blank tiles and labels)
        // with empty pairs and zero truncation flags.
        vchar64::OpticalKerningOptions no_pairs_options = options;
        no_pairs_options.computePairs = false;
        const vchar64::OpticalKerningResult no_pairs_result = vchar64::computeOpticalFontKerning(
            state,
            no_pairs_options,
            &labels);
        QVERIFY(no_pairs_result.table.enabled);
        QCOMPARE(no_pairs_result.table.defaultTrackingPx, result.table.defaultTrackingPx);
        QCOMPARE(no_pairs_result.table.glyphs, result.table.glyphs);
        QVERIFY(no_pairs_result.table.pairs.empty());
        QVERIFY(!no_pairs_result.pairSearchTruncated);
        QVERIFY(!no_pairs_result.pairCountTruncated);
    }

    // 2. Text Multicolor (CHARACTER_MODE_MULTICOLOR) with mixed PER_TILE Color RAM 0..7 (Hi-Res) vs 8..15 (MC).
    {
        State state;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(256);
        constexpr int kTileWidthChars = 2;
        constexpr int kTileHeightChars = 2;
        constexpr int kTileArea = kTileWidthChars * kTileHeightChars;

        // Tile 0 (Hi-Res, color 1): 'T'-like overhang on right: top y=0..3 x=0..11, stem y=4..15 x=0..3 (ink=12).
        FillOneBppRect(charset, 0 * kTileArea, kTileWidthChars, 0, 0, 11, 3);
        FillOneBppRect(charset, 0 * kTileArea, kTileWidthChars, 0, 4, 3, 15);

        // Tile 1 (MC, color 9): lower-half body y=8..15, mc_x=1..5 -> display x=2..11 (leftMargin=2, ink=10).
        for (int y = 8; y < 16; ++y) {
            for (int multicolor_x = 1; multicolor_x <= 5; ++multicolor_x) {
                PlotTwoBppTilePixel(charset, 1 * kTileArea, kTileWidthChars, multicolor_x, y, 0x01U);
            }
        }

        // Tile 2 (MC, color 10): 'T'-like overhang in MC: top y=0..3 mc_x=0..5 (x=0..11), stem y=4..15 mc_x=0..1 (x=0..3).
        for (int y = 0; y < 4; ++y) {
            for (int multicolor_x = 0; multicolor_x <= 5; ++multicolor_x) {
                PlotTwoBppTilePixel(charset, 2 * kTileArea, kTileWidthChars, multicolor_x, y, 0x02U);
            }
        }
        for (int y = 4; y < 16; ++y) {
            PlotTwoBppTilePixel(charset, 2 * kTileArea, kTileWidthChars, 0, y, 0x03U);
            PlotTwoBppTilePixel(charset, 2 * kTileArea, kTileWidthChars, 1, y, 0x03U);
        }

        // Tile 3 (Hi-Res, color 2): lower-half body y=8..15 x=1..7 (leftMargin=1, ink=7).
        FillOneBppRect(charset, 3 * kTileArea, kTileWidthChars, 1, 8, 7, 15);

        // Tile 4 (Hi-Res, color 3): 'T'-like overhang with odd ink=11 (x=0..10 crossbar, x=0..3 stem)
        // so Hi-Res + Hi-Res pair (4, 3) produces a genuinely odd delta (-7 px, step = 1).
        FillOneBppRect(charset, 4 * kTileArea, kTileWidthChars, 0, 0, 10, 3);
        FillOneBppRect(charset, 4 * kTileArea, kTileWidthChars, 0, 4, 3, 15);

        State::TileColorsBuffer colors = State::makeDefaultTileColorsBuffer();
        colors[0] = 1U; // Hi-Res
        colors[1] = 9U; // Multicolor
        colors[2] = 10U; // Multicolor
        colors[3] = 2U; // Hi-Res
        colors[4] = 3U; // Hi-Res

        const State::TileProperties tile_properties { QSize(kTileWidthChars, kTileHeightChars), 1, State::TILE_LAYOUT_ARBITRARY, 5 };
        QVERIFY(state.assignImportedBuffers(
            charset,
            colors,
            QSize(5, 1),
            { State::MapBuffer { 0U, 1U, 2U, 3U, 4U } },
            { },
            tile_properties,
            BuildContiguousTileTable(5, kTileWidthChars, kTileHeightChars),
            State::CHARACTER_MODE_MULTICOLOR));
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

        QVERIFY(!state.shouldBeDisplayedInMulticolor2(0));
        QVERIFY(state.shouldBeDisplayedInMulticolor2(1));
        QVERIFY(state.shouldBeDisplayedInMulticolor2(2));
        QVERIFY(!state.shouldBeDisplayedInMulticolor2(3));
        QVERIFY(!state.shouldBeDisplayedInMulticolor2(4));

        vchar64::OpticalKerningOptions options;
        options.trackingPx = 1; // Odd tracking: Hi-Res gets 1, MC rounds up to 2.
        const vchar64::OpticalKerningResult result = vchar64::computeOpticalFontKerning(state, options);

        // Tile 0 (Hi-Res): ink=12 + 1 = 13.
        QCOMPARE(result.table.glyphs[0].advanceWidth, uint16_t { 13U });
        // Tile 1 (MC): leftMargin=2, ink=10 + 2 = 12.
        QCOMPARE(result.table.glyphs[1].leftMargin, int16_t { 2 });
        QCOMPARE(result.table.glyphs[1].advanceWidth, uint16_t { 12U });
        // Tile 2 (MC): ink=12 + 2 = 14.
        QCOMPARE(result.table.glyphs[2].advanceWidth, uint16_t { 14U });
        // Tile 3 (Hi-Res): leftMargin=1, ink=7 + 1 = 8.
        QCOMPARE(result.table.glyphs[3].leftMargin, int16_t { 1 });
        QCOMPARE(result.table.glyphs[3].advanceWidth, uint16_t { 8U });
        // Tile 4 (Hi-Res): ink=11 + 1 = 12.
        QCOMPARE(result.table.glyphs[4].advanceWidth, uint16_t { 12U });

        // Hi-Res + Hi-Res (4, 3): dilated_right_4(8..15)=3, left_3=0 -> req=3+1+1-0=5 -> delta=5-12=-7 (genuinely odd, step=1!).
        const int16_t hires_odd_delta = result.table.pairDelta(4U, 3U);
        QCOMPARE(hires_odd_delta, int16_t { -7 });
        QVERIFY((hires_odd_delta % 2) != 0);
        // Hi-Res + Hi-Res (0, 3): dilated_right_0(8..15)=3, left_3=0 -> req=3+1+1-0=5 -> delta=5-13=-8 (max_tuck=8).
        QCOMPARE(result.table.pairDelta(0U, 3U), int16_t { -8 });
        // Mixed Hi-Res + MC (0, 1): pair_mc=true -> pair_tracking=2, step=2 -> req=3+1+2-0=6 -> raw=6-13=-7 -> snap toward zero -> -6!
        QCOMPARE(result.table.pairDelta(0U, 1U), int16_t { -6 });
        QCOMPARE(result.table.pairDelta(0U, 1U) % 2, 0);
        // MC + MC (2, 1) and MC + Hi-Res (2, 3): even deltas.
        QVERIFY(result.table.pairDelta(2U, 1U) < 0);
        QCOMPARE(result.table.pairDelta(2U, 1U) % 2, 0);
        QVERIFY(result.table.pairDelta(2U, 3U) < 0);
        QCOMPARE(result.table.pairDelta(2U, 3U) % 2, 0);
    }

    // 3. Extended Color Mode (CHARACTER_MODE_EXTENDED_COLOR): effectiveCharIndex (& 0x3F).
    {
        State state;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(256);
        // Physical slot 1: 'T' top crossbar + narrow stem (8x8).
        WriteCharGlyph(charset, 1, State::CharGlyph { 0xFFU, 0xFFU, 0x18U, 0x18U, 0x18U, 0x18U, 0x18U, 0x18U });
        // Physical slot 2: bottom-only dot (y=5..7, x=0..2).
        WriteCharGlyph(charset, 2, State::CharGlyph { 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0xE0U, 0xE0U, 0xE0U });
        // Fill banks 1..3 (slots 65, 130, 193) with completely different garbage patterns.
        WriteCharGlyph(charset, 65, State::CharGlyph { 0x01U, 0x01U, 0x01U, 0x01U, 0x01U, 0x01U, 0x01U, 0x01U });
        WriteCharGlyph(charset, 130, State::CharGlyph { 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU });
        WriteCharGlyph(charset, 193, State::CharGlyph { 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U });

        const State::TileProperties tile_properties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 5 };
        // Tiles: 0 -> char 1 (bank 0), 1 -> char 2 (bank 0), 2 -> char 65 (bank 1 -> phys 1),
        //        3 -> char 130 (bank 2 -> phys 2), 4 -> char 193 (bank 3 -> phys 1).
        const std::vector<uint16_t> tile_table { 1U, 2U, 65U, 130U, 193U };
        QVERIFY(state.assignImportedBuffers(
            charset,
            State::makeDefaultTileColorsBuffer(),
            QSize(5, 1),
            { State::MapBuffer { 0U, 1U, 2U, 3U, 4U } },
            { },
            tile_properties,
            tile_table,
            State::CHARACTER_MODE_EXTENDED_COLOR));

        const vchar64::OpticalKerningResult result = vchar64::computeOpticalFontKerning(state);
        QCOMPARE(result.table.glyphs[2], result.table.glyphs[0]);
        QCOMPARE(result.table.glyphs[4], result.table.glyphs[0]);
        QCOMPARE(result.table.glyphs[3], result.table.glyphs[1]);
        QVERIFY(result.table.pairDelta(0U, 1U) < 0);
        QCOMPARE(result.table.pairDelta(2U, 3U), result.table.pairDelta(0U, 1U));
        QCOMPARE(result.table.pairDelta(4U, 3U), result.table.pairDelta(0U, 1U));
    }

    // 4. Bitmap Hi-Res and Bitmap Multicolor (32x32 huge tiles with > 256 active chars).
    {
        for (const State::CharacterMode bitmap_mode : {
                 State::CHARACTER_MODE_BITMAP_HIRES,
                 State::CHARACTER_MODE_BITMAP_MULTICOLOR }) {
            State state;
            // 2 tiles of 32x32 chars = 2,048 chars (well above 256).
            State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(2048);
            if (bitmap_mode == State::CHARACTER_MODE_BITMAP_HIRES) {
                // Tile 0: x = 10..249 (leftMargin = 10, inkWidth = 240).
                FillOneBppRect(charset, 0, 32, 10, 0, 249, 7);
                FillOneBppRect(charset, 0, 32, 10, 8, 29, 255);
                // Tile 1: y = 100..200, x = 20..99 (leftMargin = 20, inkWidth = 80).
                FillOneBppRect(charset, 1024, 32, 20, 100, 99, 200);
            } else {
                // Bitmap Multicolor: tile 0 mc_x = 5..124 -> display x = 10..249 (inkWidth = 240).
                for (int y = 0; y < 8; ++y) {
                    for (int multicolor_x = 5; multicolor_x <= 124; ++multicolor_x) {
                        PlotTwoBppTilePixel(charset, 0, 32, multicolor_x, y, 0x01U);
                    }
                }
                for (int y = 8; y < 256; ++y) {
                    for (int multicolor_x = 5; multicolor_x <= 14; ++multicolor_x) {
                        PlotTwoBppTilePixel(charset, 0, 32, multicolor_x, y, 0x02U);
                    }
                }
                for (int y = 100; y <= 200; ++y) {
                    for (int multicolor_x = 10; multicolor_x <= 49; ++multicolor_x) {
                        PlotTwoBppTilePixel(charset, 1024, 32, multicolor_x, y, 0x03U);
                    }
                }
            }
            // Use Color RAM < 8 to verify Bitmap Multicolor still decodes as multicolor unconditionally.
            State::TileColorsBuffer colors = State::makeDefaultTileColorsBuffer(State::kMaxBitmapTiles);
            colors[0] = 1U;
            colors[1] = 2U;

            const State::TileProperties tile_properties { QSize(32, 32), 1, State::TILE_LAYOUT_ARBITRARY, 2 };
            QVERIFY(state.assignImportedBuffers(
                charset,
                colors,
                QSize(2, 1),
                { State::MapBuffer { 0U, 1U } },
                { },
                tile_properties,
                BuildContiguousTileTable(2, 32, 32),
                bitmap_mode));
            state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

            vchar64::OpticalKerningOptions options;
            options.trackingPx = 1;
            const vchar64::OpticalKerningResult result = vchar64::computeOpticalFontKerning(state, options);
            QCOMPARE(result.table.glyphs.size(), size_t { 2U });
            QCOMPARE(result.table.glyphs[0].leftMargin, int16_t { 10 });
            QCOMPARE(result.table.glyphs[1].leftMargin, int16_t { 20 });
            if (bitmap_mode == State::CHARACTER_MODE_BITMAP_MULTICOLOR) {
                QVERIFY(state.shouldBeDisplayedInMulticolor2(0));
                QCOMPARE(result.table.glyphs[0].advanceWidth, uint16_t { 242U }); // 240 + rounded-up 2
                QCOMPARE(result.table.pairDelta(0U, 1U) % 2, 0);
            } else {
                QCOMPARE(result.table.glyphs[0].advanceWidth, uint16_t { 241U });
            }
            QVERIFY(result.table.pairDelta(0U, 1U) < 0);
            QVERIFY(result.table.glyphs[0].advanceWidth <= static_cast<uint16_t>(vchar64::FontKerningTable::kMaxAdvancePx));
        }
    }

    // 5. Formulaic overflow guard (getTileCharIndex() < 0 skipped cleanly).
    {
        State state;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(256);
        // Tile 0 sub-cell (0,0) = char 0, (1,0) = char 128, (0,1) = char 256 (overflow -> -1), (1,1) = char 384 (-1).
        WriteCharGlyph(charset, 0, State::CharGlyph { 0x3CU, 0x3CU, 0x3CU, 0x3CU, 0x3CU, 0x3CU, 0x3CU, 0x3CU }); // x = 2..5
        WriteCharGlyph(charset, 128, State::CharGlyph { 0xC0U, 0xC0U, 0xC0U, 0xC0U, 0xC0U, 0xC0U, 0xC0U, 0xC0U }); // sub_x=1 -> x = 8..9
        const State::TileProperties tile_properties { QSize(2, 2), 128, State::TILE_LAYOUT_FORMULA, 0 };
        QVERIFY(state.assignImportedBuffers(
            charset,
            State::makeDefaultTileColorsBuffer(),
            QSize(4, 4),
            { State::MapBuffer(16U, uint16_t { 0U }) },
            { },
            tile_properties,
            { },
            State::CHARACTER_MODE_HIRES));
        QCOMPARE(state.getTileCharIndex(0, 0, 1), -1);
        QCOMPARE(state.getTileCharIndex(0, 1, 1), -1);

        const vchar64::OpticalKerningResult result = vchar64::computeOpticalFontKerning(state);
        QCOMPARE(result.table.glyphs[0].leftMargin, int16_t { 2 });
        // ink spans x = 2..9 -> inkWidth = 8 + tracking 1 = 9.
        QCOMPARE(result.table.glyphs[0].advanceWidth, uint16_t { 9U });
    }

    // 6. All-blank font fallback (Hi-Res and Multicolor).
    {
        for (const State::CharacterMode mode : {
                 State::CHARACTER_MODE_HIRES,
                 State::CHARACTER_MODE_MULTICOLOR }) {
            State state;
            const State::TileProperties tile_properties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 4 };
            QVERIFY(state.assignImportedBuffers(
                State::makeDefaultCharsetBuffer(256),
                State::makeDefaultTileColorsBuffer(),
                QSize(2, 2),
                { State::MapBuffer(4U, uint16_t { 0U }) },
                { },
                tile_properties,
                BuildContiguousTileTable(4, 2, 2),
                mode));
            state.setPenColorDirect(State::PEN_FOREGROUND, 11U);

            vchar64::OpticalKerningOptions options;
            options.trackingPx = 1;
            const vchar64::OpticalKerningResult result = vchar64::computeOpticalFontKerning(state, options);
            QCOMPARE(result.table.glyphs.size(), size_t { 4U });
            QVERIFY(result.table.pairs.empty());
            for (const vchar64::GlyphSpacingMetric& glyph : result.table.glyphs) {
                QCOMPARE(glyph.leftMargin, int16_t { 0 });
                QCOMPARE(glyph.advanceWidth, uint16_t { 8U }); // tilePixelWidth(16) / 2 = 8 (already even)
            }
        }
    }

    // 7. UBSan std::clamp Hazard Regression Tests (Trap #1 & Trap #2).
    {
        // Trap #1: 1x1 (tilePixelWidth == 8) blank tile with trackingPx == 64 and 999 (Hi-Res & MC).
        for (const State::CharacterMode mode : {
                 State::CHARACTER_MODE_HIRES,
                 State::CHARACTER_MODE_MULTICOLOR }) {
            State state;
            const State::TileProperties tile_properties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 2 };
            QVERIFY(state.assignImportedBuffers(
                State::makeDefaultCharsetBuffer(256),
                State::makeDefaultTileColorsBuffer(),
                QSize(2, 1),
                { State::MapBuffer { 0U, 1U } },
                { },
                tile_properties,
                BuildContiguousTileTable(2, 1, 1),
                mode));
            state.setPenColorDirect(State::PEN_FOREGROUND, 11U);

            for (const int extreme_tracking : { 64, 999 }) {
                vchar64::OpticalKerningOptions options;
                options.trackingPx = extreme_tracking;
                const vchar64::OpticalKerningResult result = vchar64::computeOpticalFontKerning(state, options);
                QCOMPARE(result.table.defaultTrackingPx, uint8_t { 64U });
                QCOMPARE(result.table.glyphs[0].advanceWidth, uint16_t { 8U });
                QCOMPARE(result.table.glyphs[1].advanceWidth, uint16_t { 8U });
            }
        }

        // Trap #2: Text Multicolor PER_TILE, tracking = 0, Tile 0 is 1px Hi-Res (advance_A = 1),
        // Tile 1 is MC overhanging (pair_mc = true, step = 2, min_advance = 2 -> min_advance - advance_A = +1 > 0).
        State mixed_state;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(256);
        WriteCharGlyph(charset, 0, State::CharGlyph { 0x80U, 0x80U, 0x80U, 0x80U, 0x80U, 0x80U, 0x80U, 0x80U }); // 1px wide at x=0
        WriteCharGlyph(charset, 1, State::CharGlyph { 0xFCU, 0xFCU, 0x0CU, 0x0CU, 0x0CU, 0x0CU, 0x0CU, 0x0CU });
        State::TileColorsBuffer colors = State::makeDefaultTileColorsBuffer();
        colors[0] = 1U; // Hi-Res
        colors[1] = 9U; // Multicolor
        const State::TileProperties tile_properties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 2 };
        QVERIFY(mixed_state.assignImportedBuffers(
            charset,
            colors,
            QSize(2, 1),
            { State::MapBuffer { 0U, 1U } },
            { },
            tile_properties,
            BuildContiguousTileTable(2, 1, 1),
            State::CHARACTER_MODE_MULTICOLOR));
        mixed_state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);

        vchar64::OpticalKerningOptions options;
        options.trackingPx = 0;
        const vchar64::OpticalKerningResult result = vchar64::computeOpticalFontKerning(mixed_state, options);
        QCOMPARE(result.table.glyphs[0].advanceWidth, uint16_t { 1U });
        QCOMPARE(result.table.pairDelta(0U, 1U), int16_t { 0 });
    }

    // 8. Complexity caps: kMaxOpticalPairGlyphs = 256 and kMaxPairs = 65,535 truncation determinism.
    {
        // 8a. 300 non-blank overhanging tiles -> glyphs.size() == 300, pairSearchTruncated == true,
        // tiles 256..299 get accurate per-glyph metrics, zero pairs reference >= 256.
        State state_300;
        State::CharsetBuffer charset_300 = State::makeDefaultCharsetBuffer(300);
        static constexpr State::CharGlyph kDiagonalGlyph { 0x03U, 0x0CU, 0x30U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x00U };
        for (int tile_index = 0; tile_index < 300; ++tile_index) {
            WriteCharGlyph(charset_300, tile_index, kDiagonalGlyph);
        }
        // Make tile 299 narrower (x = 4..6 -> leftMargin = 4, inkWidth = 3) to verify metrics beyond 256.
        WriteCharGlyph(charset_300, 299, State::CharGlyph { 0x0EU, 0x0EU, 0x0EU, 0x0EU, 0x00U, 0x00U, 0x00U, 0x00U });
        const State::TileProperties tile_properties_300 { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 300 };
        QVERIFY(state_300.assignImportedBuffers(
            charset_300,
            State::makeDefaultTileColorsBuffer(State::kMaxBitmapTiles),
            QSize(2, 1),
            { State::MapBuffer { 0U, 299U } },
            { },
            tile_properties_300,
            BuildContiguousTileTable(300, 1, 1),
            State::CHARACTER_MODE_BITMAP_HIRES));

        vchar64::OpticalKerningOptions options;
        options.trackingPx = 0;
        const vchar64::OpticalKerningResult result_300 = vchar64::computeOpticalFontKerning(state_300, options);
        QCOMPARE(result_300.table.glyphs.size(), size_t { 300U });
        QVERIFY(result_300.pairSearchTruncated);
        QCOMPARE(result_300.table.glyphs[299].leftMargin, int16_t { 4 });
        QCOMPARE(result_300.table.glyphs[299].advanceWidth, uint16_t { 3U });
        for (const vchar64::KerningPair& pair : result_300.table.pairs) {
            QVERIFY(pair.leftTile < 256U);
            QVERIFY(pair.rightTile < 256U);
        }

        // computePairs = false on > 256 non-blank tiles skips pair pool completely without truncation.
        vchar64::OpticalKerningOptions no_pairs_options = options;
        no_pairs_options.computePairs = false;
        const vchar64::OpticalKerningResult result_300_no_pairs = vchar64::computeOpticalFontKerning(
            state_300,
            no_pairs_options);
        QCOMPARE(result_300_no_pairs.table.glyphs, result_300.table.glyphs);
        QVERIFY(result_300_no_pairs.table.pairs.empty());
        QVERIFY(!result_300_no_pairs.pairSearchTruncated);
        QVERIFY(!result_300_no_pairs.pairCountTruncated);

        // 8b. 256 non-blank + 44 blank tiles (300 total) -> pairSearchTruncated == false.
        State state_256_with_blank;
        State::CharsetBuffer charset_256_with_blank = State::makeDefaultCharsetBuffer(300);
        for (int tile_index = 0; tile_index < 256; ++tile_index) {
            WriteCharGlyph(charset_256_with_blank, tile_index, kDiagonalGlyph);
        }
        QVERIFY(state_256_with_blank.assignImportedBuffers(
            charset_256_with_blank,
            State::makeDefaultTileColorsBuffer(State::kMaxBitmapTiles),
            QSize(2, 1),
            { State::MapBuffer { 0U, 255U } },
            { },
            tile_properties_300,
            BuildContiguousTileTable(300, 1, 1),
            State::CHARACTER_MODE_BITMAP_HIRES));
        const vchar64::OpticalKerningResult result_256_with_blank = vchar64::computeOpticalFontKerning(state_256_with_blank, options);
        QVERIFY(!result_256_with_blank.pairSearchTruncated);

        // 8c. kMaxPairs = 65,535 truncation determinism:
        // All 256 tiles produce 65,536 negative pairs; tile 0 has extra y=6 bar (x=1..6),
        // two rows clear of the diagonal so (0, j)/(j, 0) stay at delta = -4 while pair (0, 0)
        // yields delta = -2. Thus (0, 0) MUST be the exact single dropped entry!
        State state_cap;
        State::CharsetBuffer charset_cap = State::makeDefaultCharsetBuffer(256);
        for (int tile_index = 0; tile_index < 256; ++tile_index) {
            WriteCharGlyph(charset_cap, tile_index, kDiagonalGlyph);
        }
        static constexpr State::CharGlyph kWeakerSelfGlyph { 0x03U, 0x0CU, 0x30U, 0xC0U, 0x00U, 0x00U, 0x7EU, 0x00U };
        WriteCharGlyph(charset_cap, 0, kWeakerSelfGlyph);
        const State::TileProperties tile_properties_256 { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 256 };
        QVERIFY(state_cap.assignImportedBuffers(
            charset_cap,
            State::makeDefaultTileColorsBuffer(State::kMaxBitmapTiles),
            QSize(2, 1),
            { State::MapBuffer { 0U, 255U } },
            { },
            tile_properties_256,
            BuildContiguousTileTable(256, 1, 1),
            State::CHARACTER_MODE_BITMAP_HIRES));

        const vchar64::OpticalKerningResult capped_result = vchar64::computeOpticalFontKerning(state_cap, options);
        QVERIFY(!capped_result.pairSearchTruncated);
        QVERIFY(capped_result.pairCountTruncated);
        QCOMPARE(capped_result.table.pairs.size(), size_t { 65535U });
        QCOMPARE(capped_result.table.pairDelta(0U, 0U), int16_t { 0 });
        QCOMPARE(capped_result.table.pairDelta(0U, 1U), int16_t { -4 });
        QCOMPARE(capped_result.table.pairDelta(255U, 255U), int16_t { -4 });

        // Verify strictly ascending canonical sort with zero duplicates.
        for (size_t i = 1U; i < capped_result.table.pairs.size(); ++i) {
            const vchar64::KerningPair& previous_pair = capped_result.table.pairs[i - 1U];
            const vchar64::KerningPair& current_pair = capped_result.table.pairs[i];
            QVERIFY(previous_pair.leftTile < current_pair.leftTile
                || (previous_pair.leftTile == current_pair.leftTile
                    && previous_pair.rightTile < current_pair.rightTile));
        }

        // Tie-break check: when all 65,536 pairs tie at delta = -4, highest key (255, 255) is dropped.
        QVERIFY(result_256_with_blank.pairCountTruncated);
        QCOMPARE(result_256_with_blank.table.pairs.size(), size_t { 65535U });
        QCOMPARE(result_256_with_blank.table.pairDelta(0U, 0U), int16_t { -4 });
        QCOMPARE(result_256_with_blank.table.pairDelta(255U, 255U), int16_t { 0 });
    }
}

void TestFontKerning::testMapSampleTextToTiles()
{
    // 1. Labeled FontKerningTable: exact match, non-BMP UCS-4, ASCII case-fold, unmapped skip, bounds filter.
    {
        State state;
        SetupDistinctArbitraryOneByOneState(state, 5);

        vchar64::FontKerningTable table;
        table.enabled = true;
        table.glyphs = {
            vchar64::GlyphSpacingMetric { 0, 8U, U'A' },
            vchar64::GlyphSpacingMetric { 0, 8U, U'V' },
            vchar64::GlyphSpacingMetric { 0, 8U, U'a' },
            vchar64::GlyphSpacingMetric { 0, 8U, U'\U0001F600' },
            vchar64::GlyphSpacingMetric { 0, 8U, U'!' },
            vchar64::GlyphSpacingMetric { 0, 8U, U'Z' }, // Index 5 >= state.maxTiles() (5) -> filtered out.
        };

        static constexpr std::array<char32_t, 7> kSampleCodePoints = {
            U'A',
            U'v',
            U'a',
            U'\U0001F600',
            U'?',
            U'Z',
            U'!',
        };
        const QString sample = QString::fromUcs4(kSampleCodePoints.data(), static_cast<qsizetype>(kSampleCodePoints.size()));
        const std::vector<uint16_t> mapped = vchar64::mapSampleTextToTiles(state, table, sample);
        // 'A'->0 (exact), 'v'->1 (case-fold to 'V'), 'a'->2 (exact beats case-fold),
        // U+1F600->3 (non-BMP), '?' skipped, 'Z'->5 filtered (>= 5), '!'->4.
        const std::vector<uint16_t> expected { 0U, 1U, 2U, 3U, 4U };
        QCOMPARE(mapped, expected);
    }

    // 2. Unlabeled / disabled fallback on KEYBOARD_MAPPING_C64.
    {
        State state;
        state.setKeyboardMappingDirect(State::KEYBOARD_MAPPING_C64);
        vchar64::FontKerningTable disabled;

        const std::vector<uint16_t> avatar = vchar64::mapSampleTextToTiles(state, disabled, QStringLiteral("AVATAR"));
        QCOMPARE(avatar, (std::vector<uint16_t> { 1U, 22U, 1U, 20U, 1U, 18U }));

        const std::vector<uint16_t> mixed = vchar64::mapSampleTextToTiles(state, disabled, QStringLiteral("az 09!"));
        QCOMPARE(mixed, (std::vector<uint16_t> { 1U, 26U, 32U, 48U, 57U, 33U }));
    }

    // 3. Unlabeled fallback on KEYBOARD_MAPPING_ATARI8.
    {
        State state;
        state.setKeyboardMappingDirect(State::KEYBOARD_MAPPING_ATARI8);
        vchar64::FontKerningTable unlabeled;
        unlabeled.enabled = true;
        unlabeled.glyphs.assign(256U, vchar64::GlyphSpacingMetric { 0, 8U, 0U });

        const std::vector<uint16_t> atari = vchar64::mapSampleTextToTiles(state, unlabeled, QStringLiteral(" A0"));
        QCOMPARE(atari, (std::vector<uint16_t> { 0U, 33U, 16U }));
    }

    // 4. Out-of-bounds filtering on 2x2 Formulaic (maxTiles == 64) and 10-tile Arbitrary states.
    {
        State formula_state;
        QVERIFY(formula_state.setTilePropertiesDirect(State::TileProperties { QSize(2, 2), 1 }));
        QCOMPARE(formula_state.maxTiles(), 64);
        formula_state.setKeyboardMappingDirect(State::KEYBOARD_MAPPING_C64);
        const std::vector<uint16_t> formula_mapped = vchar64::mapSampleTextToTiles(
            formula_state,
            vchar64::FontKerningTable { },
            QStringLiteral("AZ 09"));
        QCOMPARE(formula_mapped, (std::vector<uint16_t> { 1U, 26U, 32U, 48U, 57U }));

        State small_arbitrary_state;
        SetupDistinctArbitraryOneByOneState(small_arbitrary_state, 10);
        small_arbitrary_state.setKeyboardMappingDirect(State::KEYBOARD_MAPPING_C64);
        // 'A'=1 (<10), 'I'=9 (<10), 'J'=10 (filtered), ' '=32 (filtered), 'B'=2 (<10).
        const std::vector<uint16_t> arbitrary_mapped = vchar64::mapSampleTextToTiles(
            small_arbitrary_state,
            vchar64::FontKerningTable { },
            QStringLiteral("AIJ B"));
        QCOMPARE(arbitrary_mapped, (std::vector<uint16_t> { 1U, 9U, 2U }));
    }
}

void TestFontKerning::testStateCommandsLifecycleAndAssetOptimizerAllFiveStages()
{
    // 1. SetFontKerningCommand, no-op check, undo/redo, and Disable Kerning.
    {
        State state;
        SetupDistinctArbitraryOneByOneState(state, 4);
        state.clearUndoStack();

        QSignalSpy kerning_spy(&state, &State::fontKerningUpdated);
        QSignalSpy contents_spy(&state, &State::contentsChanged);

        vchar64::FontKerningTable table;
        table.enabled = true;
        table.defaultTrackingPx = 2U;
        table.glyphs = {
            vchar64::GlyphSpacingMetric { 1, 7U, U'A' },
            vchar64::GlyphSpacingMetric { 0, 6U, U'V' },
            vchar64::GlyphSpacingMetric { 2, 5U, U'I' },
            vchar64::GlyphSpacingMetric { 0, 8U, U'T' },
        };
        table.setPairDelta(0U, 1U, -3);

        state.setFontKerning(table);
        QCOMPARE(state.undoStack()->count(), 1);
        QCOMPARE(kerning_spy.count(), 1);
        QCOMPARE(contents_spy.count(), 1);
        QVERIFY(state.hasFontKerning());
        QCOMPARE(state.fontKerning(), table);

        // Equivalent unnormalized table (unsorted duplicate + out-of-range) normalizes identically -> strict no-op.
        vchar64::FontKerningTable unnormalized = table;
        unnormalized.pairs.push_back(vchar64::KerningPair { 0U, 1U, -9 });
        unnormalized.pairs.push_back(vchar64::KerningPair { 99U, 0U, -2 });
        state.setFontKerning(unnormalized);
        QCOMPARE(state.undoStack()->count(), 1);
        QCOMPARE(kerning_spy.count(), 1);

        // Undo / Redo round-trip.
        state.undo();
        QVERIFY(!state.hasFontKerning());
        QCOMPARE(kerning_spy.count(), 2);
        state.redo();
        QVERIFY(state.hasFontKerning());
        QCOMPARE(state.fontKerning(), table);
        QCOMPARE(kerning_spy.count(), 3);

        // Disable Kerning preserves ExportProperties in memory and round-trips on undo.
        State::ExportProperties export_properties = state.exportProperties();
        export_properties.features = static_cast<uint16_t>(State::EXPORT_FEATURE_CHARSET | State::EXPORT_FEATURE_KERNING);
        export_properties.addresses[5] = 0x5432U;
        state.setExportPropertiesDirect(export_properties);

        state.setFontKerning(vchar64::FontKerningTable { });
        QVERIFY(!state.hasFontKerning());
        QVERIFY(state.fontKerning().glyphs.empty());
        QVERIFY(state.fontKerning().pairs.empty());
        QCOMPARE(state.exportProperties(), export_properties);
        state.undo();
        QVERIFY(state.hasFontKerning());
        QCOMPARE(state.fontKerning(), table);
        QCOMPARE(state.exportProperties(), export_properties);
    }

    // 2. Tile lifecycle: tileAdd, tileDuplicate, tileDelete + lossless undo/redo.
    {
        State state;
        SetupDistinctArbitraryOneByOneState(state, 4);
        vchar64::FontKerningTable initial;
        initial.enabled = true;
        initial.glyphs = {
            vchar64::GlyphSpacingMetric { 1, 7U, U'A' },
            vchar64::GlyphSpacingMetric { 2, 6U, U'B' },
            vchar64::GlyphSpacingMetric { 3, 5U, U'C' },
            vchar64::GlyphSpacingMetric { 0, 8U, U'D' },
        };
        initial.setPairDelta(0U, 2U, -2);
        initial.setPairDelta(1U, 3U, -4);
        initial.setPairDelta(2U, 3U, -5);
        state.setFontKerningDirect(initial);
        state.clearUndoStack();

        QSignalSpy kerning_spy(&state, &State::fontKerningUpdated);

        // tileAdd() appends {0, 8, 0} at index 4.
        state.tileAdd();
        QCOMPARE(state.maxTiles(), 5);
        QCOMPARE(state.fontKerning().glyphs.size(), size_t { 5U });
        QCOMPARE(state.fontKerning().glyphs[4], (vchar64::GlyphSpacingMetric { 0, 8U, 0U }));
        QCOMPARE(state.fontKerning().pairDelta(1U, 3U), int16_t { -4 });
        QVERIFY(kerning_spy.count() >= 1);
        state.undo();
        QCOMPARE(state.fontKerning(), initial);
        state.redo();
        QCOMPARE(state.fontKerning().glyphs.size(), size_t { 5U });
        QCOMPARE(state.fontKerning().glyphs[4], (vchar64::GlyphSpacingMetric { 0, 8U, 0U }));
        state.undo();

        // tileDuplicate(1) inserts at index 2 copying tile 1's leftMargin/advanceWidth with codePoint = 0,
        // shifting pairs referencing >= 2 up by 1.
        state.tileDuplicate(1);
        QCOMPARE(state.maxTiles(), 5);
        QCOMPARE(state.fontKerning().glyphs[2], (vchar64::GlyphSpacingMetric { 2, 6U, 0U }));
        QCOMPARE(state.fontKerning().pairDelta(0U, 3U), int16_t { -2 });
        QCOMPARE(state.fontKerning().pairDelta(1U, 4U), int16_t { -4 });
        QCOMPARE(state.fontKerning().pairDelta(3U, 4U), int16_t { -5 });
        const vchar64::FontKerningTable after_duplicate = state.fontKerning();
        state.undo();
        QCOMPARE(state.fontKerning(), initial);
        state.redo();
        QCOMPARE(state.fontKerning(), after_duplicate);
        state.undo();

        // tileDelete(2) drops (0,2) & (2,3), shifts (1,3) -> (1,2), and undo() restores all deleted pairs losslessly!
        const qsizetype spy_count_before_delete = kerning_spy.count();
        state.tileDelete(2);
        QCOMPARE(state.maxTiles(), 3);
        QCOMPARE(state.fontKerning().pairs.size(), size_t { 1U });
        QCOMPARE(state.fontKerning().pairDelta(1U, 2U), int16_t { -4 });
        const vchar64::FontKerningTable after_delete = state.fontKerning();
        QVERIFY(kerning_spy.count() > spy_count_before_delete);
        state.undo();
        QCOMPARE(state.maxTiles(), 4);
        QCOMPARE(state.fontKerning(), initial);
        QVERIFY(kerning_spy.count() > spy_count_before_delete + 1);
        state.redo();
        QCOMPARE(state.maxTiles(), 3);
        QCOMPARE(state.fontKerning(), after_delete);
        state.undo();
        QCOMPARE(state.fontKerning(), initial);
    }

    // 3. setTileProperties / setTilePropertiesDirect & setCharacterMode (Bitmap 1,000 tiles -> Text <= 256 -> undo).
    {
        State state;
        vchar64::FontKerningTable table;
        table.enabled = true;
        table.glyphs.assign(256U, vchar64::GlyphSpacingMetric { 1, 7U, U'A' });
        table.setPairDelta(0U, 100U, -3);
        state.setFontKerningDirect(table);
        state.clearUndoStack();

        // Direct setTileProperties reducing 1x1 (256 tiles) -> 2x2 (64 tiles) truncates glyphs and drops (0, 100).
        QVERIFY(state.setTilePropertiesDirect(State::TileProperties { QSize(2, 2), 1 }));
        QCOMPARE(state.fontKerning().glyphs.size(), size_t { 64U });
        QVERIFY(state.fontKerning().pairs.empty());

        // Undoable setTileProperties: 2x2 (64 tiles) -> 4x4 (16 tiles) -> undo restores 64-tile kerning.
        vchar64::FontKerningTable table64;
        table64.enabled = true;
        table64.glyphs.assign(64U, vchar64::GlyphSpacingMetric { 2, 12U, U'B' });
        table64.setPairDelta(0U, 50U, -4);
        state.setFontKerningDirect(table64);
        state.clearUndoStack();

        QSignalSpy tile_properties_kerning_spy(&state, &State::fontKerningUpdated);
        state.setTileProperties(State::TileProperties { QSize(4, 4), 1 });
        QCOMPARE(state.fontKerning().glyphs.size(), size_t { 16U });
        QVERIFY(state.fontKerning().pairs.empty());
        QCOMPARE(tile_properties_kerning_spy.count(), 1);
        state.undo();
        QCOMPARE(state.fontKerning(), table64);
        QCOMPARE(tile_properties_kerning_spy.count(), 2);

        // Undoable setCharacterMode: Bitmap (1,000 tiles with pair on 800..900) -> Text Hi-Res (256 tiles) -> undo restores 1,000.
        State bitmap_state;
        const State::TileProperties bitmap_tile_properties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 };
        QVERIFY(bitmap_state.assignImportedBuffers(
            State::makeDefaultCharsetBuffer(1000),
            State::makeDefaultTileColorsBuffer(State::kMaxBitmapTiles),
            QSize(4, 4),
            { State::MapBuffer(16U, uint16_t { 0U }) },
            { },
            bitmap_tile_properties,
            { },
            State::CHARACTER_MODE_BITMAP_HIRES));
        QCOMPARE(bitmap_state.maxTiles(), 1000);

        vchar64::FontKerningTable bitmap_kerning;
        bitmap_kerning.enabled = true;
        bitmap_kerning.glyphs.assign(1000U, vchar64::GlyphSpacingMetric { 1, 7U, 0U });
        bitmap_kerning.setPairDelta(800U, 900U, -3);
        bitmap_state.setFontKerningDirect(bitmap_kerning);
        bitmap_state.clearUndoStack();

        QSignalSpy mode_kerning_spy(&bitmap_state, &State::fontKerningUpdated);
        bitmap_state.setCharacterMode(State::CHARACTER_MODE_HIRES);
        QCOMPARE(bitmap_state.maxTiles(), 256);
        QCOMPARE(bitmap_state.fontKerning().glyphs.size(), size_t { 256U });
        QCOMPARE(bitmap_state.fontKerning().pairDelta(800U, 900U), int16_t { 0 });
        QCOMPARE(mode_kerning_spy.count(), 1);

        bitmap_state.undo();
        QCOMPARE(bitmap_state.characterMode(), State::CHARACTER_MODE_BITMAP_HIRES);
        QCOMPARE(bitmap_state.maxTiles(), 1000);
        QCOMPARE(bitmap_state.fontKerning(), bitmap_kerning);
        QCOMPARE(mode_kerning_spy.count(), 2);
    }

    // 4. copyState, reset, assignImportedBuffers, loadRaw, loadPRG.
    {
        State source_state;
        SetupDistinctArbitraryOneByOneState(source_state, 4);
        vchar64::FontKerningTable kerning;
        kerning.enabled = true;
        kerning.glyphs.assign(4U, vchar64::GlyphSpacingMetric { 1, 7U, U'K' });
        kerning.setPairDelta(0U, 1U, -2);
        source_state.setFontKerningDirect(kerning);

        State copy;
        copy.copyState(source_state);
        QCOMPARE(copy.fontKerning(), kerning);

        // reset() clears kerning and resets all 6 export addresses.
        State::ExportProperties export_properties = copy.exportProperties();
        export_properties.addresses[5] = 0x5678U;
        export_properties.features = static_cast<uint16_t>(State::EXPORT_FEATURE_VALID_MASK);
        copy.setExportPropertiesDirect(export_properties);
        copy.reset();
        QVERIFY(!copy.hasFontKerning());
        QCOMPARE(copy.exportProperties().addresses[0], uint16_t { 0x3800U });
        QCOMPARE(copy.exportProperties().addresses[1], uint16_t { 0x4000U });
        QCOMPARE(copy.exportProperties().addresses[2], uint16_t { 0x4400U });
        QCOMPARE(copy.exportProperties().addresses[3], uint16_t { 0x4800U });
        QCOMPARE(copy.exportProperties().addresses[4], uint16_t { 0x4C00U });
        QCOMPARE(copy.exportProperties().addresses[5], uint16_t { 0x5000U });
        QCOMPARE(copy.exportProperties().features, static_cast<uint16_t>(State::EXPORT_FEATURE_CHARSET));

        // assignImportedBuffers() clears stale kerning.
        copy.copyState(source_state);
        QVERIFY(copy.hasFontKerning());
        QVERIFY(copy.assignImportedBuffers(
            State::makeDefaultCharsetBuffer(256),
            State::makeDefaultTileColorsBuffer(),
            QSize(4, 4),
            { State::MapBuffer(16U, uint16_t { 0U }) }));
        QVERIFY(!copy.hasFontKerning());

        // loadRaw() and loadPRG() clear stale kerning.
        copy.copyState(source_state);
        QVERIFY(copy.hasFontKerning());
        QByteArray raw_bytes(256, '\x55');
        QBuffer raw_buffer(&raw_bytes);
        QVERIFY(StateImport::loadRaw(copy, raw_buffer).isOk());
        QVERIFY(!copy.hasFontKerning());

        copy.copyState(source_state);
        QVERIFY(copy.hasFontKerning());
        QByteArray prg_bytes;
        prg_bytes.append('\x00');
        prg_bytes.append('\x38');
        prg_bytes.append(256, '\xAA');
        QBuffer prg_buffer(&prg_bytes);
        quint16 load_address = 0U;
        QVERIFY(StateImport::loadPRG(copy, prg_buffer, &load_address).isOk());
        QCOMPARE(load_address, quint16 { 0x3800U });
        QVERIFY(!copy.hasFontKerning());
    }

    // 5. AssetOptimizer: all 5 stages and Undo/Redo.
    {
        // Stage 1: removeUnusedTiles (6-tile Arbitrary; tiles 1 & 4 unused -> survivors {0, 2, 3, 5}).
        {
            State state;
            SetupDistinctArbitraryOneByOneState(state, 6);
            QVERIFY(state.replaceMap(QSize(4, 1), State::MapBuffer { 0U, 2U, 3U, 5U }));

            vchar64::FontKerningTable kerning;
            kerning.enabled = true;
            kerning.glyphs = {
                vchar64::GlyphSpacingMetric { 0, 8U, U'0' },
                vchar64::GlyphSpacingMetric { 1, 7U, U'1' },
                vchar64::GlyphSpacingMetric { 2, 6U, U'2' },
                vchar64::GlyphSpacingMetric { 3, 5U, U'3' },
                vchar64::GlyphSpacingMetric { 4, 4U, U'4' },
                vchar64::GlyphSpacingMetric { 5, 3U, U'5' },
            };
            kerning.setPairDelta(0U, 5U, -2);
            kerning.setPairDelta(2U, 3U, -4);
            kerning.setPairDelta(1U, 2U, -6); // Touches unused tile 1 -> dropped.
            kerning.setPairDelta(3U, 4U, -8); // Touches unused tile 4 -> dropped.
            state.setFontKerningDirect(kerning);

            vchar64::AssetOptimizationOptions options;
            options.removeUnusedTiles = true;
            options.removeDuplicateTiles = false;
            options.removeUnusedChars = false;
            options.removeDuplicateChars = false;
            options.keepIndexZero = false;
            const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
            QVERIFY(stats.changed);
            QCOMPARE(state.maxTiles(), 4);
            QCOMPARE(state.fontKerning().glyphs.size(), size_t { 4U });
            QCOMPARE(state.fontKerning().glyphs[0].codePoint, char32_t { U'0' });
            QCOMPARE(state.fontKerning().glyphs[1].codePoint, char32_t { U'2' });
            QCOMPARE(state.fontKerning().glyphs[2].codePoint, char32_t { U'3' });
            QCOMPARE(state.fontKerning().glyphs[3].codePoint, char32_t { U'5' });
            QCOMPARE(state.fontKerning().pairs.size(), size_t { 2U });
            QCOMPARE(state.fontKerning().pairDelta(0U, 3U), int16_t { -2 });
            QCOMPARE(state.fontKerning().pairDelta(1U, 2U), int16_t { -4 });
        }

        // Stage 2: removeDuplicateTiles (tile 2 visually duplicates tile 1 with distinct metrics/pairs).
        {
            State state;
            State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(256);
            WriteCharGlyph(charset, 0, State::CharGlyph { 0x11U, 0x11U, 0x11U, 0x11U, 0x11U, 0x11U, 0x11U, 0x11U });
            WriteCharGlyph(charset, 1, State::CharGlyph { 0x22U, 0x22U, 0x22U, 0x22U, 0x22U, 0x22U, 0x22U, 0x22U });
            WriteCharGlyph(charset, 2, State::CharGlyph { 0x22U, 0x22U, 0x22U, 0x22U, 0x22U, 0x22U, 0x22U, 0x22U });
            WriteCharGlyph(charset, 3, State::CharGlyph { 0x44U, 0x44U, 0x44U, 0x44U, 0x44U, 0x44U, 0x44U, 0x44U });
            const State::TileProperties tile_properties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 4 };
            QVERIFY(state.assignImportedBuffers(
                charset,
                State::makeDefaultTileColorsBuffer(),
                QSize(4, 1),
                { State::MapBuffer { 0U, 1U, 2U, 3U } },
                { },
                tile_properties,
                std::vector<uint16_t> { 0U, 1U, 2U, 3U },
                State::CHARACTER_MODE_HIRES));

            vchar64::FontKerningTable kerning;
            kerning.enabled = true;
            kerning.glyphs = {
                vchar64::GlyphSpacingMetric { 0, 8U, U'0' },
                vchar64::GlyphSpacingMetric { 2, 7U, U'S' }, // Survivor
                vchar64::GlyphSpacingMetric { 9, 20U, U'D' }, // Dropped duplicate
                vchar64::GlyphSpacingMetric { 1, 6U, U'3' },
            };
            kerning.setPairDelta(1U, 3U, -3);
            kerning.setPairDelta(2U, 3U, -9); // Must NOT overwrite survivor pair!
            state.setFontKerningDirect(kerning);

            vchar64::AssetOptimizationOptions options;
            options.removeUnusedTiles = false;
            options.removeDuplicateTiles = true;
            options.removeUnusedChars = false;
            options.removeDuplicateChars = false;
            const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
            QVERIFY(stats.changed);
            QCOMPARE(state.maxTiles(), 3);
            QCOMPARE(state.fontKerning().glyphs[1], (vchar64::GlyphSpacingMetric { 2, 7U, U'S' }));
            QCOMPARE(state.fontKerning().pairs.size(), size_t { 1U });
            QCOMPARE(state.fontKerning().pairDelta(1U, 2U), int16_t { -3 });
        }

        // Stage 3: removeUnusedChars on 1x1 Formulaic (active chars at 0, 5, 10 with pair (5, 10, -4)).
        {
            State state;
            State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(256);
            WriteCharGlyph(charset, 5, State::CharGlyph { 0x55U, 0x55U, 0x55U, 0x55U, 0x55U, 0x55U, 0x55U, 0x55U });
            WriteCharGlyph(charset, 10, State::CharGlyph { 0xAAU, 0xAAU, 0xAAU, 0xAAU, 0xAAU, 0xAAU, 0xAAU, 0xAAU });
            QVERIFY(state.assignImportedBuffers(
                charset,
                State::makeDefaultTileColorsBuffer(),
                QSize(3, 1),
                { State::MapBuffer { 0U, 5U, 10U } },
                { },
                State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
                { },
                State::CHARACTER_MODE_HIRES));

            vchar64::FontKerningTable kerning;
            kerning.enabled = true;
            kerning.glyphs.assign(256U, vchar64::GlyphSpacingMetric { 0, 8U, 0U });
            kerning.glyphs[5] = vchar64::GlyphSpacingMetric { 1, 6U, U'A' };
            kerning.glyphs[10] = vchar64::GlyphSpacingMetric { 2, 7U, U'V' };
            kerning.setPairDelta(5U, 10U, -4);
            state.setFontKerningDirect(kerning);

            vchar64::AssetOptimizationOptions options;
            options.removeUnusedTiles = false;
            options.removeDuplicateTiles = false;
            options.removeUnusedChars = true;
            options.removeDuplicateChars = false;
            options.keepIndexZero = true;
            const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
            QVERIFY(stats.changed);
            QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
            QCOMPARE(state.maxTiles(), 256);
            // Slot 0 stays 0; slot 5 -> 1; slot 10 -> 2.
            QCOMPARE(state.fontKerning().glyphs[1], (vchar64::GlyphSpacingMetric { 1, 6U, U'A' }));
            QCOMPARE(state.fontKerning().glyphs[2], (vchar64::GlyphSpacingMetric { 2, 7U, U'V' }));
            QCOMPARE(state.fontKerning().glyphs[5], (vchar64::GlyphSpacingMetric { 0, 8U, 0U }));
            QCOMPARE(state.fontKerning().pairs.size(), size_t { 1U });
            QCOMPARE(state.fontKerning().pairDelta(1U, 2U), int16_t { -4 });
        }

        // Stage 4: removeDuplicateChars on 1x1 Formulaic (Survivor Priority Guard) + PER_TILE conflict + Arbitrary.
        {
            // 4a. 1x1 Formulaic GLOBAL: slot 1 (survivor) vs slot 5 (duplicate pixels) collapse to slot 1.
            State state;
            State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(256);
            static constexpr State::CharGlyph kDuplicateGlyph { 0x3CU, 0x3CU, 0x3CU, 0x3CU, 0x3CU, 0x3CU, 0x3CU, 0x3CU };
            static constexpr State::CharGlyph kOtherGlyph { 0xF0U, 0xF0U, 0xF0U, 0xF0U, 0xF0U, 0xF0U, 0xF0U, 0xF0U };
            WriteCharGlyph(charset, 1, kDuplicateGlyph);
            WriteCharGlyph(charset, 3, kOtherGlyph);
            WriteCharGlyph(charset, 5, kDuplicateGlyph);
            QVERIFY(state.assignImportedBuffers(
                charset,
                State::makeDefaultTileColorsBuffer(),
                QSize(4, 1),
                { State::MapBuffer { 0U, 1U, 3U, 5U } },
                { },
                State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
                { },
                State::CHARACTER_MODE_HIRES));
            state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_GLOBAL);

            vchar64::FontKerningTable kerning;
            kerning.enabled = true;
            kerning.glyphs.assign(256U, vchar64::GlyphSpacingMetric { 0, 8U, 0U });
            kerning.glyphs[1] = vchar64::GlyphSpacingMetric { 2, 7U, U'A' }; // Survivor
            kerning.glyphs[3] = vchar64::GlyphSpacingMetric { 1, 6U, U'B' };
            kerning.glyphs[5] = vchar64::GlyphSpacingMetric { 9, 14U, U'X' }; // Duplicate
            kerning.setPairDelta(1U, 3U, -2);
            kerning.setPairDelta(5U, 3U, -9); // Duplicate pair must NOT overwrite survivor!
            state.setFontKerningDirect(kerning);

            vchar64::AssetOptimizationOptions options;
            options.removeUnusedTiles = false;
            options.removeDuplicateTiles = false;
            options.removeUnusedChars = false;
            options.removeDuplicateChars = true;
            options.keepIndexZero = true;
            const vchar64::AssetOptimizationStats stats = state.optimizeAssets(options);
            QVERIFY(stats.changed);
            QCOMPARE(state.tileProperties().layoutMode, State::TILE_LAYOUT_FORMULA);
            // Survivor slot 1 stays at slot 1, slot 3 packs to slot 2.
            QCOMPARE(state.fontKerning().glyphs[1], (vchar64::GlyphSpacingMetric { 2, 7U, U'A' }));
            QCOMPARE(state.fontKerning().glyphs[2], (vchar64::GlyphSpacingMetric { 1, 6U, U'B' }));
            QCOMPARE(state.fontKerning().glyphs[5], (vchar64::GlyphSpacingMetric { 0, 8U, 0U }));
            QCOMPARE(state.fontKerning().pairs.size(), size_t { 1U });
            QCOMPARE(state.fontKerning().pairDelta(1U, 2U), int16_t { -2 });

            // 4b. 1x1 Formulaic PER_TILE color conflict -> converts to Arbitrary, preserving tile kerning indices!
            State conflict_state;
            State::TileColorsBuffer conflict_colors = State::makeDefaultTileColorsBuffer();
            conflict_colors[1] = 2U;
            conflict_colors[5] = 7U;
            QVERIFY(conflict_state.assignImportedBuffers(
                charset,
                conflict_colors,
                QSize(4, 1),
                { State::MapBuffer { 0U, 1U, 3U, 5U } },
                { },
                State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
                { },
                State::CHARACTER_MODE_HIRES));
            conflict_state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
            conflict_state.setFontKerningDirect(kerning);
            const vchar64::AssetOptimizationStats conflict_stats = conflict_state.optimizeAssets(options);
            QVERIFY(conflict_stats.convertedToArbitrary);
            QCOMPARE(conflict_state.fontKerning(), kerning);

            // 4c. Arbitrary Stage 4 leaves tile kerning indices unchanged.
            State arbitrary_state;
            QVERIFY(arbitrary_state.assignImportedBuffers(
                charset,
                State::makeDefaultTileColorsBuffer(),
                QSize(3, 1),
                { State::MapBuffer { 0U, 1U, 2U } },
                { },
                State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 3 },
                std::vector<uint16_t> { 1U, 3U, 5U },
                State::CHARACTER_MODE_HIRES));
            vchar64::FontKerningTable arbitrary_kerning;
            arbitrary_kerning.enabled = true;
            arbitrary_kerning.glyphs = {
                vchar64::GlyphSpacingMetric { 1, 7U, U'A' },
                vchar64::GlyphSpacingMetric { 2, 6U, U'B' },
                vchar64::GlyphSpacingMetric { 3, 5U, U'C' },
            };
            arbitrary_kerning.setPairDelta(0U, 2U, -3);
            arbitrary_state.setFontKerningDirect(arbitrary_kerning);
            const vchar64::AssetOptimizationStats arbitrary_stats = arbitrary_state.optimizeAssets(options);
            QVERIFY(arbitrary_stats.changed);
            QCOMPARE(arbitrary_state.fontKerning(), arbitrary_kerning);
        }

        // Stage 5: tileSortMode (kColorIndex and kMapUsageDescending) + non-monotonic permutation + undo/redo + signal spy.
        {
            State state;
            SetupDistinctArbitraryOneByOneState(state, 4);
            state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
            state.setTileColorDirect(0, 12U);
            state.setTileColorDirect(1, 3U);
            state.setTileColorDirect(2, 9U);
            state.setTileColorDirect(3, 1U);
            // Map usage: tile 2 appears 5x, tile 0 appears 3x, tile 3 appears 2x, tile 1 appears 1x.
            QVERIFY(state.replaceMap(
                QSize(11, 1),
                State::MapBuffer { 2U, 2U, 2U, 2U, 2U, 0U, 0U, 0U, 3U, 3U, 1U }));

            vchar64::FontKerningTable before_kerning;
            before_kerning.enabled = true;
            before_kerning.glyphs = {
                vchar64::GlyphSpacingMetric { 0, 10U, U'0' },
                vchar64::GlyphSpacingMetric { 1, 11U, U'1' },
                vchar64::GlyphSpacingMetric { 2, 12U, U'2' },
                vchar64::GlyphSpacingMetric { 3, 13U, U'3' },
            };
            before_kerning.setPairDelta(0U, 3U, -2);
            before_kerning.setPairDelta(2U, 1U, -5);
            before_kerning.setPairDelta(3U, 0U, -6);
            state.setFontKerningDirect(before_kerning);
            state.clearUndoStack();

            QSignalSpy optimizer_kerning_spy(&state, &State::fontKerningUpdated);

            // Sort by kColorIndex with keepIndexZero = false -> order { 3 (c=1), 1 (c=3), 2 (c=9), 0 (c=12) }.
            vchar64::AssetOptimizationOptions color_sort_options;
            color_sort_options.removeUnusedTiles = false;
            color_sort_options.removeDuplicateTiles = false;
            color_sort_options.removeUnusedChars = false;
            color_sort_options.removeDuplicateChars = false;
            color_sort_options.keepIndexZero = false;
            color_sort_options.tileSortMode = vchar64::TileSortMode::kColorIndex;

            const vchar64::AssetOptimizationStats color_stats = state.optimizeAssets(color_sort_options);
            QVERIFY(color_stats.changed);
            QCOMPARE(optimizer_kerning_spy.count(), 1);
            QCOMPARE(state.fontKerning().glyphs[0].codePoint, char32_t { U'3' });
            QCOMPARE(state.fontKerning().glyphs[1].codePoint, char32_t { U'1' });
            QCOMPARE(state.fontKerning().glyphs[2].codePoint, char32_t { U'2' });
            QCOMPARE(state.fontKerning().glyphs[3].codePoint, char32_t { U'0' });
            QVERIFY(std::is_sorted(
                state.fontKerning().pairs.cbegin(),
                state.fontKerning().pairs.cend(),
                [](const vchar64::KerningPair& lhs, const vchar64::KerningPair& rhs) {
                    return (lhs.leftTile != rhs.leftTile) ? (lhs.leftTile < rhs.leftTile) : (lhs.rightTile < rhs.rightTile);
                }));
            QCOMPARE(state.fontKerning().pairDelta(0U, 3U), int16_t { -6 }); // old (3, 0)
            QCOMPARE(state.fontKerning().pairDelta(2U, 1U), int16_t { -5 }); // old (2, 1)
            QCOMPARE(state.fontKerning().pairDelta(3U, 0U), int16_t { -2 }); // old (0, 3)

            // Undo & Redo atomicity on OptimizeAssetsCommand.
            const vchar64::FontKerningTable after_color_kerning = state.fontKerning();
            state.undo();
            QCOMPARE(state.fontKerning(), before_kerning);
            QCOMPARE(optimizer_kerning_spy.count(), 2);
            state.redo();
            QCOMPARE(state.fontKerning(), after_color_kerning);
            QCOMPARE(optimizer_kerning_spy.count(), 3);
            state.undo();

            // Sort by kMapUsageDescending -> order { 2 (5x), 0 (3x), 3 (2x), 1 (1x) }.
            vchar64::AssetOptimizationOptions usage_sort_options = color_sort_options;
            usage_sort_options.tileSortMode = vchar64::TileSortMode::kMapUsageDescending;
            const vchar64::AssetOptimizationStats usage_stats = state.optimizeAssets(usage_sort_options);
            QVERIFY(usage_stats.changed);
            QCOMPARE(state.fontKerning().glyphs[0].codePoint, char32_t { U'2' });
            QCOMPARE(state.fontKerning().glyphs[1].codePoint, char32_t { U'0' });
            QCOMPARE(state.fontKerning().glyphs[2].codePoint, char32_t { U'3' });
            QCOMPARE(state.fontKerning().glyphs[3].codePoint, char32_t { U'1' });
            QCOMPARE(state.fontKerning().pairDelta(0U, 3U), int16_t { -5 }); // old (2, 1)
            QCOMPARE(state.fontKerning().pairDelta(1U, 2U), int16_t { -2 }); // old (0, 3)
            QCOMPARE(state.fontKerning().pairDelta(2U, 1U), int16_t { -6 }); // old (3, 0)
        }
    }
}

void TestFontKerning::testVChar64V6KernChunkRoundTripAndHardening()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());

    // 1. Zero-byte non-kerning identity (Text v6, Bitmap v6, and post-Disable-Kerning byte-identical v6).
    {
        State text_state;
        SetupDistinctArbitraryOneByOneState(text_state, 4);
        const QString plain_path = QDir(temp_dir.path()).filePath(QStringLiteral("plain_text.vchar64proj"));
        const vchar64::Result<qint64> plain_save_result = StateExport::saveVChar64(text_state, plain_path);
        QVERIFY2(plain_save_result.isOk(), qPrintable(plain_save_result.errorMessage()));
        const QByteArray plain_raw_bytes = ReadWholeFile(plain_path);
        QCOMPARE(plain_raw_bytes.size(), static_cast<qsizetype>(plain_save_result.value()));
        QCOMPARE(static_cast<uint8_t>(plain_raw_bytes.at(5)), uint8_t { 6U });
        QCOMPARE(static_cast<uint8_t>(plain_raw_bytes.at(32 + 9 + 4)), uint8_t { 0U });
        QVERIFY(!plain_raw_bytes.contains("KERN"));

        // Bitmap Hi-Res without kerning or custom map names: v6, kV6FlagHasMetadataChunks == 0, zero "KERN".
        State plain_bitmap_state;
        QVERIFY(plain_bitmap_state.assignImportedBuffers(
            State::makeDefaultCharsetBuffer(300),
            State::makeDefaultTileColorsBuffer(State::kMaxBitmapTiles),
            QSize(4, 2),
            { State::MapBuffer(8U, uint16_t { 0U }) },
            { },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
            { },
            State::CHARACTER_MODE_BITMAP_HIRES));
        const QString plain_bitmap_path = QDir(temp_dir.path()).filePath(QStringLiteral("plain_bm.vchar64proj"));
        const vchar64::Result<qint64> bitmap_save_result = StateExport::saveVChar64(plain_bitmap_state, plain_bitmap_path);
        QVERIFY(bitmap_save_result.isOk());
        const QByteArray bitmap_raw_bytes = ReadWholeFile(plain_bitmap_path);
        QCOMPARE(static_cast<uint8_t>(bitmap_raw_bytes.at(5)), uint8_t { 6U });
        QCOMPARE(
            static_cast<uint8_t>(bitmap_raw_bytes.at(32 + 9 + 4) & StateImport::kV6FlagHasMetadataChunks),
            uint8_t { 0U });
        QVERIFY(!bitmap_raw_bytes.contains("KERN"));

        // Enable kerning + EXPORT_FEATURE_KERNING + custom addresses[5], then Disable Kerning -> omits KERN chunk.
        vchar64::FontKerningTable temporary_kerning;
        temporary_kerning.enabled = true;
        temporary_kerning.glyphs.assign(4U, vchar64::GlyphSpacingMetric { 1, 7U, U'A' });
        text_state.setFontKerningDirect(temporary_kerning);
        State::ExportProperties export_properties = text_state.exportProperties();
        export_properties.features = static_cast<uint16_t>(State::EXPORT_FEATURE_CHARSET | State::EXPORT_FEATURE_KERNING);
        export_properties.addresses[5] = 0x5432U;
        text_state.setExportPropertiesDirect(export_properties);
        text_state.clearUndoStack();

        text_state.setFontKerning(vchar64::FontKerningTable { });
        QVERIFY(!text_state.hasFontKerning());
        QCOMPARE(text_state.exportProperties(), export_properties);

        const QString disabled_path = QDir(temp_dir.path()).filePath(QStringLiteral("disabled_kern.vchar64proj"));
        const vchar64::Result<qint64> disabled_save_result = StateExport::saveVChar64(text_state, disabled_path);
        QVERIFY(disabled_save_result.isOk());
        const QByteArray disabled_raw_bytes = ReadWholeFile(disabled_path);
        QCOMPARE(static_cast<uint8_t>(disabled_raw_bytes.at(5)), uint8_t { 6U });
        QCOMPARE(static_cast<uint8_t>(disabled_raw_bytes.at(32 + 9 + 4)), uint8_t { 0U });
        QVERIFY(!disabled_raw_bytes.contains("KERN"));
        QCOMPARE(disabled_raw_bytes, plain_raw_bytes);

        // Undo restores both kerning and export properties in memory.
        text_state.undo();
        QVERIFY(text_state.hasFontKerning());
        QCOMPARE(text_state.exportProperties(), export_properties);
    }

    // 2. Full "KERN" round-trip (Text Hi-Res & 300-tile Bitmap Multicolor).
    QByteArray text_kern_v6_bytes;
    {
        State state;
        SetupDistinctArbitraryOneByOneState(state, 6);
        vchar64::FontKerningTable table;
        table.enabled = true;
        table.defaultTrackingPx = 5U;
        table.glyphs = {
            vchar64::GlyphSpacingMetric { -256, 0U, 0U },
            vchar64::GlyphSpacingMetric { -12, 28U, U'A' },
            vchar64::GlyphSpacingMetric { 0, 512U, U'\U0001F600' },
            vchar64::GlyphSpacingMetric { 14, 18U, U'V' },
            vchar64::GlyphSpacingMetric { 256, 20U, U'T' },
            vchar64::GlyphSpacingMetric { -1, 16U, U'o' },
        };
        table.setPairDelta(0U, 1U, -256);
        table.setPairDelta(1U, 3U, -6);
        table.setPairDelta(3U, 4U, 3);
        table.setPairDelta(4U, 5U, 256);
        state.setFontKerningDirect(table);

        State::ExportProperties export_properties = state.exportProperties();
        export_properties.features = static_cast<uint16_t>(State::EXPORT_FEATURE_V6_VALID_MASK | State::EXPORT_FEATURE_KERNING); // 0x01FF
        export_properties.addresses[5] = 0x5432U;
        state.setExportPropertiesDirect(export_properties);

        const QString path = QDir(temp_dir.path()).filePath(QStringLiteral("text_kern.vchar64proj"));
        const vchar64::Result<qint64> save_result = StateExport::saveVChar64(state, path);
        QVERIFY2(save_result.isOk(), qPrintable(save_result.errorMessage()));

        text_kern_v6_bytes = ReadWholeFile(path);
        QCOMPARE(text_kern_v6_bytes.size(), static_cast<qsizetype>(save_result.value()));
        QCOMPARE(static_cast<uint8_t>(text_kern_v6_bytes.at(5)), uint8_t { 6U });
        QCOMPARE(
            static_cast<uint8_t>(text_kern_v6_bytes.at(32 + 9 + 4)),
            StateImport::kV6FlagHasMetadataChunks);

        State reloaded;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(reloaded, path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(text_kern_v6_bytes.size()));
        QVERIFY(load_result.value().warnings.isEmpty());
        QVERIFY(reloaded.hasFontKerning());
        QCOMPARE(reloaded.fontKerning(), state.fontKerning());
        QCOMPARE(reloaded.exportProperties().features, uint16_t { 0x01FFU });
        QCOMPARE(reloaded.exportProperties().addresses[5], uint16_t { 0x5432U });
        QCOMPARE(reloaded.exportProperties(), state.exportProperties());
    }

    {
        State bitmap_state;
        QVERIFY(bitmap_state.assignImportedBuffers(
            State::makeDefaultCharsetBuffer(300),
            State::makeDefaultTileColorsBuffer(State::kMaxBitmapTiles),
            QSize(4, 2),
            { State::MapBuffer(8U, uint16_t { 0U }) },
            { },
            State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_ARBITRARY, 300 },
            BuildContiguousTileTable(300, 1, 1),
            State::CHARACTER_MODE_BITMAP_MULTICOLOR));
        vchar64::FontKerningTable bitmap_table;
        bitmap_table.enabled = true;
        bitmap_table.defaultTrackingPx = 2U;
        bitmap_table.glyphs.assign(300U, vchar64::GlyphSpacingMetric { 2, 10U, 0U });
        bitmap_table.glyphs[0] = vchar64::GlyphSpacingMetric { -4, 8U, U' ' };
        bitmap_table.glyphs[299] = vchar64::GlyphSpacingMetric { 6, 14U, U'Z' };
        bitmap_table.setPairDelta(0U, 299U, -4);
        bitmap_table.setPairDelta(298U, 299U, 2);
        bitmap_state.setFontKerningDirect(bitmap_table);

        const QString bitmap_path = QDir(temp_dir.path()).filePath(QStringLiteral("bm_mc_300_kern.vchar64proj"));
        const vchar64::Result<qint64> bitmap_save_result = StateExport::saveVChar64(bitmap_state, bitmap_path);
        QVERIFY2(bitmap_save_result.isOk(), qPrintable(bitmap_save_result.errorMessage()));
        const QByteArray bitmap_raw_bytes = ReadWholeFile(bitmap_path);
        QCOMPARE(bitmap_raw_bytes.size(), static_cast<qsizetype>(bitmap_save_result.value()));

        State reloaded;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(reloaded, bitmap_path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(bitmap_raw_bytes.size()));
        QCOMPARE(reloaded.characterMode(), State::CHARACTER_MODE_BITMAP_MULTICOLOR);
        QCOMPARE(reloaded.fontKerning(), bitmap_state.fontKerning());
    }

    // 3. "MNAM" + "KERN" co-existence (normal order, reversed "KERN"-before-"MNAM", and unknown "FOOB" chunk).
    {
        State state;
        SetupDistinctArbitraryOneByOneState(state, 4);
        state.mapAdd();
        state.mapAdd();
        QCOMPARE(state.getMapCount(), 3);
        state.setMapNameDirect(0, QStringLiteral("Title"));
        state.setMapNameDirect(1, QStringLiteral("Scroller"));
        state.setMapNameDirect(2, QStringLiteral("Credits"));

        vchar64::FontKerningTable table;
        table.enabled = true;
        table.defaultTrackingPx = 3U;
        table.glyphs = {
            vchar64::GlyphSpacingMetric { 0, 8U, U'A' },
            vchar64::GlyphSpacingMetric { -2, 7U, U'V' },
            vchar64::GlyphSpacingMetric { 1, 6U, U'I' },
            vchar64::GlyphSpacingMetric { 2, 9U, U'T' },
        };
        table.setPairDelta(0U, 1U, -3);
        state.setFontKerningDirect(table);
        State::ExportProperties export_properties = state.exportProperties();
        export_properties.features = static_cast<uint16_t>(State::EXPORT_FEATURE_CHARSET | State::EXPORT_FEATURE_KERNING);
        export_properties.addresses[5] = 0x5200U;
        state.setExportPropertiesDirect(export_properties);

        const QString path = QDir(temp_dir.path()).filePath(QStringLiteral("mnam_and_kern.vchar64proj"));
        const vchar64::Result<qint64> save_result = StateExport::saveVChar64(state, path);
        QVERIFY2(save_result.isOk(), qPrintable(save_result.errorMessage()));
        const QByteArray raw = ReadWholeFile(path);
        // Explicitly guards `metadata_bytes += ...` vs `=` overwrite!
        QCOMPARE(save_result.value(), static_cast<qint64>(raw.size()));

        State reloaded;
        const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(reloaded, path);
        QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
        QCOMPARE(load_result.value().bytesRead, static_cast<qint64>(raw.size()));
        QCOMPARE(reloaded.getMapName(0), QStringLiteral("Title"));
        QCOMPARE(reloaded.getMapName(1), QStringLiteral("Scroller"));
        QCOMPARE(reloaded.getMapName(2), QStringLiteral("Credits"));
        QCOMPARE(reloaded.fontKerning(), state.fontKerning());
        QCOMPARE(reloaded.exportProperties().addresses[5], uint16_t { 0x5200U });
        QVERIFY((reloaded.exportProperties().features & State::EXPORT_FEATURE_KERNING) != 0U);

        // Locate "MNAM" and "KERN" chunks, swap their order ("KERN" before "MNAM"), and verify order-independence.
        const qsizetype mnam_offset = raw.indexOf("MNAM");
        const qsizetype kern_offset = raw.indexOf("KERN");
        QVERIFY(mnam_offset > 48 && kern_offset > mnam_offset);
        const quint32 mnam_length = qFromLittleEndian<quint32>(
            reinterpret_cast<const uchar*>(raw.constData() + mnam_offset + 4));
        const quint32 kern_length = qFromLittleEndian<quint32>(
            reinterpret_cast<const uchar*>(raw.constData() + kern_offset + 4));
        const QByteArray prefix = raw.left(mnam_offset);
        const QByteArray mnam_chunk = raw.mid(mnam_offset, 8 + static_cast<qsizetype>(mnam_length));
        const QByteArray kern_chunk = raw.mid(kern_offset, 8 + static_cast<qsizetype>(kern_length));

        QByteArray swapped = prefix + kern_chunk + mnam_chunk;
        QBuffer swapped_buffer(&swapped);
        State swapped_state;
        const vchar64::Result<vchar64::ImportReport> swapped_result = StateImport::loadVChar64(swapped_state, swapped_buffer);
        QVERIFY2(swapped_result.isOk(), qPrintable(swapped_result.errorMessage()));
        QCOMPARE(swapped_state.getMapName(0), QStringLiteral("Title"));
        QCOMPARE(swapped_state.getMapName(1), QStringLiteral("Scroller"));
        QCOMPARE(swapped_state.getMapName(2), QStringLiteral("Credits"));
        QCOMPARE(swapped_state.fontKerning(), state.fontKerning());

        // Append an unrecognized trailing chunk "FOOB" after "KERN" -> succeeds with warning while preserving "KERN".
        QByteArray with_unknown = raw + BuildMetadataChunkFrame("FOOB", QByteArray("hello", 5));
        QBuffer unknown_chunk_buffer(&with_unknown);
        State unknown_state;
        const vchar64::Result<vchar64::ImportReport> unknown_chunk_result = StateImport::loadVChar64(unknown_state, unknown_chunk_buffer);
        QVERIFY2(unknown_chunk_result.isOk(), qPrintable(unknown_chunk_result.errorMessage()));
        QVERIFY(!unknown_chunk_result.value().warnings.isEmpty());
        QCOMPARE(unknown_state.fontKerning(), state.fontKerning());
    }

    // 4. Adversarial / malformed "KERN" rejection (transactional safety) + UTF-32 sanitization on load.
    {
        const qsizetype kern_offset = text_kern_v6_bytes.indexOf("KERN");
        QVERIFY(kern_offset > 48);
        const QByteArray v6_prefix = text_kern_v6_bytes.left(kern_offset);

        // Prepare a seeded State with non-default map & kerning to verify zero partial mutation on failure.
        State seeded;
        SetupDistinctArbitraryOneByOneState(seeded, 4);
        QVERIFY(seeded.replaceMap(QSize(2, 2), State::MapBuffer { 3U, 2U, 1U, 0U }));
        vchar64::FontKerningTable seeded_kerning;
        seeded_kerning.enabled = true;
        seeded_kerning.glyphs.assign(4U, vchar64::GlyphSpacingMetric { 3, 11U, U'Z' });
        seeded_kerning.setPairDelta(0U, 1U, -5);
        seeded.setFontKerningDirect(seeded_kerning);

        const auto assert_rejected = [&](const QByteArray& bad_chunk_frame, vchar64::ErrorCode expected_code) {
            State target;
            target.copyState(seeded);
            QByteArray bad_file = v6_prefix + bad_chunk_frame;
            QBuffer buffer(&bad_file);
            const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(target, buffer);
            QVERIFY(!load_result.isOk());
            QCOMPARE(load_result.error().code, expected_code);
            // Transactional guarantee: target state stays 100% untouched!
            QCOMPARE(target.mapSize(), seeded.mapSize());
            QCOMPARE(target.map(), seeded.map());
            QCOMPARE(target.fontKerning(), seeded.fontKerning());
        };

        const std::vector<vchar64::GlyphSpacingMetric> one_glyph = {
            vchar64::GlyphSpacingMetric { 1, 8U, U'A' }
        };
        const std::vector<vchar64::GlyphSpacingMetric> six_glyphs(6U, vchar64::GlyphSpacingMetric { 0, 8U, U'A' });

        // 4.1 Truncated "KERN" payload (chunk_len == 9 < 10).
        assert_rejected(
            BuildMetadataChunkFrame("KERN", QByteArray(9, '\0')),
            vchar64::ErrorCode::FileReadFailed);

        // 4.2 Payload length mismatch (1 byte short and 1 byte extra).
        {
            const QByteArray valid_one = BuildRawKernPayload(1U, 0x01U, 1U, 0x5000U, 1U, 0U, one_glyph, { });
            assert_rejected(
                BuildMetadataChunkFrame("KERN", valid_one.left(valid_one.size() - 1)),
                vchar64::ErrorCode::FileReadFailed);
            assert_rejected(
                BuildMetadataChunkFrame("KERN", valid_one + QByteArray(1, '\0')),
                vchar64::ErrorCode::FileReadFailed);
        }

        // 4.3 Crafted glyph_count = 0xFFFF, pair_count = 0xFFFF with chunk_len = 10 (uint64_t overflow check).
        assert_rejected(
            BuildMetadataChunkFrame(
                "KERN",
                BuildRawKernPayload(1U, 0x01U, 1U, 0x5000U, 0xFFFFU, 0xFFFFU, { }, { })),
            vchar64::ErrorCode::FileReadFailed);

        // 4.4 Oversized "KERN" chunk (chunk_len == kMaxMetadataChunkBytes + 1 = 1 MiB + 1).
        {
            QByteArray huge_header("KERN", 4);
            std::array<uint8_t, 4> length_bytes { };
            qToLittleEndian<quint32>(1024U * 1024U + 1U, length_bytes.data());
            huge_header.append(reinterpret_cast<const char*>(length_bytes.data()), 4);
            assert_rejected(huge_header, vchar64::ErrorCode::HeaderOutOfBounds);
        }

        // 4.5 Unsupported chunk_version (0 and 2).
        for (const uint8_t bad_version : { uint8_t { 0U }, uint8_t { 2U } }) {
            assert_rejected(
                BuildMetadataChunkFrame(
                    "KERN",
                    BuildRawKernPayload(bad_version, 0x01U, 1U, 0x5000U, 1U, 0U, one_glyph, { })),
                vchar64::ErrorCode::FileReadFailed);
        }

        // 4.6 Unknown flags bits (0x04, 0x80).
        for (const uint8_t bad_flags : { uint8_t { 0x05U }, uint8_t { 0x81U } }) {
            assert_rejected(
                BuildMetadataChunkFrame(
                    "KERN",
                    BuildRawKernPayload(1U, bad_flags, 1U, 0x5000U, 1U, 0U, one_glyph, { })),
                vchar64::ErrorCode::FileReadFailed);
        }

        // 4.7 Disabled flag (flags & 1 == 0) with non-zero glyph_count = 1 or pair_count = 1.
        assert_rejected(
            BuildMetadataChunkFrame(
                "KERN",
                BuildRawKernPayload(1U, 0x00U, 1U, 0x5000U, 1U, 0U, one_glyph, { })),
            vchar64::ErrorCode::FileReadFailed);
        assert_rejected(
            BuildMetadataChunkFrame(
                "KERN",
                BuildRawKernPayload(
                    1U,
                    0x00U,
                    1U,
                    0x5000U,
                    0U,
                    1U,
                    { },
                    { vchar64::KerningPair { 0U, 0U, -1 } })),
            vchar64::ErrorCode::FileReadFailed);

        // 4.8 Enabled flag (flags & 1 == 1) with glyph_count == 0 or glyph_count == v5_num_tiles + 1 (7).
        assert_rejected(
            BuildMetadataChunkFrame(
                "KERN",
                BuildRawKernPayload(1U, 0x01U, 1U, 0x5000U, 0U, 0U, { }, { })),
            vchar64::ErrorCode::FileReadFailed);
        {
            const std::vector<vchar64::GlyphSpacingMetric> seven_glyphs(
                7U,
                vchar64::GlyphSpacingMetric { 0, 8U, U'A' });
            assert_rejected(
                BuildMetadataChunkFrame(
                    "KERN",
                    BuildRawKernPayload(1U, 0x01U, 1U, 0x5000U, 7U, 0U, seven_glyphs, { })),
                vchar64::ErrorCode::FileReadFailed);
        }

        // 4.9 Pair referencing out-of-bounds tile (leftTile == glyph_count or rightTile == glyph_count).
        assert_rejected(
            BuildMetadataChunkFrame(
                "KERN",
                BuildRawKernPayload(
                    1U,
                    0x01U,
                    1U,
                    0x5000U,
                    6U,
                    1U,
                    six_glyphs,
                    { vchar64::KerningPair { 6U, 0U, -2 } })),
            vchar64::ErrorCode::FileReadFailed);
        assert_rejected(
            BuildMetadataChunkFrame(
                "KERN",
                BuildRawKernPayload(
                    1U,
                    0x01U,
                    1U,
                    0x5000U,
                    6U,
                    1U,
                    six_glyphs,
                    { vchar64::KerningPair { 0U, 6U, -2 } })),
            vchar64::ErrorCode::FileReadFailed);

        // 4.10 UTF-32 surrogate & out-of-range codePoint sanitization on load.
        {
            const std::vector<vchar64::GlyphSpacingMetric> dirty_code_point_glyphs = {
                vchar64::GlyphSpacingMetric { 0, 8U, static_cast<char32_t>(0xD800U) },
                vchar64::GlyphSpacingMetric { 0, 8U, static_cast<char32_t>(0xDFFFU) },
                vchar64::GlyphSpacingMetric { 0, 8U, static_cast<char32_t>(0x110000U) },
                vchar64::GlyphSpacingMetric { 0, 8U, static_cast<char32_t>(0xFFFFFFFFU) },
                vchar64::GlyphSpacingMetric { 0, 8U, U'A' },
                vchar64::GlyphSpacingMetric { 0, 8U, U'\U0001F600' },
            };
            const QByteArray payload = BuildRawKernPayload(
                1U,
                0x01U,
                1U,
                0x5000U,
                6U,
                0U,
                dirty_code_point_glyphs,
                { });
            QByteArray file_bytes = v6_prefix + BuildMetadataChunkFrame("KERN", payload);
            QBuffer buffer(&file_bytes);
            State loaded;
            const vchar64::Result<vchar64::ImportReport> load_result = StateImport::loadVChar64(loaded, buffer);
            QVERIFY2(load_result.isOk(), qPrintable(load_result.errorMessage()));
            QCOMPARE(loaded.fontKerning().glyphs[0].codePoint, char32_t { 0U });
            QCOMPARE(loaded.fontKerning().glyphs[1].codePoint, char32_t { 0U });
            QCOMPARE(loaded.fontKerning().glyphs[2].codePoint, char32_t { 0U });
            QCOMPARE(loaded.fontKerning().glyphs[3].codePoint, char32_t { 0U });
            QCOMPARE(loaded.fontKerning().glyphs[4].codePoint, char32_t { U'A' });
            QCOMPARE(loaded.fontKerning().glyphs[5].codePoint, char32_t { U'\U0001F600' });
        }
    }
}

void TestFontKerning::testKerningExportersAllFourLayoutsAndFailFastErrors()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString c17_compiler = FindC17Compiler();

    // 1. Full RAW, PRG, ASM (byte-for-byte directive parity!), and ISO C17 verification across all 4 layouts.
    struct LayoutCase {
        QString name;
        vchar64::FontKerningTable table;
        int tile_width_chars = 4;
        int tile_height_chars = 4;
        uint8_t expected_flags = 0U;
        uint16_t prg_address = 0x5000U;
        size_t expected_total_bytes = 0U;
        QString expected_margin_c_type;
        QString expected_advance_c_type;
        QString expected_index_c_type;
        QString expected_delta_c_type;
    };

    std::vector<LayoutCase> cases;

    // Layout 0: (8-bit idx, 8-bit met), flags = 0x00, 3 B/pair.
    {
        LayoutCase layout_case;
        layout_case.name = QStringLiteral("layout_8_8");
        layout_case.table.enabled = true;
        layout_case.table.defaultTrackingPx = 1U;
        layout_case.table.glyphs = {
            vchar64::GlyphSpacingMetric { 0, 10U, U' ' },
            vchar64::GlyphSpacingMetric { -6, 28U, U'A' },
            vchar64::GlyphSpacingMetric { -128, 255U, U'V' },
            vchar64::GlyphSpacingMetric { 127, 8U, U'I' },
        };
        layout_case.table.setPairDelta(1U, 2U, -6);
        layout_case.table.setPairDelta(2U, 3U, -128);
        layout_case.expected_flags = 0x00U;
        layout_case.prg_address = 0x5000U;
        layout_case.expected_total_bytes = 8U + 2U * 4U + 3U * 2U;
        layout_case.expected_margin_c_type = QStringLiteral("int8_t");
        layout_case.expected_advance_c_type = QStringLiteral("uint8_t");
        layout_case.expected_index_c_type = QStringLiteral("uint8_t");
        layout_case.expected_delta_c_type = QStringLiteral("int8_t");
        cases.push_back(std::move(layout_case));
    }

    // Layout 1: (8-bit idx, 16-bit met), flags = 0x02, 4 B/pair.
    {
        LayoutCase layout_case;
        layout_case.name = QStringLiteral("layout_8_16");
        layout_case.table.enabled = true;
        layout_case.table.defaultTrackingPx = 2U;
        layout_case.table.glyphs = {
            vchar64::GlyphSpacingMetric { -6, 300U, U'A' },
            vchar64::GlyphSpacingMetric { -256, 40U, U'V' },
            vchar64::GlyphSpacingMetric { 200, 512U, U'T' },
        };
        layout_case.table.setPairDelta(0U, 1U, -6);
        layout_case.table.setPairDelta(1U, 2U, -256);
        layout_case.expected_flags = 0x02U;
        layout_case.prg_address = 0x5400U;
        layout_case.expected_total_bytes = 8U + 4U * 3U + 4U * 2U;
        layout_case.expected_margin_c_type = QStringLiteral("int16_t");
        layout_case.expected_advance_c_type = QStringLiteral("uint16_t");
        layout_case.expected_index_c_type = QStringLiteral("uint8_t");
        layout_case.expected_delta_c_type = QStringLiteral("int16_t");
        cases.push_back(std::move(layout_case));
    }

    // Layout 2: (16-bit idx, 8-bit met), flags = 0x01, 5 B/pair.
    {
        LayoutCase layout_case;
        layout_case.name = QStringLiteral("layout_16_8");
        layout_case.table.enabled = true;
        layout_case.table.defaultTrackingPx = 1U;
        layout_case.table.glyphs.assign(257U, vchar64::GlyphSpacingMetric { 1, 12U, 0U });
        layout_case.table.glyphs[1] = vchar64::GlyphSpacingMetric { -6, 20U, U'A' };
        layout_case.table.glyphs[256] = vchar64::GlyphSpacingMetric { -128, 22U, U'Z' };
        layout_case.table.setPairDelta(1U, 256U, -6);
        layout_case.table.setPairDelta(256U, 1U, -128);
        layout_case.expected_flags = 0x01U;
        layout_case.prg_address = 0x5000U;
        layout_case.expected_total_bytes = 8U + 2U * 257U + 5U * 2U;
        layout_case.expected_margin_c_type = QStringLiteral("int8_t");
        layout_case.expected_advance_c_type = QStringLiteral("uint8_t");
        layout_case.expected_index_c_type = QStringLiteral("uint16_t");
        layout_case.expected_delta_c_type = QStringLiteral("int8_t");
        cases.push_back(std::move(layout_case));
    }

    // Layout 3: (16-bit idx, 16-bit met), flags = 0x03, 6 B/pair.
    {
        LayoutCase layout_case;
        layout_case.name = QStringLiteral("layout_16_16");
        layout_case.table.enabled = true;
        layout_case.table.defaultTrackingPx = 3U;
        layout_case.table.glyphs.assign(257U, vchar64::GlyphSpacingMetric { 2, 16U, 0U });
        layout_case.table.glyphs[0] = vchar64::GlyphSpacingMetric { -150, 300U, U'A' };
        layout_case.table.glyphs[256] = vchar64::GlyphSpacingMetric { -256, 400U, U'W' };
        layout_case.table.setPairDelta(0U, 256U, -6);
        layout_case.table.setPairDelta(256U, 0U, -256);
        layout_case.expected_flags = 0x03U;
        layout_case.prg_address = 0x5400U;
        layout_case.expected_total_bytes = 8U + 4U * 257U + 6U * 2U;
        layout_case.expected_margin_c_type = QStringLiteral("int16_t");
        layout_case.expected_advance_c_type = QStringLiteral("uint16_t");
        layout_case.expected_index_c_type = QStringLiteral("uint16_t");
        layout_case.expected_delta_c_type = QStringLiteral("int16_t");
        cases.push_back(std::move(layout_case));
    }

    for (const LayoutCase& test_case : cases) {
        const std::vector<uint8_t> expected_binary = vchar64::serializeKerningBinary(
            test_case.table,
            test_case.tile_width_chars,
            test_case.tile_height_chars);
        QCOMPARE(expected_binary.size(), test_case.expected_total_bytes);
        QCOMPARE(expected_binary[4], test_case.expected_flags);

        // RAW
        const QString raw_path = QDir(temp_dir.path()).filePath(test_case.name + QStringLiteral(".bin"));
        const vchar64::Result<qint64> raw_result = StateExport::saveKerningRaw(
            raw_path,
            test_case.table,
            test_case.tile_width_chars,
            test_case.tile_height_chars);
        QVERIFY2(raw_result.isOk(), qPrintable(raw_result.errorMessage()));
        QCOMPARE(raw_result.value(), static_cast<qint64>(expected_binary.size()));
        const QByteArray raw_disk_bytes = ReadWholeFile(raw_path);
        QCOMPARE(raw_disk_bytes.size(), static_cast<qsizetype>(expected_binary.size()));
        QVERIFY(std::memcmp(raw_disk_bytes.constData(), expected_binary.data(), expected_binary.size()) == 0);

        // PRG
        const QString prg_path = QDir(temp_dir.path()).filePath(test_case.name + QStringLiteral(".prg"));
        const vchar64::Result<qint64> prg_result = StateExport::saveKerningPRG(
            prg_path,
            test_case.table,
            test_case.tile_width_chars,
            test_case.tile_height_chars,
            test_case.prg_address);
        QVERIFY2(prg_result.isOk(), qPrintable(prg_result.errorMessage()));
        QCOMPARE(prg_result.value(), static_cast<qint64>(expected_binary.size() + 2U));
        const QByteArray prg_disk_bytes = ReadWholeFile(prg_path);
        QCOMPARE(prg_disk_bytes.size(), static_cast<qsizetype>(expected_binary.size() + 2U));
        QCOMPARE(
            qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(prg_disk_bytes.constData())),
            test_case.prg_address);
        QVERIFY(std::memcmp(prg_disk_bytes.constData() + 2, expected_binary.data(), expected_binary.size()) == 0);

        // 6502 ASM
        const QString asm_path = QDir(temp_dir.path()).filePath(test_case.name + QStringLiteral(".s"));
        const vchar64::Result<qint64> asm_result = StateExport::saveKerningAsm(
            asm_path,
            test_case.table,
            test_case.tile_width_chars,
            test_case.tile_height_chars);
        QVERIFY2(asm_result.isOk(), qPrintable(asm_result.errorMessage()));
        const QString asm_text = QString::fromUtf8(ReadWholeFile(asm_path));
        QVERIFY(!asm_text.contains(QStringLiteral("$-")));
        QVERIFY(asm_text.contains(QStringLiteral("KERNING_GLYPH_COUNT = %1\n").arg(test_case.table.glyphs.size())));
        QVERIFY(asm_text.contains(QStringLiteral("KERNING_PAIR_COUNT = %1\n").arg(test_case.table.pairs.size())));
        if ((test_case.expected_flags & 0x02U) == 0U) {
            QVERIFY(asm_text.contains(QStringLiteral("$fa")));
            QVERIFY(asm_text.contains(QStringLiteral("$80")));
        } else {
            QVERIFY(asm_text.contains(QStringLiteral("$fffa")));
            QVERIFY(asm_text.contains(QStringLiteral("$ff00")));
        }
        bool parse_ok = false;
        const std::vector<uint8_t> asm_bytes = ParseAsmDirectivesToBytes(asm_text, &parse_ok);
        QVERIFY2(parse_ok, qPrintable(asm_text));
        QCOMPARE(asm_bytes, expected_binary);

        // ISO C17
        const QString c_path = QDir(temp_dir.path()).filePath(test_case.name + QStringLiteral(".c"));
        const vchar64::Result<qint64> c_result = StateExport::saveKerningC(
            c_path,
            test_case.table,
            test_case.tile_width_chars,
            test_case.tile_height_chars);
        QVERIFY2(c_result.isOk(), qPrintable(c_result.errorMessage()));
        const QString c_text = QString::fromUtf8(ReadWholeFile(c_path));
        QVERIFY(c_text.contains(QStringLiteral("#include <stdint.h>")));
        QVERIFY(c_text.contains(QStringLiteral("#define KERNING_GLYPH_COUNT %1\n").arg(test_case.table.glyphs.size())));
        QVERIFY(c_text.contains(QStringLiteral("#define KERNING_PAIR_COUNT %1\n").arg(test_case.table.pairs.size())));
        QVERIFY(c_text.contains(QStringLiteral("const %1 kerning_left_margins[%2] = {")
                .arg(test_case.expected_margin_c_type)
                .arg(test_case.table.glyphs.size())));
        QVERIFY(c_text.contains(QStringLiteral("const %1 kerning_advance_widths[%2] = {")
                .arg(test_case.expected_advance_c_type)
                .arg(test_case.table.glyphs.size())));
        QVERIFY(c_text.contains(QStringLiteral("    %1 left;\n    %1 right;\n    %2 delta;\n")
                .arg(test_case.expected_index_c_type, test_case.expected_delta_c_type)));
        QVERIFY(c_text.contains(QStringLiteral("const kerning_pair_t kerning_pairs[%1] = {")
                .arg(test_case.table.pairs.size())));
        VerifyC17SyntaxWithHostCompiler(c17_compiler, c_path);
    }

    // 4. pair_count == 0 zero-length array guard (ISO C17 + ASM byte parity).
    {
        vchar64::FontKerningTable zero_pairs;
        zero_pairs.enabled = true;
        zero_pairs.defaultTrackingPx = 1U;
        zero_pairs.glyphs = {
            vchar64::GlyphSpacingMetric { 0, 8U, U' ' },
            vchar64::GlyphSpacingMetric { 1, 7U, U'A' },
            vchar64::GlyphSpacingMetric { 2, 6U, U'B' },
            vchar64::GlyphSpacingMetric { 0, 5U, U'I' },
        };
        const QString c_zero_path = QDir(temp_dir.path()).filePath(QStringLiteral("zero_pairs.c"));
        const vchar64::Result<qint64> c_result = StateExport::saveKerningC(c_zero_path, zero_pairs, 2, 2);
        QVERIFY2(c_result.isOk(), qPrintable(c_result.errorMessage()));
        const QString c_text = QString::fromUtf8(ReadWholeFile(c_zero_path));
        QVERIFY(c_text.contains(QStringLiteral("#define KERNING_PAIR_COUNT 0\n")));
        QVERIFY(!c_text.contains(QStringLiteral("kerning_pairs[")));
        QVERIFY(c_text.contains(QStringLiteral("KERNING_PAIR_COUNT == 0")));
        VerifyC17SyntaxWithHostCompiler(c17_compiler, c_zero_path);

        const QString asm_zero_path = QDir(temp_dir.path()).filePath(QStringLiteral("zero_pairs.s"));
        QVERIFY(StateExport::saveKerningAsm(asm_zero_path, zero_pairs, 2, 2).isOk());
        bool parse_ok = false;
        const std::vector<uint8_t> asm_bytes = ParseAsmDirectivesToBytes(
            QString::fromUtf8(ReadWholeFile(asm_zero_path)),
            &parse_ok);
        QVERIFY(parse_ok);
        QCOMPARE(asm_bytes, vchar64::serializeKerningBinary(zero_pairs, 2, 2));
    }

    // 5. Comment sanitization in ASM & C (control chars, quotes, backslashes, '*', '/', non-ASCII).
    {
        vchar64::FontKerningTable special;
        special.enabled = true;
        special.glyphs = {
            vchar64::GlyphSpacingMetric { 0, 8U, U'\n' },
            vchar64::GlyphSpacingMetric { 0, 8U, U'\r' },
            vchar64::GlyphSpacingMetric { 0, 8U, U'\'' },
            vchar64::GlyphSpacingMetric { 0, 8U, U'\\' },
            vchar64::GlyphSpacingMetric { 0, 8U, static_cast<char32_t>(0x1FU) },
            vchar64::GlyphSpacingMetric { 0, 8U, static_cast<char32_t>(0x7FU) },
            vchar64::GlyphSpacingMetric { 0, 8U, U'\u00E9' },
            vchar64::GlyphSpacingMetric { 0, 8U, U'\U0001F600' },
            vchar64::GlyphSpacingMetric { 0, 8U, U'*' },
            vchar64::GlyphSpacingMetric { 0, 8U, U'/' },
        };
        for (uint16_t i = 0U; i < 10U; i = static_cast<uint16_t>(i + 2U)) {
            special.setPairDelta(i, static_cast<uint16_t>(i + 1U), -2);
        }

        const QString asm_path = QDir(temp_dir.path()).filePath(QStringLiteral("sanitized.s"));
        QVERIFY(StateExport::saveKerningAsm(asm_path, special, 1, 1).isOk());
        const QString asm_text = QString::fromUtf8(ReadWholeFile(asm_path));
        QVERIFY(asm_text.contains(QStringLiteral("U+000A")));
        QVERIFY(asm_text.contains(QStringLiteral("U+000D")));
        QVERIFY(asm_text.contains(QStringLiteral("U+0027")));
        QVERIFY(asm_text.contains(QStringLiteral("U+005C")));
        QVERIFY(asm_text.contains(QStringLiteral("U+001F")));
        QVERIFY(asm_text.contains(QStringLiteral("U+007F")));
        QVERIFY(asm_text.contains(QStringLiteral("U+00E9")));
        QVERIFY(asm_text.contains(QStringLiteral("U+1F600")));
        // Every emitted character outside `\n` and `\t` must be printable ASCII (no injected CR/control chars).
        for (const QChar character : asm_text) {
            const char16_t code_unit = character.unicode();
            QVERIFY(code_unit == u'\n' || code_unit == u'\t' || (code_unit >= 0x20U && code_unit <= 0x7EU));
        }

        const QString c_path = QDir(temp_dir.path()).filePath(QStringLiteral("sanitized.c"));
        QVERIFY(StateExport::saveKerningC(c_path, special, 1, 1).isOk());
        const QString c_text = QString::fromUtf8(ReadWholeFile(c_path));
        QVERIFY(c_text.contains(QStringLiteral("U+000A")));
        QVERIFY(c_text.contains(QStringLiteral("U+0027")));
        QVERIFY(c_text.contains(QStringLiteral("U+005C")));
        QVERIFY(c_text.contains(QStringLiteral("U+002A"))); // '*'
        QVERIFY(c_text.contains(QStringLiteral("U+002F"))); // '/'
        QVERIFY(c_text.contains(QStringLiteral("U+00E9")));
        QVERIFY(c_text.contains(QStringLiteral("U+1F600")));
        for (const QChar character : c_text) {
            const char16_t code_unit = character.unicode();
            QVERIFY(code_unit == u'\n' || (code_unit >= 0x20U && code_unit <= 0x7EU));
        }
        VerifyC17SyntaxWithHostCompiler(c17_compiler, c_path);
    }

    // 6. Direct exporter error paths reject before touching disk.
    {
        vchar64::FontKerningTable disabled;
        vchar64::FontKerningTable empty_enabled;
        empty_enabled.enabled = true;
        vchar64::FontKerningTable valid;
        valid.enabled = true;
        valid.glyphs.push_back(vchar64::GlyphSpacingMetric { 0, 8U, U'A' });

        const auto assert_all_four_fail = [&](const QString& stem,
                                              const vchar64::FontKerningTable& kerning_table,
                                              int tile_width_chars,
                                              int tile_height_chars) {
            const QString raw_path = QDir(temp_dir.path()).filePath(stem + QStringLiteral(".bin"));
            const QString prg_path = QDir(temp_dir.path()).filePath(stem + QStringLiteral(".prg"));
            const QString asm_path = QDir(temp_dir.path()).filePath(stem + QStringLiteral(".s"));
            const QString c_path = QDir(temp_dir.path()).filePath(stem + QStringLiteral(".c"));

            const vchar64::Result<qint64> raw_result = StateExport::saveKerningRaw(
                raw_path,
                kerning_table,
                tile_width_chars,
                tile_height_chars);
            const vchar64::Result<qint64> prg_result = StateExport::saveKerningPRG(
                prg_path,
                kerning_table,
                tile_width_chars,
                tile_height_chars,
                0x5000U);
            const vchar64::Result<qint64> asm_result = StateExport::saveKerningAsm(
                asm_path,
                kerning_table,
                tile_width_chars,
                tile_height_chars);
            const vchar64::Result<qint64> c_result = StateExport::saveKerningC(
                c_path,
                kerning_table,
                tile_width_chars,
                tile_height_chars);

            QCOMPARE(raw_result.error().code, vchar64::ErrorCode::InvalidDimensions);
            QCOMPARE(prg_result.error().code, vchar64::ErrorCode::InvalidDimensions);
            QCOMPARE(asm_result.error().code, vchar64::ErrorCode::InvalidDimensions);
            QCOMPARE(c_result.error().code, vchar64::ErrorCode::InvalidDimensions);
            QVERIFY(!QFileInfo::exists(raw_path));
            QVERIFY(!QFileInfo::exists(prg_path));
            QVERIFY(!QFileInfo::exists(asm_path));
            QVERIFY(!QFileInfo::exists(c_path));
        };

        assert_all_four_fail(QStringLiteral("err_disabled"), disabled, 2, 2);
        assert_all_four_fail(QStringLiteral("err_empty"), empty_enabled, 2, 2);
        assert_all_four_fail(QStringLiteral("err_w0"), valid, 0, 2);
        assert_all_four_fail(QStringLiteral("err_w33"), valid, 33, 2);
        assert_all_four_fail(QStringLiteral("err_h0"), valid, 2, 0);
        assert_all_four_fail(QStringLiteral("err_h33"), valid, 2, 33);
    }

    // 7. ExportAssets fail-fast atomicity when !state.hasFontKerning(), plus happy-path State::export* dispatch.
    {
        QTemporaryDir clean_fail_dir;
        QVERIFY(clean_fail_dir.isValid());

        State no_kerning_state;
        SetupDistinctArbitraryOneByOneState(no_kerning_state, 4);
        QVERIFY(!no_kerning_state.hasFontKerning());

        State::ExportProperties export_properties = no_kerning_state.exportProperties();
        export_properties.features = static_cast<uint16_t>(
            State::EXPORT_FEATURE_CHARSET
            | State::EXPORT_FEATURE_MAP
            | State::EXPORT_FEATURE_TILES
            | State::EXPORT_FEATURE_KERNING);
        export_properties.addresses[5] = 0x5400U;

        const QString base_raw = QDir(clean_fail_dir.path()).filePath(QStringLiteral("font.bin"));
        const QString base_prg = QDir(clean_fail_dir.path()).filePath(QStringLiteral("font.prg"));
        const QString base_asm = QDir(clean_fail_dir.path()).filePath(QStringLiteral("font.s"));
        const QString base_c = QDir(clean_fail_dir.path()).filePath(QStringLiteral("font.c"));

        QCOMPARE(no_kerning_state.exportRaw(base_raw, export_properties).error().code, vchar64::ErrorCode::InvalidDimensions);
        QCOMPARE(no_kerning_state.exportPRG(base_prg, export_properties).error().code, vchar64::ErrorCode::InvalidDimensions);
        QCOMPARE(no_kerning_state.exportAsm(base_asm, export_properties).error().code, vchar64::ErrorCode::InvalidDimensions);
        QCOMPARE(no_kerning_state.exportC(base_c, export_properties).error().code, vchar64::ErrorCode::InvalidDimensions);
        QVERIFY2(
            QDir(clean_fail_dir.path()).entryList(QDir::Files).isEmpty(),
            "Fail-fast kerning check must prevent partial charset/map/tiles files on disk");

        // Now attach kerning and verify all 4 State::export* dispatch cleanly with addresses[5].
        QTemporaryDir ok_dir;
        QVERIFY(ok_dir.isValid());
        vchar64::FontKerningTable valid_kerning;
        valid_kerning.enabled = true;
        valid_kerning.glyphs = {
            vchar64::GlyphSpacingMetric { 0, 8U, U'A' },
            vchar64::GlyphSpacingMetric { 1, 7U, U'V' },
            vchar64::GlyphSpacingMetric { 2, 6U, U'I' },
            vchar64::GlyphSpacingMetric { 0, 8U, U'T' },
        };
        valid_kerning.setPairDelta(0U, 1U, -3);
        no_kerning_state.setFontKerningDirect(valid_kerning);

        State::ExportProperties kerning_only_export_properties = export_properties;
        kerning_only_export_properties.features = static_cast<uint16_t>(State::EXPORT_FEATURE_KERNING);
        kerning_only_export_properties.addresses[5] = 0x5678U;

        const QString ok_raw = QDir(ok_dir.path()).filePath(QStringLiteral("demo.bin"));
        const QString ok_prg = QDir(ok_dir.path()).filePath(QStringLiteral("demo.prg"));
        const QString ok_asm = QDir(ok_dir.path()).filePath(QStringLiteral("demo.s"));
        const QString ok_c = QDir(ok_dir.path()).filePath(QStringLiteral("demo.c"));

        QVERIFY(no_kerning_state.exportRaw(ok_raw, kerning_only_export_properties).isOk());
        QVERIFY(no_kerning_state.exportPRG(ok_prg, kerning_only_export_properties).isOk());
        QVERIFY(no_kerning_state.exportAsm(ok_asm, kerning_only_export_properties).isOk());
        QVERIFY(no_kerning_state.exportC(ok_c, kerning_only_export_properties).isOk());

        const QByteArray prg_disk_bytes = ReadWholeFile(QDir(ok_dir.path()).filePath(QStringLiteral("demo-kerning.prg")));
        QVERIFY(prg_disk_bytes.size() > 2);
        QCOMPARE(
            qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(prg_disk_bytes.constData())),
            uint16_t { 0x5678U });
        QVERIFY(QFileInfo::exists(QDir(ok_dir.path()).filePath(QStringLiteral("demo-kerning.bin"))));
        QVERIFY(QFileInfo::exists(QDir(ok_dir.path()).filePath(QStringLiteral("demo-kerning.s"))));
        QVERIFY(QFileInfo::exists(QDir(ok_dir.path()).filePath(QStringLiteral("demo-kerning.c"))));
        VerifyC17SyntaxWithHostCompiler(
            c17_compiler,
            QDir(ok_dir.path()).filePath(QStringLiteral("demo-kerning.c")));
    }
}

void TestFontKerning::testOpticalKerningMixedPerCharDefMulticolorSubCells()
{
    // 2x1 tile in CHARACTER_MODE_MULTICOLOR + FOREGROUND_COLOR_PER_CHAR_DEF:
    // sub-cell (0, 0) uses char 0 with Hi-Res color 1 (1bpp ink at x=7 -> 0x01),
    // sub-cell (1, 0) uses char 1 with Multicolor color 9 (2bpp pair `10` at x=8..9 -> 0x80).
    // Even though lead sub-cell (0, 0) is Hi-Res, sub-cell (1, 0) must decode as 2bpp
    // (spanning x=7..9 -> inkWidth=3) and snap odd trackingPx=1 up to 2 -> advanceWidth=5.
    State state;
    State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(256);
    WriteCharGlyph(charset, 0, State::CharGlyph { 0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U });
    WriteCharGlyph(charset, 1, State::CharGlyph { 0x80U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U });

    const State::TileProperties tile_properties { QSize(2, 1), 1, State::TILE_LAYOUT_ARBITRARY, 1 };
    QVERIFY(state.assignImportedBuffers(
        charset,
        State::makeDefaultTileColorsBuffer(),
        QSize(1, 1),
        { State::MapBuffer { 0U } },
        { },
        tile_properties,
        BuildContiguousTileTable(1, 2, 1),
        State::CHARACTER_MODE_MULTICOLOR));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR_DEF);
    state.setCharColorDirect(0, 1U); // Hi-Res (< 8)
    state.setCharColorDirect(1, 9U); // Multicolor (>= 8)

    vchar64::OpticalKerningOptions options;
    options.trackingPx = 1;
    const vchar64::OpticalKerningResult result = vchar64::computeOpticalFontKerning(state, options);
    QCOMPARE(result.table.glyphs.size(), size_t { 1U });
    QCOMPARE(result.table.glyphs[0].leftMargin, int16_t { 7 });
    QCOMPARE(result.table.glyphs[0].advanceWidth, uint16_t { 5U });
}

void TestFontKerning::testOpticalKerningEightPxBitmapAndCharCellModes()
{
    // 1. 4x4 (32x32 px) Hi-Res fixture highlighting the exact differences between
    //    kEightPxBitmap (pixel-row clearance for ORA blits) and kEightPxCharCell
    //    (8x8 character-cell non-collision for pure VIC-II Screen RAM text mode).
    {
        State state;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(256);
        constexpr int kTileCount = 7;
        constexpr int kTileWidthChars = 4;
        constexpr int kTileHeightChars = 4;
        constexpr int kTileArea = kTileWidthChars * kTileHeightChars;

        // Tile 0: 'T' left-aligned: crossbar y=0..3 x=0..21 (cols 0..2), stem y=4..31 x=8..13 (col 1).
        FillOneBppRect(charset, 0 * kTileArea, kTileWidthChars, 0, 0, 21, 3);
        FillOneBppRect(charset, 0 * kTileArea, kTileWidthChars, 8, 4, 13, 31);

        // Tile 1: 'A' left-aligned with completely blank cell (col 0, row 0):
        //   sub_y=0 (y=0..7): apex x=8..15 (col 1 only -> col 0 is BLANK!)
        //   sub_y=1..3 (y=8..31): body x=0..21 (cols 0..2).
        //   Cleanly interlocks with 'T' by -8 px in BOTH kEightPxBitmap AND kEightPxCharCell!
        FillOneBppRect(charset, 1 * kTileArea, kTileWidthChars, 8, 0, 15, 7);
        FillOneBppRect(charset, 1 * kTileArea, kTileWidthChars, 0, 8, 21, 31);

        // Tile 2: 'o' left-aligned starting at y=6..31, x=0..15 (cols 0..1):
        //   Pixels at y=6..7 fall inside cell row sub_y=0!
        //   - kEightPxBitmap: T crossbar (y=0..3, dilated y<=5) does NOT overlap y=6..31 -> tucks -8 px!
        //   - kEightPxCharCell: both T (col 2) and o (col 0) occupy cell row sub_y=0 -> blocked (0 px)!
        FillOneBppRect(charset, 2 * kTileArea, kTileWidthChars, 0, 6, 15, 31);

        // Tile 3: 'I' left-aligned narrow glyph x=0..5, y=0..31 -> leftMargin=0, advance=8 (1 char col).
        FillOneBppRect(charset, 3 * kTileArea, kTileWidthChars, 0, 0, 5, 31);

        // Tile 4: 'i' centered narrow glyph x=13..18, y=0..31 (straddles col 1/2 seam):
        //   leftMargin snaps down to 8 (skips blank col 0), occupied=18-8+1+1=12 -> advance=16 (2 cols).
        FillOneBppRect(charset, 4 * kTileArea, kTileWidthChars, 13, 0, 18, 31);

        // Tile 5: ' ' blank Space -> advance snapped to exact multiple of 8 (>= 8).

        // Tile 6: 'L' left-aligned: vertical stem y=0..23 x=0..5 (col 0), bottom foot y=24..31 x=0..21 (cols 0..2).
        //   Followed by 'T' (crossbar y=0..3, stem y=4..31 x=8..13 -> col 0 blank on sub_y=1..3):
        //   On sub_y=0..2, L only occupies col 0; on sub_y=3, T only occupies col 1 (col 0 blank) ->
        //   'L' (advance=24) + 'T' tucks by -8 px (or -16 px if room! Here col 2 of L on sub_y=3 vs col 1 of T -> (2+1-1)*8=16 -> -8 px!).
        FillOneBppRect(charset, 6 * kTileArea, kTileWidthChars, 0, 0, 5, 23);
        FillOneBppRect(charset, 6 * kTileArea, kTileWidthChars, 0, 24, 21, 31);

        const State::TileProperties tile_properties {
            QSize(kTileWidthChars, kTileHeightChars),
            1,
            State::TILE_LAYOUT_ARBITRARY,
            kTileCount
        };
        QVERIFY(state.assignImportedBuffers(
            charset,
            State::makeDefaultTileColorsBuffer(),
            QSize(4, 2),
            { State::MapBuffer(8U, uint16_t { 0U }) },
            { },
            tile_properties,
            BuildContiguousTileTable(kTileCount, kTileWidthChars, kTileHeightChars),
            State::CHARACTER_MODE_HIRES));

        const std::vector<char32_t> labels = { U'T', U'A', U'o', U'I', U'i', U' ', U'L' };

        // A. kEightPxBitmap mode.
        vchar64::OpticalKerningOptions bitmap_options;
        bitmap_options.trackingPx = 1;
        bitmap_options.gridAlignment = vchar64::FontKerningGridAlignment::kEightPxBitmap;
        const vchar64::OpticalKerningResult bitmap_result = vchar64::computeOpticalFontKerning(state, bitmap_options, &labels);

        QVERIFY(bitmap_result.table.enabled);
        for (const vchar64::GlyphSpacingMetric& glyph : bitmap_result.table.glyphs) {
            QCOMPARE(static_cast<int>(glyph.leftMargin) % 8, 0);
            QCOMPARE(static_cast<int>(glyph.advanceWidth) % 8, 0);
            QVERIFY(glyph.advanceWidth >= 8U);
        }
        for (const vchar64::KerningPair& pair : bitmap_result.table.pairs) {
            QCOMPARE(static_cast<int>(pair.deltaPx) % 8, 0);
            QVERIFY(pair.deltaPx < 0);
        }

        // Verify per-glyph snapped leftMargins and advances.
        QCOMPARE(bitmap_result.table.glyphs[0], (vchar64::GlyphSpacingMetric { 0, 24U, U'T' }));
        QCOMPARE(bitmap_result.table.glyphs[1], (vchar64::GlyphSpacingMetric { 0, 24U, U'A' }));
        QCOMPARE(bitmap_result.table.glyphs[2], (vchar64::GlyphSpacingMetric { 0, 24U, U'o' }));
        QCOMPARE(bitmap_result.table.glyphs[3], (vchar64::GlyphSpacingMetric { 0, 8U, U'I' }));
        QCOMPARE(bitmap_result.table.glyphs[4], (vchar64::GlyphSpacingMetric { 8, 16U, U'i' }));
        QCOMPARE(bitmap_result.table.glyphs[5].leftMargin, int16_t { 0 });
        QCOMPARE(bitmap_result.table.glyphs[5].advanceWidth, uint16_t { 8U });
        QCOMPARE(bitmap_result.table.glyphs[6], (vchar64::GlyphSpacingMetric { 0, 24U, U'L' }));

        // 'T' + 'A' tucks -8 px; 'T' + 'o' tucks -8 px in Bitmap ORA mode; 'L' + 'T' tucks -8 px.
        QCOMPARE(bitmap_result.table.pairDelta(0U, 1U), int16_t { -8 });
        QCOMPARE(bitmap_result.table.pairDelta(0U, 2U), int16_t { -8 });
        QCOMPARE(bitmap_result.table.pairDelta(6U, 0U), int16_t { -8 });
        // 1-char-wide 'I' (advance=8) never tucks to 0 advance.
        QCOMPARE(bitmap_result.table.pairDelta(3U, 1U), int16_t { 0 });

        // B. kEightPxCharCell mode.
        vchar64::OpticalKerningOptions cell_options = bitmap_options;
        cell_options.gridAlignment = vchar64::FontKerningGridAlignment::kEightPxCharCell;
        const vchar64::OpticalKerningResult cell_result = vchar64::computeOpticalFontKerning(state, cell_options, &labels);

        QVERIFY(cell_result.table.enabled);
        for (const vchar64::GlyphSpacingMetric& glyph : cell_result.table.glyphs) {
            QCOMPARE(static_cast<int>(glyph.leftMargin) % 8, 0);
            QCOMPARE(static_cast<int>(glyph.advanceWidth) % 8, 0);
            QVERIFY(glyph.advanceWidth >= 8U);
        }
        for (const vchar64::KerningPair& pair : cell_result.table.pairs) {
            QCOMPARE(static_cast<int>(pair.deltaPx) % 8, 0);
            QVERIFY(pair.deltaPx < 0);
        }

        // 'T' + 'A' still cleanly interlocks by -8 px (zero 8x8 cell collisions!).
        QCOMPARE(cell_result.table.pairDelta(0U, 1U), int16_t { -8 });
        // 'L' + 'T' still cleanly interlocks by -8 px (zero 8x8 cell collisions!).
        QCOMPARE(cell_result.table.pairDelta(6U, 0U), int16_t { -8 });
        // 'T' + 'o' is BLOCKED (0 px) in Char-Cell mode because both occupy cell row sub_y=0!
        QCOMPARE(cell_result.table.pairDelta(0U, 2U), int16_t { 0 });

        // C. minAbsDeltaPx = 16 filters out -8 px pairs cleanly.
        vchar64::OpticalKerningOptions strict_options = bitmap_options;
        strict_options.minAbsDeltaPx = 16;
        const vchar64::OpticalKerningResult strict_result = vchar64::computeOpticalFontKerning(state, strict_options, &labels);
        QCOMPARE(strict_result.table.pairDelta(0U, 1U), int16_t { 0 });
        QCOMPARE(strict_result.table.pairDelta(0U, 2U), int16_t { 0 });
    }

    // 2. Extended Color Mode (ECM): non-zero background bank in an empty-foreground cell
    //    must count as an occupied 8x8 cell in kEightPxCharCell so Screen RAM tiles do not clobber it.
    {
        State ecm_state;
        State::CharsetBuffer charset = State::makeDefaultCharsetBuffer(256);
        // Char 0: blank. Char 1: solid block (0xFF).
        WriteCharGlyph(charset, 1, State::CharGlyph { 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU });

        // 2x2 Arbitrary ECM tiles:
        // Tile 0: (0,0)=char 1, (1,0)=char 1, (0,1)=char 1, (1,1)=char 0 (blank, bank 0).
        // Tile 1: (0,0)=char 64 (blank glyph 0, BUT ECM bank 1!), (1,0)=char 1, (0,1)=char 1, (1,1)=char 1.
        const std::vector<uint16_t> tile_table = {
            1U,
            1U,
            1U,
            0U,
            64U,
            1U,
            1U,
            1U,
        };
        const State::TileProperties tile_properties { QSize(2, 2), 1, State::TILE_LAYOUT_ARBITRARY, 2 };
        QVERIFY(ecm_state.assignImportedBuffers(
            charset,
            State::makeDefaultTileColorsBuffer(),
            QSize(2, 1),
            { State::MapBuffer { 0U, 1U } },
            { },
            tile_properties,
            tile_table,
            State::CHARACTER_MODE_EXTENDED_COLOR));

        vchar64::OpticalKerningOptions ecm_cell_options;
        ecm_cell_options.trackingPx = 0;
        ecm_cell_options.gridAlignment = vchar64::FontKerningGridAlignment::kEightPxCharCell;
        const vchar64::OpticalKerningResult ecm_result = vchar64::computeOpticalFontKerning(ecm_state, ecm_cell_options);

        // Because Tile 1's (0,0) has ECM bank 1 (char 64), it occupies col 0 on sub_y=0;
        // Tile 0 + Tile 1 MUST NOT tuck by -8 px!
        QCOMPARE(ecm_result.table.glyphs[1].leftMargin, int16_t { 0 });
        QCOMPARE(ecm_result.table.glyphs[1].advanceWidth, uint16_t { 16U });
        QCOMPARE(ecm_result.table.pairDelta(0U, 1U), int16_t { 0 });
    }
}

void TestFontKerning::testMapSampleTextRespectsCustomKeyMaps()
{
    State state;
    vchar64::FontKerningTable unlabeled_table;
    unlabeled_table.enabled = true;
    unlabeled_table.glyphs.assign(256U, vchar64::GlyphSpacingMetric { 0, 8U, 0U });

    // 1. Default C64 Upper/Graphics mapping keeps 'A'..'Z' -> 1..26 via utilsAsciiToScreenCode().
    QString alphabet;
    std::vector<uint16_t> expected_alphabet;
    expected_alphabet.reserve(26U);
    for (int offset = 0; offset < 26; ++offset) {
        alphabet.append(QChar(static_cast<char16_t>(u'A' + offset)));
        expected_alphabet.push_back(static_cast<uint16_t>(1 + offset));
    }
    QCOMPARE(
        vchar64::mapSampleTextToTiles(state, unlabeled_table, alphabet),
        expected_alphabet);

    // 2. C64 Lower/Upper keymap maps 'A' -> 65 and 'a' -> 1 (must NOT bypass to 1..26).
    vchar64::KeyMapConfig lower_cfg;
    lower_cfg.preset = vchar64::KeyMapPreset::kC64LowerScreen;
    state.setKeyMapConfigDirect(lower_cfg);
    QCOMPARE(
        vchar64::mapSampleTextToTiles(state, unlabeled_table, QStringLiteral("Aa")),
        (std::vector<uint16_t> { 65U, 1U }));

    // 3. Standard ASCII 1:1 keymap maps 'A' -> 65, 'Z' -> 90.
    vchar64::KeyMapConfig ascii_cfg;
    ascii_cfg.preset = vchar64::KeyMapPreset::kAsciiIdentity;
    state.setKeyMapConfigDirect(ascii_cfg);
    QCOMPARE(
        vchar64::mapSampleTextToTiles(state, unlabeled_table, QStringLiteral("AZ")),
        (std::vector<uint16_t> { 65U, 90U }));

    // 4. User custom keymap maps 'A' -> custom screen code 123.
    vchar64::KeyMapConfig custom_cfg;
    custom_cfg.preset = vchar64::KeyMapPreset::kUserCustom;
    custom_cfg.customTable = vchar64::BuildKeyMapPresetTable(vchar64::KeyMapPreset::kC64UpperScreen);
    custom_cfg.customTable[static_cast<size_t>('A')] = 123U;
    state.setKeyMapConfigDirect(custom_cfg);
    QCOMPARE(
        vchar64::mapSampleTextToTiles(state, unlabeled_table, QStringLiteral("A")),
        (std::vector<uint16_t> { 123U }));
}

QTEST_GUILESS_MAIN(TestFontKerning)
#include "tst_fontkerning.moc"
