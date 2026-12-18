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

// Shared little-endian binary serialization helpers and printable-ASCII name
// sanitizers used by v6 project metadata chunks.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

#include <QByteArray>
#include <QChar>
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

} // namespace vchar64

#endif // VCHAR64_CORE_BINARYIO_H_
