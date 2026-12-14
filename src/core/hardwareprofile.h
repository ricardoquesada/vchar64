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

/**
 * @file hardwareprofile.h
 * @brief Pluggable 8-bit retro-computer hardware profile abstraction (`vchar64_core`).
 *
 * Encapsulates target-machine display geometry, charset capacity, color attribute model,
 * bit-7 color-select rules (Atari ANTIC Mode 4/5), and authentic hardware palettes for
 * Commodore 64 (VIC-II), Atari 8-bit (ANTIC/GTIA), C16/Plus4 (TED), C128 (VDC), and
 * ZX Spectrum without spreading platform conditionals through `State` or the map engine.
 */

#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include <QByteArray>
#include <QColor>
#include <QSize>
#include <QString>

namespace vchar64 {

/** @brief Supported 8-bit retro target hardware profiles. */
enum class HardwarePlatform : uint8_t {
    kC64VicII = 0, /**< Commodore 64 / 128 VIC-II (16 colors, 40x25, 256 chars, bit-3 MC Color RAM). */
    kAtari8BitAntic = 1, /**< Atari 8-bit ANTIC Mode 4/5 (128-color GTIA, 40x24, 128 chars, bit-7 PF2/PF3 select). */
    kC16Plus4Ted = 2, /**< Commodore 16 / Plus/4 TED (121 colors: 16 hues x 8 luma, 40x25, 256 chars). */
    kC128Vdc = 3, /**< Commodore 128 80-column VDC (16 RGBI colors, 80x25, 512 chars). */
    kZxSpectrum = 4, /**< Sinclair ZX Spectrum (16 colors: 8 INK/PAPER x BRIGHT, 32x24, 256 chars). */
};

/** @brief Hardware attribute decoding semantics for a target platform. */
enum class HardwareAttributeModel : uint8_t {
    kVicIIColorRam4Bit = 0,
    kAnticBit7Playfield = 1,
    kTedLumaHueByte = 2,
    kVdcAttributeByte = 3,
    kZxInkPaperBrightByte = 4,
};

/** @brief Immutable specification for a retro-computer video chip profile. */
struct HardwareProfile {
    HardwarePlatform platform = HardwarePlatform::kC64VicII;
    const char* cliName = "c64";
    const char* displayName = "Commodore 64 (VIC-II)";
    const char* cpuFamily = "6502";
    QSize defaultScreenChars { 40, 25 };
    int defaultCharsetSize = 256; /**< Native charset glyph slots (`128` ANTIC, `256` VIC-II/TED/ZX, `512` VDC). */
    int nativePaletteSize = 16; /**< Full hardware palette size (`16`, `128`, `121`). */
    bool usesBit7ColorSelect = false; /**< True on Atari ANTIC Mode 4/5 where screen code bit 7 selects PF3 over PF2. */
    bool supportsMulticolorBit3 = true; /**< True on VIC-II where Color RAM bit 3 gates 2bpp MC per cell. */
    HardwareAttributeModel attributeModel = HardwareAttributeModel::kVicIIColorRam4Bit;
    std::array<QColor, 16> previewPalette16 { };

    /** @brief Resolves a color in the platform's full native hardware palette (`0..nativePaletteSize - 1`). */
    [[nodiscard]] QColor nativeColor(int index) const noexcept;
};

/** @brief Returns the static `HardwareProfile` descriptor for `platform`. */
[[nodiscard]] const HardwareProfile& GetHardwareProfile(HardwarePlatform platform) noexcept;

/** @brief Returns all built-in hardware profiles in enum order. */
[[nodiscard]] const std::vector<HardwareProfile>& AllHardwareProfiles();

/** @brief Parses a case-insensitive CLI platform name (`c64`, `atari`, `ted`, `c16`, `vdc`, `c128`, `zx`). */
[[nodiscard]] bool ParseHardwarePlatformName(const QString& name, HardwarePlatform* outPlatform) noexcept;

/** @brief Serializes `platform` into a v6 `"HWP0"` metadata chunk payload. */
[[nodiscard]] QByteArray SerializeHardwareProfileChunk(HardwarePlatform platform);

/** @brief Deserializes a v6 `"HWP0"` metadata chunk payload into `outPlatform`. */
[[nodiscard]] bool DeserializeHardwareProfileChunk(const QByteArray& payload, HardwarePlatform* outPlatform) noexcept;

} // namespace vchar64
