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

#ifndef VCHAR64_CORE_HARDWAREPROFILE_H_
#define VCHAR64_CORE_HARDWAREPROFILE_H_

// Pluggable 8-bit retro-computer hardware profile abstraction encapsulating
// target display geometry, charset capacity, color attribute model, bit-7
// color-select rules (Atari ANTIC Mode 4/5), and authentic hardware palettes
// for C64 (VIC-II), Atari 8-bit (ANTIC/GTIA), C16/Plus4 (TED), C128 (VDC), and
// ZX Spectrum.

#include <array>
#include <cstdint>
#include <vector>

#include <QByteArray>
#include <QColor>
#include <QSize>
#include <QString>

namespace vchar64 {

// Supported 8-bit retro target hardware profiles.
enum class HardwarePlatform : uint8_t {
    // Commodore 64 / 128 VIC-II (16 colors, 40x25, 256 chars, bit-3 MC Color RAM).
    kC64VicII = 0,
    // Atari 8-bit ANTIC Mode 4/5 (128-color GTIA, 40x24, 128 chars, bit-7 PF2/PF3 select).
    kAtari8BitAntic = 1,
    // Commodore 16 / Plus/4 TED (121 colors: 16 hues x 8 luma, 40x25, 256 chars).
    kC16Plus4Ted = 2,
    // Commodore 128 80-column VDC (16 RGBI colors, 80x25, 512 chars).
    kC128Vdc = 3,
    // Sinclair ZX Spectrum (16 colors: 8 INK/PAPER x BRIGHT, 32x24, 256 chars).
    kZxSpectrum = 4,
};

// Hardware attribute decoding semantics for a target platform.
enum class HardwareAttributeModel : uint8_t {
    kVicIIColorRam4Bit = 0,
    kAnticBit7Playfield = 1,
    kTedLumaHueByte = 2,
    kVdcAttributeByte = 3,
    kZxInkPaperBrightByte = 4,
};

// Immutable specification for a retro-computer video chip profile.
struct HardwareProfile {
    HardwarePlatform platform = HardwarePlatform::kC64VicII;
    const char* cliName = "c64";
    const char* displayName = "Commodore 64 (VIC-II)";
    const char* cpuFamily = "6502";
    QSize defaultScreenChars { 40, 25 };
    // Native charset glyph slots (128 ANTIC, 256 VIC-II/TED/ZX, 512 VDC).
    int defaultCharsetSize = 256;
    // Full hardware palette size (16, 128, or 121).
    int nativePaletteSize = 16;
    // True on Atari ANTIC Mode 4/5 where screen code bit 7 selects PF3 over PF2.
    bool usesBit7ColorSelect = false;
    // True on VIC-II where Color RAM bit 3 gates 2bpp multicolor per cell.
    bool supportsMulticolorBit3 = true;
    HardwareAttributeModel attributeModel = HardwareAttributeModel::kVicIIColorRam4Bit;
    std::array<QColor, 16> previewPalette16 { };

    // Resolves a color in the platform's full native hardware palette
    // (`0..nativePaletteSize - 1`).
    [[nodiscard]] QColor nativeColor(int index) const noexcept;
};

// Returns the static `HardwareProfile` descriptor for `platform`.
[[nodiscard]] const HardwareProfile& GetHardwareProfile(HardwarePlatform platform) noexcept;

// Returns all built-in hardware profiles in enum order.
[[nodiscard]] const std::vector<HardwareProfile>& AllHardwareProfiles();

// Parses a case-insensitive CLI platform name (`c64`, `atari`, `ted`, `c16`,
// `vdc`, `c128`, or `zx`) into `outPlatform`.
[[nodiscard]] bool ParseHardwarePlatformName(const QString& name, HardwarePlatform* outPlatform) noexcept;

// Serializes `platform` into a v6 "HWP0" metadata chunk payload.
[[nodiscard]] QByteArray SerializeHardwareProfileChunk(HardwarePlatform platform);

// Deserializes a v6 "HWP0" metadata chunk payload into `outPlatform`.
[[nodiscard]] bool DeserializeHardwareProfileChunk(const QByteArray& payload, HardwarePlatform* outPlatform) noexcept;

} // namespace vchar64

#endif // VCHAR64_CORE_HARDWAREPROFILE_H_
