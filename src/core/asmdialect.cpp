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

namespace vchar64 {

namespace {

    constexpr std::array<AsmDialectSpec, 6> kDialectSpecs { {
        { "default", "Default (Generic)", "; ", ".byte ", ".word ", "", true },
        { "kickasm", "KickAssembler", "// ", ".byte ", ".word ", ".const ", true },
        { "ca65", "ca65 (cc65)", "; ", ".byte ", ".word ", "", true },
        { "acme", "ACME", "; ", "!byte ", "!word ", "", false },
        { "64tass", "64tass", "; ", ".byte ", ".word ", "", false },
        { "dasm", "DASM", "; ", "    dc.b ", "    dc.w ", "", true },
    } };

    constexpr size_t kMaxRunLength = 127U;

} // namespace

const AsmDialectSpec& GetAsmDialectSpec(AsmDialect dialect) noexcept
{
    const size_t idx = static_cast<size_t>(dialect);
    if (idx < kDialectSpecs.size()) {
        return kDialectSpecs[idx];
    }
    return kDialectSpecs[0];
}

bool ParseAsmDialectName(const QString& name, AsmDialect* out_dialect) noexcept
{
    if (out_dialect == nullptr) {
        return false;
    }
    const QString lowered = name.trimmed().toLower();
    if (lowered == QLatin1StringView("default") || lowered == QLatin1StringView("generic")) {
        *out_dialect = AsmDialect::kDefault;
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
    if (lowered == QLatin1StringView("64tass") || lowered == QLatin1StringView("tass")) {
        *out_dialect = AsmDialect::k64tass;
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
    std::vector<uint8_t> out;
    if (input == nullptr || size == 0U) {
        out.push_back(0x00U);
        return out;
    }

    out.reserve(size + (size / kMaxRunLength) + 2U);
    size_t pos = 0U;
    while (pos < size) {
        // Measure identical-byte run starting at `pos`.
        size_t run_len = 1U;
        while (pos + run_len < size && run_len < kMaxRunLength && input[pos + run_len] == input[pos]) {
            ++run_len;
        }

        // Encode runs of >= 3 identical bytes as a repeat packet (2 bytes vs >= 3 literal bytes).
        if (run_len >= 3U) {
            const uint8_t header = static_cast<uint8_t>(256U - run_len);
            out.push_back(header);
            out.push_back(input[pos]);
            pos += run_len;
            continue;
        }

        // Accumulate non-repeating bytes into a literal packet up to 127 bytes.
        const size_t lit_start = pos;
        size_t lit_len = 0U;
        while (pos < size && lit_len < kMaxRunLength) {
            if (pos + 2U < size && input[pos] == input[pos + 1U] && input[pos] == input[pos + 2U]) {
                break;
            }
            ++pos;
            ++lit_len;
        }
        out.push_back(static_cast<uint8_t>(lit_len));
        for (size_t i = 0U; i < lit_len; ++i) {
            out.push_back(input[lit_start + i]);
        }
    }

    out.push_back(0x00U);
    return out;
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
    size_t pos = 0U;
    bool saw_sentinel = false;

    while (pos < size) {
        const uint8_t header = input[pos++];
        if (header == 0x00U) {
            saw_sentinel = true;
            break;
        }
        if (header == 0x80U) {
            // 0x80 is undefined in signed-header RLE (represents -128).
            return false;
        }
        if ((header & 0x80U) == 0U) {
            const size_t lit_count = static_cast<size_t>(header);
            if (pos + lit_count > size || decoded.size() + lit_count > max_output_bytes) {
                return false;
            }
            decoded.insert(decoded.end(), input + pos, input + pos + lit_count);
            pos += lit_count;
        } else {
            const size_t rep_count = 256U - static_cast<size_t>(header);
            if (pos >= size || decoded.size() + rep_count > max_output_bytes) {
                return false;
            }
            const uint8_t value = input[pos++];
            decoded.insert(decoded.end(), rep_count, value);
        }
    }

    if (!saw_sentinel || pos != size) {
        return false;
    }

    *out_decoded = std::move(decoded);
    return true;
}

} // namespace vchar64
