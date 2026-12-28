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

#include "core/keymap.h"

#include <array>
#include <cstddef>
#include <cstdint>

#include <QByteArray>
#include <QLatin1Char>
#include <QLatin1String>
#include <QList>
#include <QString>
#include <Qt>
#include <QtTypes>

#include "core/binaryio.h"

namespace {

constexpr uint8_t kKeyMapChunkVersion = 1U;

// Contiki PETSCII table (matches `utils.cpp`).
// clang-format off
constexpr std::array<uint8_t, 128> kAsciiToPetscii = {
    0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,
    0x14,0x09,0x0d,0x11,0x93,0x0a,0x0e,0x0f,
    0x10,0x0b,0x12,0x13,0x08,0x15,0x16,0x17,
    0x18,0x19,0x1a,0x1b,0x1c,0x1d,0x1e,0x1f,
    0x20,0x21,0x22,0x23,0x24,0x25,0x26,0x27,
    0x28,0x29,0x2a,0x2b,0x2c,0x2d,0x2e,0x2f,
    0x30,0x31,0x32,0x33,0x34,0x35,0x36,0x37,
    0x38,0x39,0x3a,0x3b,0x3c,0x3d,0x3e,0x3f,
    0x40,0xc1,0xc2,0xc3,0xc4,0xc5,0xc6,0xc7,
    0xc8,0xc9,0xca,0xcb,0xcc,0xcd,0xce,0xcf,
    0xd0,0xd1,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,
    0xd8,0xd9,0xda,0x5b,0x5c,0x5d,0x5e,0x5f,
    0xc0,0x41,0x42,0x43,0x44,0x45,0x46,0x47,
    0x48,0x49,0x4a,0x4b,0x4c,0x4d,0x4e,0x4f,
    0x50,0x51,0x52,0x53,0x54,0x55,0x56,0x57,
    0x58,0x59,0x5a,0xdb,0xdd,0xdd,0x5e,0xdf,
};
// clang-format on

// Converts a PETSCII byte value to its corresponding C64 VIC-II screen code.
[[nodiscard]] constexpr uint8_t PetsciiToC64ScreenCode(uint8_t petscii) noexcept
{
    if (petscii <= 31U) {
        return static_cast<uint8_t>(petscii + 128U);
    }
    if (petscii <= 63U) {
        return petscii;
    }
    if (petscii <= 95U) {
        return static_cast<uint8_t>(petscii - 64U);
    }
    if (petscii <= 127U) {
        return static_cast<uint8_t>(petscii - 32U);
    }
    if (petscii <= 159U) {
        return static_cast<uint8_t>(petscii + 64U);
    }
    if (petscii <= 191U) {
        return static_cast<uint8_t>(petscii - 64U);
    }
    if (petscii <= 254U) {
        return static_cast<uint8_t>(petscii - 128U);
    }
    return 94U;
}

// Parses a single byte token written as a quoted character ('A'), $XX hex,
// 0xXX hex, or decimal (0..255) into `*out_value`. Returns false if invalid.
[[nodiscard]] bool ParseByteToken(const QString& token, uint8_t* out_value)
{
    const QString trimmed_token = token.trimmed();
    if (trimmed_token.isEmpty()) {
        return false;
    }
    if (trimmed_token.size() == 3
        && trimmed_token.startsWith(QLatin1Char('\''))
        && trimmed_token.endsWith(QLatin1Char('\''))) {
        const char16_t code = trimmed_token[1].unicode();
        if (code < 0x20U || code > 0x7EU) {
            return false;
        }
        *out_value = static_cast<uint8_t>(code);
        return true;
    }
    bool parsed_ok = false;
    int parsed_value = 0;
    if (trimmed_token.startsWith(QLatin1Char('$'))) {
        parsed_value = trimmed_token.mid(1).toInt(&parsed_ok, 16);
    } else if (trimmed_token.startsWith(QLatin1String("0x"), Qt::CaseInsensitive)) {
        parsed_value = trimmed_token.mid(2).toInt(&parsed_ok, 16);
    } else {
        parsed_value = trimmed_token.toInt(&parsed_ok, 10);
    }
    if (!parsed_ok || parsed_value < 0 || parsed_value > 255) {
        return false;
    }
    *out_value = static_cast<uint8_t>(parsed_value);
    return true;
}

} // namespace

