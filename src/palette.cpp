/****************************************************************************
Copyright 2015 Ricardo Quesada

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

#include "palette.h"

#include <algorithm>
#include <array>
#include <cstddef>

#include <QByteArray>
#include <QColor>
#include <QCoreApplication>
#include <QFile>
#include <QIODevice>
#include <QLatin1Char>
#include <QList>
#include <QString>
#include <QStringList>
#include <Qt>
#include <QtGlobal>

#include "state.h"

namespace {

constexpr qint64 kMaxVplFileBytes = 64 * 1024;

constexpr std::array<std::array<QColor, Palette::kColorCount>, Palette::kPaletteCount> kPalettes = { {
    { {
        // Pepto palette. Taken from: http://www.pepto.de/projects/colorvic/
        { 0x00, 0x00, 0x00 },
        { 0xFF, 0xFF, 0xFF },
        { 0x68, 0x37, 0x2B },
        { 0x70, 0xA4, 0xB2 },
        { 0x6F, 0x3D, 0x86 },
        { 0x58, 0x8D, 0x43 },
        { 0x35, 0x28, 0x79 },
        { 0xB8, 0xC7, 0x6F },
        { 0x6F, 0x4F, 0x25 },
        { 0x43, 0x39, 0x00 },
        { 0x9A, 0x67, 0x59 },
        { 0x44, 0x44, 0x44 },
        { 0x6C, 0x6C, 0x6C },
        { 0x9A, 0xD2, 0x84 },
        { 0x6C, 0x5E, 0xB5 },
        { 0x95, 0x95, 0x95 },
    } },
    { {
        // VICE palette. Taken from https://github.com/dirkwhoffmann/virtualc64
        { 0x00, 0x00, 0x00 },
        { 0xff, 0xff, 0xff },
        { 0xbd, 0x18, 0x21 },
        { 0x31, 0xe7, 0xc6 },
        { 0xb5, 0x18, 0xe7 },
        { 0x18, 0xd6, 0x18 },
        { 0x21, 0x18, 0xad },
        { 0xde, 0xf7, 0x08 },
        { 0xbd, 0x42, 0x00 },
        { 0x6b, 0x31, 0x00 },
        { 0xff, 0x4a, 0x52 },
        { 0x42, 0x42, 0x42 },
        { 0x73, 0x73, 0x6b },
        { 0x5a, 0xff, 0x5a },
        { 0x5a, 0x52, 0xff },
        { 0xa5, 0xa5, 0xa5 },
    } },
    { {
        // CCS64 palette. Taken from https://github.com/dirkwhoffmann/virtualc64
        { 0x10, 0x10, 0x10 },
        { 0xff, 0xff, 0xff },
        { 0xe0, 0x40, 0x40 },
        { 0x60, 0xff, 0xff },
        { 0xe0, 0x60, 0xe0 },
        { 0x40, 0xe0, 0x40 },
        { 0x40, 0x40, 0xe0 },
        { 0xff, 0xff, 0x40 },
        { 0xe0, 0xa0, 0x40 },
        { 0x9c, 0x74, 0x48 },
        { 0xff, 0xa0, 0xa0 },
        { 0x54, 0x54, 0x54 },
        { 0x88, 0x88, 0x88 },
        { 0xa0, 0xff, 0xa0 },
        { 0xa0, 0xa0, 0xff },
        { 0xc0, 0xc0, 0xc0 },
    } },
    { {
        // Frodo palette. Taken from https://github.com/dirkwhoffmann/virtualc64
        { 0x00, 0x00, 0x00 },
        { 0xff, 0xff, 0xff },
        { 0xcc, 0x00, 0x00 },
        { 0x00, 0xff, 0xcc },
        { 0xff, 0x00, 0xff },
        { 0x00, 0xcc, 0x00 },
        { 0x00, 0x00, 0xcc },
        { 0xff, 0xff, 0x00 },
        { 0xff, 0x88, 0x00 },
        { 0x88, 0x44, 0x00 },
        { 0xff, 0x88, 0x88 },
        { 0x44, 0x44, 0x44 },
        { 0x88, 0x88, 0x88 },
        { 0x88, 0xff, 0x88 },
        { 0x88, 0x88, 0xff },
        { 0xcc, 0xcc, 0xcc },
    } },
    { {
        // Pepto to grayscale using: r * 0.299 + g * 0.587 + b * 0.114
        { 0x00, 0x00, 0x00 },
        { 0xff, 0xff, 0xff },
        { 0x44, 0x44, 0x44 },
        { 0x96, 0x96, 0x96 },
        { 0x54, 0x54, 0x54 },
        { 0x74, 0x74, 0x74 },
        { 0x35, 0x35, 0x35 },
        { 0xb8, 0xb8, 0xb8 },
        { 0x53, 0x53, 0x53 },
        { 0x35, 0x35, 0x35 },
        { 0x74, 0x74, 0x74 },
        { 0x44, 0x44, 0x44 },
        { 0x6b, 0x6b, 0x6b },
        { 0xb8, 0xb8, 0xb8 },
        { 0x6c, 0x6c, 0x6c },
        { 0x94, 0x94, 0x94 },
    } },
    { {
        // Colodore 50 / 100 / 50 palette. Taken from: http://www.colodore.com
        { 0x00, 0x00, 0x00 },
        { 0xFE, 0xFE, 0xFE },
        { 0x81, 0x33, 0x37 },
        { 0x75, 0xCE, 0xC8 },
        { 0x8D, 0x3B, 0x97 },
        { 0x55, 0xAC, 0x4C },
        { 0x2D, 0x2B, 0x9A },
        { 0xED, 0xF0, 0x71 },
        { 0x8D, 0x50, 0x29 },
        { 0x54, 0x37, 0x00 },
        { 0xC4, 0x6C, 0x71 },
        { 0x49, 0x49, 0x49 },
        { 0x7B, 0x7B, 0x7B },
        { 0xA9, 0xFE, 0x9F },
        { 0x6F, 0x6D, 0xEB },
        { 0xB1, 0xB1, 0xB1 },
    } },
} };

// Casts through unsigned before masking with 0x0FU so negative signed values (such as -1
// from unmasked char bytes) fold cleanly into [0, 15] without implementation-defined behavior.
[[nodiscard]] constexpr size_t MaskColorIndex(int color_index) noexcept
{
    return static_cast<size_t>(static_cast<unsigned int>(color_index) & 0x0FU);
}

} // namespace

int Palette::_paletteIndex = Palette::PEPTO;
bool Palette::_useCustomPalette = false;
int Palette::_customRevision = 0;
std::array<QColor, Palette::kColorCount> Palette::_customColors = kPalettes[Palette::PEPTO];

const QColor& Palette::getColor(int color_index)
{
    if (_useCustomPalette) {
        return _customColors[MaskColorIndex(color_index)];
    }
    const size_t active_index = static_cast<size_t>(std::clamp(_paletteIndex, 0, kPaletteCount - 1));
    return kPalettes[active_index][MaskColorIndex(color_index)];
}

const QColor& Palette::getColorForPen(const State* state, int pen)
{
    static constexpr std::array<int, State::PEN_MAX> kDefaultColors = { 1, 5, 7, 11, 6 };
    const int clamped_pen = std::clamp(pen, 0, State::PEN_MAX - 1);
    int color_index = kDefaultColors[static_cast<size_t>(clamped_pen)];

    if (state != nullptr) {
        const bool is_per_char_def = (state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF);
        const int tile_index = state->getTileIndex();
        const int char_index = state->getCharIndex();
        color_index = is_per_char_def
            ? state->getDisplayColorForPenForChar(clamped_pen, char_index)
            : state->getDisplayColorForPen(clamped_pen, tile_index);

        // In VIC-II multicolor character mode (text), foreground Color RAM bit 3 selects
        // multicolor mode while bits 0..2 select the displayed foreground color (0..7).
        // Bitmap Multicolor uses full 4-bit CmxLo (0..15).
        const bool is_displayed_multicolor = is_per_char_def
            ? state->shouldBeDisplayedInMulticolorForCharInActiveRoom(char_index)
            : state->shouldBeDisplayedInMulticolorInActiveRoom(tile_index);
        if (clamped_pen == State::PEN_FOREGROUND
            && state->isMulticolorMode()
            && is_displayed_multicolor) {
            color_index = static_cast<int>(static_cast<unsigned int>(color_index) & 0x07U);
        }
    }

    return getColor(color_index);
}

QString Palette::colorName(int color_index)
{
    // Store raw untranslated literals via QT_TR_NOOP and invoke tr() dynamically on each call.
    // Static QString arrays initialized with tr() before main() would freeze English strings
    // prior to QTranslator installation.
    static constexpr std::array<const char*, kColorCount> kColorNames = {
        QT_TR_NOOP("Black"),
        QT_TR_NOOP("White"),
        QT_TR_NOOP("Red"),
        QT_TR_NOOP("Cyan"),
        QT_TR_NOOP("Violet"),
        QT_TR_NOOP("Green"),
        QT_TR_NOOP("Blue"),
        QT_TR_NOOP("Yellow"),
        QT_TR_NOOP("Orange"),
        QT_TR_NOOP("Brown"),
        QT_TR_NOOP("Light red"),
        QT_TR_NOOP("Dark grey"),
        QT_TR_NOOP("Grey"),
        QT_TR_NOOP("Light green"),
        QT_TR_NOOP("Light blue"),
        QT_TR_NOOP("Light grey"),
    };
    return tr(kColorNames[MaskColorIndex(color_index)]);
}

void Palette::setActivePalette(int palette_index) noexcept
{
    _paletteIndex = std::clamp(palette_index, 0, kPaletteCount - 1);
    _useCustomPalette = false;
}

int Palette::activePalette() noexcept
{
    if (_useCustomPalette) {
        return kPaletteCount + _customRevision;
    }
    return _paletteIndex;
}

bool Palette::parseVpl(
    const QByteArray& content,
    std::array<QColor, kColorCount>* out_colors,
    QString* out_error)
{
    if (out_colors == nullptr) {
        if (out_error != nullptr) {
            *out_error = QStringLiteral("Null output color array");
        }
        return false;
    }

    std::array<QColor, kColorCount> parsed_colors { };
    int parsed_count = 0;

    const QList<QByteArray> lines = content.split('\n');
    for (const QByteArray& raw_line : lines) {
        QString line = QString::fromLatin1(raw_line).trimmed();
        const qsizetype comment_index = line.indexOf(QLatin1Char('#'));
        if (comment_index >= 0) {
            line = line.left(comment_index).trimmed();
        }
        if (line.isEmpty()) {
            continue;
        }
        if (parsed_count >= kColorCount) {
            break;
        }

        const QStringList tokens = line.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (tokens.size() < 3) {
            if (out_error != nullptr) {
                *out_error = QStringLiteral("Malformed VPL color line: '%1'").arg(line);
            }
            return false;
        }

        bool red_ok = false;
        bool green_ok = false;
        bool blue_ok = false;
        const int red = tokens[0].toInt(&red_ok, 16);
        const int green = tokens[1].toInt(&green_ok, 16);
        const int blue = tokens[2].toInt(&blue_ok, 16);
        if (!red_ok || !green_ok || !blue_ok
            || red < 0 || red > 255
            || green < 0 || green > 255
            || blue < 0 || blue > 255) {
            if (out_error != nullptr) {
                *out_error = QStringLiteral("Invalid hex RGB values in VPL line: '%1'").arg(line);
            }
            return false;
        }
        parsed_colors[static_cast<size_t>(parsed_count)] = QColor(red, green, blue);
        ++parsed_count;
    }

    if (parsed_count < kColorCount) {
        if (out_error != nullptr) {
            *out_error = QStringLiteral("VPL palette requires 16 color entries (found %1)").arg(parsed_count);
        }
        return false;
    }

    *out_colors = parsed_colors;
    return true;
}

bool Palette::loadVplFile(const QString& filename, QString* out_error)
{
    QFile file(filename);
    if (!file.open(QIODevice::ReadOnly)) {
        if (out_error != nullptr) {
            *out_error = QStringLiteral("Failed to open VPL file '%1': %2").arg(filename, file.errorString());
        }
        return false;
    }
    const QByteArray file_content = file.read(kMaxVplFileBytes + 1);
    if (file_content.size() > kMaxVplFileBytes) {
        if (out_error != nullptr) {
            *out_error = QStringLiteral("VPL file '%1' exceeds maximum size of %2 bytes")
                             .arg(filename)
                             .arg(kMaxVplFileBytes);
        }
        return false;
    }
    std::array<QColor, kColorCount> parsed_colors { };
    if (!parseVpl(file_content, &parsed_colors, out_error)) {
        return false;
    }
    setCustomPalette(parsed_colors);
    return true;
}

void Palette::setCustomPalette(const std::array<QColor, kColorCount>& colors) noexcept
{
    _customColors = colors;
    _useCustomPalette = true;
    ++_customRevision;
}

void Palette::clearCustomPalette() noexcept
{
    _useCustomPalette = false;
}

bool Palette::hasCustomPalette() noexcept
{
    return _useCustomPalette;
}
