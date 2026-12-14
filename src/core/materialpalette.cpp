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

// Named and color-coded 16-entry C64 character material definitions and v6
// "MTNM" metadata chunk serialization.

#include "core/materialpalette.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include <QChar>
#include <QLatin1Char>
#include <QLatin1StringView>

namespace vchar64 {

namespace {

    constexpr uint8_t kMaterialChunkVersion = 1U;

    struct DefaultMaterialSpec {
        QLatin1StringView name;
        uint8_t r;
        uint8_t g;
        uint8_t b;
        uint8_t a;
    };

    constexpr std::array<DefaultMaterialSpec, MaterialPalette::kMaterialCount> kDefaultMaterials { {
        { QLatin1StringView(""), 0U, 0U, 0U, 0U }, // 0: None / Air (transparent)
        { QLatin1StringView("Solid"), 235U, 64U, 52U, 255U }, // 1: Vivid Red
        { QLatin1StringView("Platform"), 245U, 166U, 35U, 255U }, // 2: Amber
        { QLatin1StringView("Hazard"), 224U, 48U, 168U, 255U }, // 3: Magenta
        { QLatin1StringView("Water"), 46U, 156U, 245U, 255U }, // 4: Sky Blue
        { QLatin1StringView("Ladder"), 72U, 199U, 116U, 255U }, // 5: Emerald
        { QLatin1StringView(""), 155U, 89U, 245U, 255U }, // 6: Purple
        { QLatin1StringView(""), 245U, 224U, 66U, 255U }, // 7: Yellow
        { QLatin1StringView(""), 38U, 214U, 204U, 255U }, // 8: Teal
        { QLatin1StringView(""), 255U, 112U, 67U, 255U }, // 9: Coral
        { QLatin1StringView(""), 156U, 204U, 101U, 255U }, // 10: Lime
        { QLatin1StringView(""), 92U, 107U, 192U, 255U }, // 11: Indigo
        { QLatin1StringView(""), 236U, 64U, 122U, 255U }, // 12: Rose
        { QLatin1StringView(""), 141U, 110U, 99U, 255U }, // 13: Warm Brown
        { QLatin1StringView(""), 176U, 190U, 197U, 255U }, // 14: Silver
        { QLatin1StringView(""), 255U, 255U, 255U, 255U }, // 15: White
    } };

} // namespace

MaterialPalette::MaterialPalette()
{
    for (int i = 0; i < kMaterialCount; ++i) {
        const DefaultMaterialSpec& spec = kDefaultMaterials[static_cast<size_t>(i)];
        entries[static_cast<size_t>(i)] = MaterialDefinition {
            QString::fromLatin1(spec.name.data(), static_cast<qsizetype>(spec.name.size())),
            QColor(spec.r, spec.g, spec.b, spec.a),
        };
    }
}

MaterialPalette MaterialPalette::makeDefault()
{
    return MaterialPalette();
}

QString MaterialPalette::sanitizeName(const QString& raw_name)
{
    QString filtered;
    filtered.reserve(std::min<qsizetype>(raw_name.size(), kMaxNameLength));
    for (const QChar ch : raw_name) {
        const ushort code = ch.unicode();
        if (code >= 0x20U && code <= 0x7EU) {
            filtered.append(ch);
        }
    }
    filtered = filtered.trimmed();
    if (filtered.size() > kMaxNameLength) {
        filtered.truncate(kMaxNameLength);
    }
    return filtered;
}

QString MaterialPalette::macroIdentifier(int id) const
{
    const QString cleaned = sanitizeName(nameForId(id));
    if (cleaned.isEmpty()) {
        return QString();
    }

    QString suffix;
    suffix.reserve(cleaned.size());
    bool last_was_underscore = false;
    for (const QChar ch : cleaned) {
        const ushort code = ch.unicode();
        const bool is_alpha = (code >= 'A' && code <= 'Z') || (code >= 'a' && code <= 'z');
        const bool is_digit = (code >= '0' && code <= '9');
        if (is_alpha || is_digit) {
            suffix.append(ch.toUpper());
            last_was_underscore = false;
        } else if (!last_was_underscore && !suffix.isEmpty()) {
            suffix.append(QLatin1Char('_'));
            last_was_underscore = true;
        }
    }
    while (suffix.endsWith(QLatin1Char('_'))) {
        suffix.chop(1);
    }
    if (suffix.isEmpty()) {
        return QString();
    }
    return QStringLiteral("MAT_") + suffix;
}

QColor MaterialPalette::colorForId(int id) const noexcept
{
    const int clamped = static_cast<int>(static_cast<unsigned int>(id) & 0x0FU);
    return entries[static_cast<size_t>(clamped)].color;
}

QString MaterialPalette::nameForId(int id) const
{
    const int clamped = static_cast<int>(static_cast<unsigned int>(id) & 0x0FU);
    return entries[static_cast<size_t>(clamped)].name;
}

bool MaterialPalette::isDefault() const noexcept
{
    const MaterialPalette defaults = makeDefault();
    return *this == defaults;
}

bool MaterialPalette::hasAnyNamedMaterial() const noexcept
{
    for (const MaterialDefinition& entry : entries) {
        if (!entry.name.isEmpty()) {
            return true;
        }
    }
    return false;
}

QByteArray MaterialPalette::serializeChunk() const
{
    QByteArray payload;
    payload.reserve(2 + kMaterialCount * 16);
    payload.append(static_cast<char>(kMaterialChunkVersion));
    payload.append(static_cast<char>(kMaterialCount));

    for (const MaterialDefinition& entry : entries) {
        const QColor color = entry.color.isValid() ? entry.color : QColor(0, 0, 0, 0);
        payload.append(static_cast<char>(static_cast<uint8_t>(std::clamp(color.red(), 0, 255))));
        payload.append(static_cast<char>(static_cast<uint8_t>(std::clamp(color.green(), 0, 255))));
        payload.append(static_cast<char>(static_cast<uint8_t>(std::clamp(color.blue(), 0, 255))));
        payload.append(static_cast<char>(static_cast<uint8_t>(std::clamp(color.alpha(), 0, 255))));

        const QByteArray name_ascii = sanitizeName(entry.name).toLatin1();
        const uint8_t name_len = static_cast<uint8_t>(
            std::min<qsizetype>(name_ascii.size(), kMaxNameLength));
        payload.append(static_cast<char>(name_len));
        if (name_len > 0U) {
            payload.append(name_ascii.constData(), static_cast<qsizetype>(name_len));
        }
    }

    return payload;
}

bool MaterialPalette::deserializeChunk(const QByteArray& payload, MaterialPalette* out_palette)
{
    if (out_palette == nullptr || payload.size() < 2) {
        return false;
    }

    const uchar* const bytes = reinterpret_cast<const uchar*>(payload.constData());
    const uint8_t version = bytes[0];
    const uint8_t count = bytes[1];
    if (version != kMaterialChunkVersion || count == 0U || count > kMaterialCount) {
        return false;
    }

    MaterialPalette parsed = makeDefault();
    qsizetype offset = 2;
    for (int i = 0; i < static_cast<int>(count); ++i) {
        if (offset + 5 > payload.size()) {
            return false;
        }
        const uint8_t r = bytes[offset];
        const uint8_t g = bytes[offset + 1];
        const uint8_t b = bytes[offset + 2];
        const uint8_t a = bytes[offset + 3];
        const uint8_t name_len = bytes[offset + 4];
        offset += 5;
        if (name_len > kMaxNameLength || offset + static_cast<qsizetype>(name_len) > payload.size()) {
            return false;
        }
        QString name;
        if (name_len > 0U) {
            name = sanitizeName(QString::fromLatin1(
                reinterpret_cast<const char*>(bytes + offset),
                static_cast<qsizetype>(name_len)));
            offset += static_cast<qsizetype>(name_len);
        }
        parsed.entries[static_cast<size_t>(i)] = MaterialDefinition {
            name,
            QColor(r, g, b, a),
        };
    }

    if (offset != payload.size()) {
        return false;
    }

    *out_palette = std::move(parsed);
    return true;
}

} // namespace vchar64