namespace vchar64 {

KeyMapConfig::KeyMapConfig() noexcept
    : customTable(BuildKeyMapPresetTable(KeyMapPreset::kC64UpperScreen))
{
}

const char* KeyMapPresetDisplayName(KeyMapPreset preset) noexcept
{
    switch (preset) {
    case KeyMapPreset::kC64UpperScreen:
        return "C64 Screen Codes (Upper/Graphics)";
    case KeyMapPreset::kC64LowerScreen:
        return "C64 Screen Codes (Lower/Upper)";
    case KeyMapPreset::kPetsciiUnshifted:
        return "PETSCII Unshifted";
    case KeyMapPreset::kPetsciiShifted:
        return "PETSCII Shifted";
    case KeyMapPreset::kAtari8BitInternal:
        return "Atari 8-bit Internal";
    case KeyMapPreset::kAsciiIdentity:
        return "Standard ASCII (1:1)";
    case KeyMapPreset::kUserCustom:
        return "User-Defined Custom Key Map";
    }
    return "C64 Screen Codes (Upper/Graphics)";
}

std::array<uint8_t, 128> BuildKeyMapPresetTable(KeyMapPreset preset) noexcept
{
    std::array<uint8_t, 128> table { };
    for (uint8_t ascii = 0U; ascii < 128U; ++ascii) {
        switch (preset) {
        case KeyMapPreset::kC64UpperScreen:
            // C64 Upper/Graphics ROM maps both 'A'..'Z' and 'a'..'z' onto screen
            // codes $01..$1A (whereas $41..$5A are PETSCII graphics characters).
            if (ascii >= 'A' && ascii <= 'Z') {
                table[ascii] = static_cast<uint8_t>(ascii - 'A' + 1U);
            } else {
                table[ascii] = PetsciiToC64ScreenCode(kAsciiToPetscii[ascii]);
            }
            break;
        case KeyMapPreset::kC64LowerScreen:
            // C64 Lower/Upper ROM maps 'a'..'z' to $01..$1A and 'A'..'Z' to $41..$5A.
            table[ascii] = PetsciiToC64ScreenCode(kAsciiToPetscii[ascii]);
            break;
        case KeyMapPreset::kPetsciiUnshifted:
            if (ascii >= 'a' && ascii <= 'z') {
                table[ascii] = static_cast<uint8_t>(ascii - 'a' + 0x41U);
            } else if (ascii >= 'A' && ascii <= 'Z') {
                table[ascii] = static_cast<uint8_t>(ascii);
            } else {
                table[ascii] = kAsciiToPetscii[ascii];
            }
            break;
        case KeyMapPreset::kPetsciiShifted:
            table[ascii] = kAsciiToPetscii[ascii];
            break;
        case KeyMapPreset::kAtari8BitInternal:
            if (ascii <= 0x1FU) {
                table[ascii] = 0U;
            } else if (ascii <= 0x5FU) {
                table[ascii] = static_cast<uint8_t>(ascii - 0x20U);
            } else {
                table[ascii] = ascii;
            }
            break;
        case KeyMapPreset::kAsciiIdentity:
        case KeyMapPreset::kUserCustom:
            table[ascii] = ascii;
            break;
        }
    }
    return table;
}

uint8_t MapAsciiWithKeyMap(const KeyMapConfig& config, uint8_t ascii) noexcept
{
    if (ascii >= 128U) {
        return ascii;
    }
    if (config.preset == KeyMapPreset::kUserCustom) {
        return config.customTable[ascii];
    }
    return BuildKeyMapPresetTable(config.preset)[ascii];
}

bool ParseKeyMapText(const QByteArray& content, KeyMapConfig* out_config, QString* out_error)
{
    if (out_config == nullptr) {
        return false;
    }
    KeyMapConfig parsed;
    parsed.preset = KeyMapPreset::kUserCustom;
    parsed.customTable = BuildKeyMapPresetTable(KeyMapPreset::kC64UpperScreen);

    int entry_count = 0;
    const QList<QByteArray> lines = content.split('\n');
    for (int line_number = 0; line_number < lines.size(); ++line_number) {
        const QString line = QString::fromUtf8(lines[line_number]).trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')) || line.startsWith(QLatin1Char(';'))) {
            continue;
        }
        const qsizetype equals_search_start = (line.size() >= 4
                                                  && line[0] == QLatin1Char('\'')
                                                  && line[2] == QLatin1Char('\''))
            ? 3
            : 0;
        const qsizetype equals_index = line.indexOf(QLatin1Char('='), equals_search_start);
        if (equals_index <= 0) {
            if (out_error != nullptr) {
                *out_error = QStringLiteral("Invalid keymap entry on line %1 (expected key=value)").arg(line_number + 1);
            }
            return false;
        }
        const QString key_text = line.left(equals_index).trimmed();
        const QString value_text = line.mid(equals_index + 1).trimmed();
        if (key_text.compare(QLatin1String("name"), Qt::CaseInsensitive) == 0) {
            parsed.customName = SanitizePrintableAsciiName(value_text, 32);
            continue;
        }
        uint8_t ascii_key = 0U;
        uint8_t screen_code = 0U;
        if (!ParseByteToken(key_text, &ascii_key) || ascii_key >= 128U || !ParseByteToken(value_text, &screen_code)) {
            if (out_error != nullptr) {
                *out_error = QStringLiteral("Invalid key/value on line %1").arg(line_number + 1);
            }
            return false;
        }
        parsed.customTable[ascii_key] = screen_code;
        ++entry_count;
    }

