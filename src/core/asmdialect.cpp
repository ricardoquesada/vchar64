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

#include "core/asmdialect.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include <QLatin1Char>
#include <QLatin1StringView>
#include <QString>
#include <QtGlobal>

namespace vchar64 {

namespace {

    // Formatting rules indexed by AsmDialect enum value.
    constexpr std::array<AsmDialectSpec, 5> kDialectSpecs { {
        { "64tass", "64tass", "; ", ".byte ", ".word ", "", false },
        { "kickasm", "KickAssembler", "// ", ".byte ", ".word ", ".const ", true },
        { "ca65", "ca65 (cc65)", "; ", ".byte ", ".word ", "", true },
        { "acme", "ACME", "; ", "!byte ", "!word ", "", false },
        { "dasm", "DASM", "; ", "    dc.b ", "    dc.w ", "", true },
    } };

    // Maximum literal or repeat run length encodable in a signed 8-bit RLE header.
    constexpr size_t kMaxRunLength = 127U;

} // namespace

const AsmDialectSpec& GetAsmDialectSpec(AsmDialect dialect) noexcept
{
    const size_t dialect_index = static_cast<size_t>(dialect);
    if (dialect_index < kDialectSpecs.size()) {
        return kDialectSpecs[dialect_index];
    }
    return kDialectSpecs[0];
}

bool ParseAsmDialectName(const QString& name, AsmDialect* out_dialect) noexcept
{
    if (out_dialect == nullptr) {
        return false;
    }
    const QString lowered = name.trimmed().toLower();
    if (lowered == QLatin1StringView("64tass") || lowered == QLatin1StringView("tass")) {
        *out_dialect = AsmDialect::k64tass;
        return true;
    }
    if (lowered == QLatin1StringView("kickasm") || lowered == QLatin1StringView("kickassembler")) {
        *out_dialect = AsmDialect::kKickAssembler;
        return true;
    }
    if (lowered == QLatin1StringView("ca65") || lowered == QLatin1StringView("cc65")) {
        *out_dialect = AsmDialect::kCa65;
        return true;
    }
    if (lowered == QLatin1StringView("acme")) {
        *out_dialect = AsmDialect::kAcme;
        return true;
    }
    if (lowered == QLatin1StringView("dasm")) {
        *out_dialect = AsmDialect::kDasm;
        return true;
    }
    return false;
}

bool ParseMapExportOrderName(const QString& name, MapExportOrder* out_order) noexcept
{
    if (out_order == nullptr) {
        return false;
    }
    const QString lowered = name.trimmed().toLower();
    if (lowered == QLatin1StringView("row-major") || lowered == QLatin1StringView("row")) {
        *out_order = MapExportOrder::kRowMajor;
        return true;
    }
    if (lowered == QLatin1StringView("column-major") || lowered == QLatin1StringView("col-major")
        || lowered == QLatin1StringView("column")) {
        *out_order = MapExportOrder::kColumnMajor;
        return true;
    }
    if (lowered == QLatin1StringView("room-sliced") || lowered == QLatin1StringView("rooms")
        || lowered == QLatin1StringView("room")) {
        *out_order = MapExportOrder::kRoomSliced;
        return true;
    }
    return false;
}

QString FormatAsmHexConst(AsmDialect dialect, const QString& name, uint32_t value, int hex_digits)
{
    const AsmDialectSpec& spec = GetAsmDialectSpec(dialect);
    return QString::fromLatin1(spec.constPrefix) + name + QStringLiteral(" = $")
        + QString::number(value, 16).rightJustified(std::max(1, hex_digits), QLatin1Char('0'));
}

QString FormatAsmDecConst(AsmDialect dialect, const QString& name, size_t value)
{
    const AsmDialectSpec& spec = GetAsmDialectSpec(dialect);
    return QString::fromLatin1(spec.constPrefix) + name + QStringLiteral(" = ")
        + QString::number(static_cast<qulonglong>(value));
}

QString FormatAsmLabel(AsmDialect dialect, const QString& label)
{
    const AsmDialectSpec& spec = GetAsmDialectSpec(dialect);
    return spec.labelColon ? (label + QLatin1Char(':')) : label;
}

std::vector<uint8_t> EncodeRle(const uint8_t* input, size_t size)
{
    std::vector<uint8_t> encoded;
    if (input == nullptr || size == 0U) {
        encoded.push_back(0x00U);
        return encoded;
    }

    encoded.reserve(size + (size / kMaxRunLength) + 2U);
    size_t offset = 0U;
    while (offset < size) {
        // Measure identical-byte run starting at `offset`.
        size_t run_length = 1U;
        while (offset + run_length < size && run_length < kMaxRunLength
            && input[offset + run_length] == input[offset]) {
            ++run_length;
        }

        // Encode runs of >= 3 identical bytes as a repeat packet (2 bytes vs >= 3 literal bytes).
        if (run_length >= 3U) {
            const uint8_t header = static_cast<uint8_t>(256U - run_length);
            encoded.push_back(header);
            encoded.push_back(input[offset]);
            offset += run_length;
            continue;
        }

        // Accumulate non-repeating bytes into a literal packet up to 127 bytes.
        const size_t literal_start = offset;
        size_t literal_length = 0U;
        while (offset < size && literal_length < kMaxRunLength) {
            if (offset + 2U < size && input[offset] == input[offset + 1U]
                && input[offset] == input[offset + 2U]) {
                break;
            }
            ++offset;
            ++literal_length;
        }
        encoded.push_back(static_cast<uint8_t>(literal_length));
        for (size_t i = 0U; i < literal_length; ++i) {
            encoded.push_back(input[literal_start + i]);
        }
    }

    encoded.push_back(0x00U);
    return encoded;
}

std::vector<uint8_t> EncodeRle(const std::vector<uint8_t>& input)
{
    return EncodeRle(input.data(), input.size());
}

bool DecodeRle(
    const uint8_t* input,
    size_t size,
    std::vector<uint8_t>* out_decoded,
    size_t max_output_bytes)
{
    if (out_decoded == nullptr || input == nullptr || size == 0U) {
        return false;
    }

    std::vector<uint8_t> decoded;
    size_t offset = 0U;
    bool saw_sentinel = false;

    while (offset < size) {
        const uint8_t header = input[offset++];
        if (header == 0x00U) {
            saw_sentinel = true;
            break;
        }
        if (header == 0x80U) {
            // 0x80 is undefined in signed-header RLE (represents -128).
            return false;
        }
        if ((header & 0x80U) == 0U) {
            const size_t literal_count = static_cast<size_t>(header);
            if (offset + literal_count > size || decoded.size() + literal_count > max_output_bytes) {
                return false;
            }
            decoded.insert(decoded.end(), input + offset, input + offset + literal_count);
            offset += literal_count;
        } else {
            const size_t repeat_count = 256U - static_cast<size_t>(header);
            if (offset >= size || decoded.size() + repeat_count > max_output_bytes) {
                return false;
            }
            const uint8_t value = input[offset++];
            decoded.insert(decoded.end(), repeat_count, value);
        }
    }

    if (!saw_sentinel || offset != size) {
        return false;
    }

    *out_decoded = std::move(decoded);
    return true;
}

} // namespace vchar64
