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

#ifndef VCHAR64_PALETTE_H_
#define VCHAR64_PALETTE_H_

#include <array>

#include <QByteArray>
#include <QColor>
#include <QCoreApplication>
#include <QString>

class State;

// VIC-II 16-color palette registry (Pepto, VICE, CCS64, Frodo, Grayscale,
// Colodore) with bounds-safe color and runtime-translated name lookups.
//
// Lives in headless vchar64_core so TileAtlasCache and DocumentImageRenderer
// can resolve C64 color indices without Qt6::Widgets. All color lookups mask
// indices with & 0x0F and resolve localized color names dynamically at call
// time.
class Palette {
    Q_DECLARE_TR_FUNCTIONS(Palette)

public:
    enum {
        PEPTO = 0,
        VICE = 1,
        CCS64 = 2,
        FRODO = 3,
        GRAYSCALE = 4,
        COLODORE = 5,
    };

    static constexpr int kPaletteCount = 6;
    static constexpr int kColorCount = 16;

    // Classic 16-color C64 artist luminance ramp from Black ($00) to White
    // ($01), mapping display slot 0..15 to VIC-II hardware color index 0..15.
    static constexpr std::array<int, kColorCount> kLuminanceOrder {
        0, 6, 9, 11, 2, 4, 8, 12,
        14, 5, 10, 15, 3, 7, 13, 1
    };

    Palette() = delete;

    // Returns the active palette's QColor for colorIndex & 0x0F.
    [[nodiscard]] static const QColor& getColor(int colorIndex);

    // Resolves the effective display QColor for pen (`0..State::PEN_MAX - 1`)
    // in state, applying VIC-II multicolor 3-bit foreground masking (& 0x07)
    // when active.
    [[nodiscard]] static const QColor& getColorForPen(const State* state, int pen);

    // Returns the localized display name for colorIndex & 0x0F using the
    // currently installed QTranslator (QT_TR_NOOP table).
    [[nodiscard]] static QString colorName(int colorIndex);

    // Sets the active built-in VIC-II palette index, clamped to
    // [0, kPaletteCount - 1], and clears any custom .vpl palette.
    static void setActivePalette(int paletteIndex) noexcept;
    // Returns 0..kPaletteCount - 1 for built-in palettes, or >= kPaletteCount
    // when a custom .vpl palette is active.
    [[nodiscard]] static int activePalette() noexcept;

    // Parses a 16-entry VICE .vpl palette payload into outColors.
    [[nodiscard]] static bool parseVpl(
        const QByteArray& content,
        std::array<QColor, kColorCount>* outColors,
        QString* outError = nullptr);

    // Loads a VICE .vpl palette file and activates it as the current custom
    // palette.
    [[nodiscard]] static bool loadVplFile(const QString& filename, QString* outError = nullptr);

    // Activates an in-memory 16-color custom palette and bumps the cache
    // revision.
    static void setCustomPalette(const std::array<QColor, kColorCount>& colors) noexcept;

    // Deactivates the custom palette, reverting to the last selected built-in
    // preset.
    static void clearCustomPalette() noexcept;

    // Returns true when a custom .vpl palette is currently active.
    [[nodiscard]] static bool hasCustomPalette() noexcept;

private:
    static int _paletteIndex;
    static bool _useCustomPalette;
    static int _customRevision;
    static std::array<QColor, kColorCount> _customColors;
};

#endif // VCHAR64_PALETTE_H_