    if (entry_count == 0) {
        if (out_error != nullptr) {
            *out_error = QStringLiteral("Keymap file contains no ASCII mappings");
        }
        return false;
    }

    *out_config = parsed;
    return true;
}

QByteArray FormatKeyMapText(const KeyMapConfig& config)
{
    const std::array<uint8_t, 128> table = (config.preset == KeyMapPreset::kUserCustom)
        ? config.customTable
        : BuildKeyMapPresetTable(config.preset);
    QByteArray output;
    output.append("# VChar64 Key Map (.kmp)\n");
    const QString sanitized_name = SanitizePrintableAsciiName(config.customName, 32);
    if (!sanitized_name.isEmpty()) {
        output.append("name=");
        output.append(sanitized_name.toLatin1());
        output.append("\n");
    }
    for (uint8_t ascii = 0x20U; ascii <= 0x7EU; ++ascii) {
        output.append(QStringLiteral("$%1=$%2\n")
                .arg(ascii, 2, 16, QLatin1Char('0'))
                .arg(table[ascii], 2, 16, QLatin1Char('0'))
                .toLatin1());
    }
    return output;
}

QByteArray SerializeKeyMapChunk(const KeyMapConfig& config)
{
    QByteArray payload;
    payload.append(static_cast<char>(kKeyMapChunkVersion));
    payload.append(static_cast<char>(static_cast<uint8_t>(config.preset)));
    const QByteArray encoded_name = SanitizePrintableAsciiBytes(config.customName, 32U);
    payload.append(static_cast<char>(static_cast<uint8_t>(encoded_name.size())));
    payload.append(encoded_name);
    if (config.preset == KeyMapPreset::kUserCustom) {
        payload.append(reinterpret_cast<const char*>(config.customTable.data()), 128);
    }
    return payload;
}

bool DeserializeKeyMapChunk(const QByteArray& payload, KeyMapConfig* out_config)
{
    if (out_config == nullptr || payload.size() < 3) {
        return false;
    }
    const uint8_t version = static_cast<uint8_t>(static_cast<unsigned char>(payload[0]));
    const uint8_t preset_raw = static_cast<uint8_t>(static_cast<unsigned char>(payload[1]));
    const uint8_t name_length = static_cast<uint8_t>(static_cast<unsigned char>(payload[2]));
    if (version != kKeyMapChunkVersion
        || preset_raw > static_cast<uint8_t>(KeyMapPreset::kUserCustom)
        || name_length > 32U) {
        return false;
    }

    const KeyMapPreset preset = static_cast<KeyMapPreset>(preset_raw);
    const qsizetype expected_size = static_cast<qsizetype>(3U + name_length)
        + (preset == KeyMapPreset::kUserCustom ? 128 : 0);
    if (payload.size() != expected_size) {
        return false;
    }

    KeyMapConfig parsed;
    parsed.preset = preset;
    parsed.customName = SanitizePrintableAsciiName(
        QString::fromLatin1(payload.constData() + 3, static_cast<qsizetype>(name_length)),
        32);
    if (parsed.preset == KeyMapPreset::kUserCustom) {
        for (size_t i = 0U; i < 128U; ++i) {
            parsed.customTable[i] = static_cast<uint8_t>(
                static_cast<unsigned char>(payload[static_cast<qsizetype>(3 + name_length + static_cast<int>(i))]));
        }
    } else {
        parsed.customTable = BuildKeyMapPresetTable(parsed.preset);
    }

    *out_config = parsed;
    return true;
}

} // namespace vchar64
