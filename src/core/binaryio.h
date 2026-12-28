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

#ifndef VCHAR64_CORE_BINARYIO_H_
#define VCHAR64_CORE_BINARYIO_H_

// Shared little-endian binary serialization helpers, QIODevice exact-read
// wrappers, printable-ASCII name and macro-identifier sanitizers, and flat
// map/tile-table indexing primitives (`vchar64_core`).

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

#include <QByteArray>
#include <QChar>
#include <QIODevice>
#include <QLatin1Char>
#include <QString>
#include <QtTypes>

namespace vchar64 {

// Appends `value` as two little-endian bytes to `out_buffer`.
inline void AppendUint16Le(QByteArray& out_buffer, uint16_t value)
{
    const unsigned int raw = static_cast<unsigned int>(value);
    const std::array<char, 2> buffer {
        static_cast<char>(static_cast<uint8_t>(raw & 0xFFU)),
        static_cast<char>(static_cast<uint8_t>((raw >> 8U) & 0xFFU)),
    };
    out_buffer.append(buffer.data(), static_cast<qsizetype>(buffer.size()));
}

// Reads one byte from `payload` at `offset` into `*out_value` and advances
// `offset` by 1. Returns false if `out_value` is null or no bytes remain.
[[nodiscard]] inline bool ReadUint8(
    const QByteArray& payload,
    size_t& offset,
    uint8_t* out_value) noexcept
{
    if (out_value == nullptr) {
        return false;
    }
    const size_t payload_size = static_cast<size_t>(payload.size());
    if (offset >= payload_size) {
        return false;
    }
    *out_value = static_cast<uint8_t>(static_cast<unsigned char>(payload.constData()[offset]));
    offset += 1U;
    return true;
}

// Reads a 16-bit little-endian unsigned integer from `payload` at `offset`
// into `*out_value` and advances `offset` by 2. Returns false if `out_value`
// is null or fewer than two bytes remain.
[[nodiscard]] inline bool ReadUint16Le(
    const QByteArray& payload,
    size_t& offset,
    uint16_t* out_value) noexcept
{
    if (out_value == nullptr) {
        return false;
    }
    const size_t payload_size = static_cast<size_t>(payload.size());
    if (offset > payload_size || payload_size - offset < 2U) {
        return false;
    }
    const unsigned int low = static_cast<unsigned int>(
        static_cast<unsigned char>(payload.constData()[offset]));
    const unsigned int high = static_cast<unsigned int>(
        static_cast<unsigned char>(payload.constData()[offset + 1U]));
    *out_value = static_cast<uint16_t>(low | (high << 8U));
    offset += 2U;
    return true;
}

// Filters `raw_name` to printable ASCII characters (`0x20..0x7E`), trims
// leading and trailing whitespace, and caps the result to `max_length`
// characters. Returns an empty string when `max_length <= 0`.
[[nodiscard]] inline QString SanitizePrintableAsciiName(const QString& raw_name, int max_length)
{
    if (max_length <= 0) {
        return QString();
    }
    const qsizetype max_chars = static_cast<qsizetype>(max_length);
    QString filtered;
    filtered.reserve(std::min<qsizetype>(raw_name.size(), max_chars));
    for (const QChar character : raw_name) {
        const unsigned int code = static_cast<unsigned int>(character.unicode());
        if (code >= 0x20U && code <= 0x7EU) {
            filtered.append(character);
        }
    }
    filtered = filtered.trimmed();
    if (filtered.size() > max_chars) {
        filtered.truncate(max_chars);
        filtered = filtered.trimmed();
    }
    return filtered;
}

// Filters `raw_name` to printable ASCII bytes (`0x20..0x7E`), trims leading
// and trailing whitespace, and caps the result to `max_bytes` bytes.
[[nodiscard]] inline QByteArray SanitizePrintableAsciiBytes(const QString& raw_name, size_t max_bytes)
{
    if (max_bytes == 0U) {
        return QByteArray();
    }
    const int capped_length = static_cast<int>(
        std::min<size_t>(max_bytes, static_cast<size_t>(std::numeric_limits<int>::max())));
    return SanitizePrintableAsciiName(raw_name, capped_length).toLatin1();
}

// Converts a printable-ASCII `sanitized_name` into an uppercase `UPPER_SNAKE`
// identifier body (alphanumeric runs separated by single `_` characters).
// Returns an empty string when `sanitized_name` contains no ASCII letters or digits.
[[nodiscard]] inline QString FormatMacroIdentifierSuffix(const QString& sanitized_name)
{
    QString suffix;
    suffix.reserve(sanitized_name.size());
    bool last_was_underscore = false;
    for (const QChar character : sanitized_name) {
        const unsigned int code = static_cast<unsigned int>(character.unicode());
        const bool is_alpha = (code >= 'A' && code <= 'Z') || (code >= 'a' && code <= 'z');
        const bool is_digit = (code >= '0' && code <= '9');
        if (is_alpha || is_digit) {
            suffix.append(character.toUpper());
            last_was_underscore = false;
        } else if (!last_was_underscore && !suffix.isEmpty()) {
            suffix.append(QLatin1Char('_'));
            last_was_underscore = true;
        }
    }
    while (suffix.endsWith(QLatin1Char('_'))) {
        suffix.chop(1);
    }
    return suffix;
}

// Ensures `device` is open for reading without reopening already-open streams.
// Returns true when `device` is open and readable.
[[nodiscard]] inline bool EnsureOpenReadOnly(QIODevice& device)
{
    if (device.isOpen()) {
        return device.isReadable();
    }
    return device.open(QIODevice::ReadOnly);
}

// Reads exactly `byte_count` bytes into `destination`, returning false on
// negative counts, EOF, or short reads.
[[nodiscard]] inline bool ReadExactBytes(QIODevice& device, void* destination, qint64 byte_count)
{
    if (byte_count < 0) {
        return false;
    }
    if (byte_count == 0) {
        return true;
    }
    return device.read(static_cast<char*>(destination), byte_count) == byte_count;
}

// Returns the row-major flat buffer index for `(x, y)` in a map of width
// `map_width`.
[[nodiscard]] constexpr size_t MapLinearIndex(int x, int y, int map_width) noexcept
{
    return static_cast<size_t>(y) * static_cast<size_t>(map_width) + static_cast<size_t>(x);
}

// Returns the row-major flat element index inside a tile table for
// `(tile_index, sub_x, sub_y)`.
[[nodiscard]] constexpr size_t TileTableOffset(
    int tile_index,
    int sub_x,
    int sub_y,
    int tile_width,
    int tile_height) noexcept
{
    return (static_cast<size_t>(tile_index) * static_cast<size_t>(tile_height)
               + static_cast<size_t>(sub_y))
        * static_cast<size_t>(tile_width)
        + static_cast<size_t>(sub_x);
}

} // namespace vchar64

#endif // VCHAR64_CORE_BINARYIO_H_
