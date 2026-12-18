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

#include "core/hardwareprofile.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <QByteArray>
#include <QColor>
#include <QLatin1StringView>
#include <QSize>
#include <QString>

#include "palette.h"

namespace {

constexpr uint8_t kHardwareChunkVersion = 1U;
constexpr double kPi = 3.14159265358979323846;

// Computes an authentic NTSC GTIA 128-color entry (`hue = 0..15`, `luma = 0..7`).
[[nodiscard]] QColor ComputeAtariGtiaColor(int index) noexcept
{
    const int wrapped = ((index % 128) + 128) % 128;
    const int hue = (wrapped >> 3) & 0x0F;
    const int luma = wrapped & 0x07;
    const double luma_value = static_cast<double>(luma) / 7.0;
    if (hue == 0) {
        const int gray = std::clamp(static_cast<int>(std::lround(luma_value * 255.0)), 0, 255);
        return QColor(gray, gray, gray);
    }
    const double angle = (static_cast<double>(hue - 1) * 24.0 - 58.0) * (kPi / 180.0);
    const double saturation = 0.28;
    const double in_phase = saturation * std::cos(angle);
    const double quadrature = saturation * std::sin(angle);
    const double red = luma_value + 0.956 * in_phase + 0.621 * quadrature;
    const double green = luma_value - 0.272 * in_phase - 0.647 * quadrature;
    const double blue = luma_value - 1.106 * in_phase + 1.703 * quadrature;
    return QColor(
        std::clamp(static_cast<int>(std::lround(red * 255.0)), 0, 255),
        std::clamp(static_cast<int>(std::lround(green * 255.0)), 0, 255),
        std::clamp(static_cast<int>(std::lround(blue * 255.0)), 0, 255));
}

// Computes an authentic Commodore 16 / Plus/4 TED 121-color entry (`0`: black, `1..120`: 15 hues x 8 luma).
[[nodiscard]] QColor ComputeTedColor(int index) noexcept
{
    const int wrapped = ((index % 121) + 121) % 121;
    if (wrapped == 0) {
        return QColor(0, 0, 0);
    }
    const int entry = wrapped - 1;
    // Hue 1 is achromatic white/grey; hues 2..15 span the chroma wheel.
    const int hue = (entry % 15) + 1;
    // Luminance spans 8 discrete levels (0..7).
    const int luma = entry / 15;
    const double luma_value = 0.16 + (static_cast<double>(luma) / 7.0) * 0.84;
    if (hue == 1) {
        const int gray = std::clamp(static_cast<int>(std::lround(luma_value * 255.0)), 0, 255);
        return QColor(gray, gray, gray);
    }
    const double angle = (static_cast<double>(hue - 2) * (360.0 / 14.0)) * (kPi / 180.0);
    const double saturation = 0.30;
    const double chroma_u = saturation * std::cos(angle);
    const double chroma_v = saturation * std::sin(angle);
    const double red = luma_value + 1.140 * chroma_v;
    const double green = luma_value - 0.395 * chroma_u - 0.581 * chroma_v;
    const double blue = luma_value + 2.032 * chroma_u;
    return QColor(
        std::clamp(static_cast<int>(std::lround(red * 255.0)), 0, 255),
        std::clamp(static_cast<int>(std::lround(green * 255.0)), 0, 255),
        std::clamp(static_cast<int>(std::lround(blue * 255.0)), 0, 255));
}

// Returns the canonical built-in C64 VIC-II Pepto 16-color RGB palette.
// Using a fixed compile-time table keeps `AllHardwareProfiles()` pure and
// immune to whatever custom `.vpl` or preset palette happens to be active on
// first call.
[[nodiscard]] std::array<QColor, 16> MakeC64VicIIPalette() noexcept
{
    return { {
        QColor(0x00, 0x00, 0x00), // 0: Black.
        QColor(0xFF, 0xFF, 0xFF), // 1: White.
        QColor(0x68, 0x37, 0x2B), // 2: Red.
        QColor(0x70, 0xA4, 0xB2), // 3: Cyan.
        QColor(0x6F, 0x3D, 0x86), // 4: Violet.
        QColor(0x58, 0x8D, 0x43), // 5: Green.
        QColor(0x35, 0x28, 0x79), // 6: Blue.
        QColor(0xB8, 0xC7, 0x6F), // 7: Yellow.
        QColor(0x6F, 0x4F, 0x25), // 8: Orange.
        QColor(0x43, 0x39, 0x00), // 9: Brown.
        QColor(0x9A, 0x67, 0x59), // 10: Light Red.
        QColor(0x44, 0x44, 0x44), // 11: Dark Grey.
        QColor(0x6C, 0x6C, 0x6C), // 12: Grey.
        QColor(0x9A, 0xD2, 0x84), // 13: Light Green.
        QColor(0x6C, 0x5E, 0xB5), // 14: Light Blue.
        QColor(0x95, 0x95, 0x95), // 15: Light Grey.
    } };
}

// Returns the standard 16-color Commodore 128 VDC RGBI palette.
[[nodiscard]] std::array<QColor, 16> MakeVdcPalette() noexcept
{
    return { {
        QColor(0x00, 0x00, 0x00), // 0: Black.
        QColor(0x55, 0x55, 0x55), // 1: Dark Gray.
        QColor(0x00, 0x00, 0xAA), // 2: Dark Blue.
        QColor(0x55, 0x55, 0xFF), // 3: Light Blue.
        QColor(0x00, 0xAA, 0x00), // 4: Dark Green.
        QColor(0x55, 0xFF, 0x55), // 5: Light Green.
        QColor(0x00, 0xAA, 0xAA), // 6: Dark Cyan.
        QColor(0x55, 0xFF, 0xFF), // 7: Light Cyan.
        QColor(0xAA, 0x00, 0x00), // 8: Dark Red.
        QColor(0xFF, 0x55, 0x55), // 9: Light Red.
        QColor(0xAA, 0x00, 0xAA), // 10: Dark Purple.
        QColor(0xFF, 0x55, 0xFF), // 11: Light Purple.
        QColor(0xAA, 0x55, 0x00), // 12: Brown.
        QColor(0xFF, 0xFF, 0x55), // 13: Yellow.
        QColor(0xAA, 0xAA, 0xAA), // 14: Light Gray.
        QColor(0xFF, 0xFF, 0xFF), // 15: White.
    } };
}

// Returns the standard 16-color Sinclair ZX Spectrum palette (0..7 normal, 8..15 bright).
[[nodiscard]] std::array<QColor, 16> MakeZxSpectrumPalette() noexcept
{
    return { {
        QColor(0x00, 0x00, 0x00), // 0: Black.
        QColor(0x00, 0x00, 0xD7), // 1: Blue.
        QColor(0xD7, 0x00, 0x00), // 2: Red.
        QColor(0xD7, 0x00, 0xD7), // 3: Magenta.
        QColor(0x00, 0xD7, 0x00), // 4: Green.
        QColor(0x00, 0xD7, 0xD7), // 5: Cyan.
        QColor(0xD7, 0xD7, 0x00), // 6: Yellow.
        QColor(0xD7, 0xD7, 0xD7), // 7: White.
        QColor(0x00, 0x00, 0x00), // 8: Bright Black.
        QColor(0x00, 0x00, 0xFF), // 9: Bright Blue.
        QColor(0xFF, 0x00, 0x00), // 10: Bright Red.
        QColor(0xFF, 0x00, 0xFF), // 11: Bright Magenta.
        QColor(0x00, 0xFF, 0x00), // 12: Bright Green.
        QColor(0x00, 0xFF, 0xFF), // 13: Bright Cyan.
        QColor(0xFF, 0xFF, 0x00), // 14: Bright Yellow.
        QColor(0xFF, 0xFF, 0xFF), // 15: Bright White.
    } };
}

// Constructs the built-in 8-bit hardware profiles in HardwarePlatform enum order.
[[nodiscard]] std::vector<vchar64::HardwareProfile> BuildProfiles()
{
    using vchar64::HardwareAttributeModel;
    using vchar64::HardwarePlatform;
    using vchar64::HardwareProfile;

    std::vector<HardwareProfile> profiles;
    profiles.reserve(5U);

    // 0: Commodore 64 / 128 VIC-II.
    HardwareProfile c64;
    c64.platform = HardwarePlatform::kC64VicII;
    c64.cliName = "c64";
    c64.displayName = "Commodore 64 (VIC-II)";
    c64.cpuFamily = "6502";
    c64.defaultScreenChars = QSize(40, 25);
    c64.defaultCharsetSize = 256;
    c64.nativePaletteSize = 16;
    c64.usesBit7ColorSelect = false;
    c64.supportsMulticolorBit3 = true;
    c64.attributeModel = HardwareAttributeModel::kVicIIColorRam4Bit;
    c64.previewPalette16 = MakeC64VicIIPalette();
    profiles.push_back(c64);

    // 1: Atari 8-bit ANTIC Mode 4/5.
    HardwareProfile atari;
    atari.platform = HardwarePlatform::kAtari8BitAntic;
    atari.cliName = "atari";
    atari.displayName = "Atari 8-bit (ANTIC / GTIA)";
    atari.cpuFamily = "6502";
    atari.defaultScreenChars = QSize(40, 24);
    atari.defaultCharsetSize = 128;
    atari.nativePaletteSize = 128;
    atari.usesBit7ColorSelect = true;
    atari.supportsMulticolorBit3 = false;
    atari.attributeModel = HardwareAttributeModel::kAnticBit7Playfield;
    for (int i = 0; i < 16; ++i) {
        atari.previewPalette16[static_cast<size_t>(i)] = ComputeAtariGtiaColor(i * 8 + ((i == 0) ? 0 : 4));
    }
    atari.previewPalette16[1] = QColor(0xFF, 0xFF, 0xFF);
    profiles.push_back(atari);

    // 2: Commodore 16 / Plus/4 TED.
    HardwareProfile ted;
    ted.platform = HardwarePlatform::kC16Plus4Ted;
    ted.cliName = "ted";
    ted.displayName = "Commodore 16 / Plus/4 (TED)";
    ted.cpuFamily = "6502";
    ted.defaultScreenChars = QSize(40, 25);
    ted.defaultCharsetSize = 256;
    ted.nativePaletteSize = 121;
    ted.usesBit7ColorSelect = false;
    ted.supportsMulticolorBit3 = true;
    ted.attributeModel = HardwareAttributeModel::kTedLumaHueByte;
    ted.previewPalette16[0] = ComputeTedColor(0);
    for (int i = 1; i < 16; ++i) {
        ted.previewPalette16[static_cast<size_t>(i)] = ComputeTedColor(1 + 4 * 15 + (i - 1));
    }
    profiles.push_back(ted);

    // 3: Commodore 128 VDC 80-col.
    HardwareProfile vdc;
    vdc.platform = HardwarePlatform::kC128Vdc;
    vdc.cliName = "vdc";
    vdc.displayName = "Commodore 128 (VDC 80-Col)";
    vdc.cpuFamily = "6502";
    vdc.defaultScreenChars = QSize(80, 25);
    vdc.defaultCharsetSize = 512;
    vdc.nativePaletteSize = 16;
    vdc.usesBit7ColorSelect = false;
    vdc.supportsMulticolorBit3 = false;
    vdc.attributeModel = HardwareAttributeModel::kVdcAttributeByte;
    vdc.previewPalette16 = MakeVdcPalette();
    profiles.push_back(vdc);

    // 4: Sinclair ZX Spectrum.
    HardwareProfile zx_spectrum;
    zx_spectrum.platform = HardwarePlatform::kZxSpectrum;
    zx_spectrum.cliName = "zx";
    zx_spectrum.displayName = "Sinclair ZX Spectrum";
    zx_spectrum.cpuFamily = "Z80";
    zx_spectrum.defaultScreenChars = QSize(32, 24);
    zx_spectrum.defaultCharsetSize = 256;
    zx_spectrum.nativePaletteSize = 16;
    zx_spectrum.usesBit7ColorSelect = false;
    zx_spectrum.supportsMulticolorBit3 = false;
    zx_spectrum.attributeModel = HardwareAttributeModel::kZxInkPaperBrightByte;
    zx_spectrum.previewPalette16 = MakeZxSpectrumPalette();
    profiles.push_back(zx_spectrum);

    return profiles;
}

} // namespace

namespace vchar64 {

QColor HardwareProfile::nativeColor(int index) const noexcept
{
    switch (platform) {
    case HardwarePlatform::kC64VicII:
        return Palette::getColor(index);
    case HardwarePlatform::kAtari8BitAntic:
        return ComputeAtariGtiaColor(index);
    case HardwarePlatform::kC16Plus4Ted:
        return ComputeTedColor(index);
    case HardwarePlatform::kC128Vdc:
    case HardwarePlatform::kZxSpectrum:
        return previewPalette16[static_cast<size_t>(static_cast<unsigned int>(index) & 0x0FU)];
    }
    return Palette::getColor(index);
}

const HardwareProfile& GetHardwareProfile(HardwarePlatform platform)
{
    const std::vector<HardwareProfile>& profiles = AllHardwareProfiles();
    const size_t platform_index = static_cast<size_t>(platform);
    return (platform_index < profiles.size()) ? profiles[platform_index] : profiles[0];
}

const std::vector<HardwareProfile>& AllHardwareProfiles()
{
    // Intentionally leaked to avoid non-trivial static destructor order issues at exit.
    static const std::vector<HardwareProfile>* const kProfiles = new std::vector<HardwareProfile>(BuildProfiles());
    return *kProfiles;
}

bool ParseHardwarePlatformName(const QString& name, HardwarePlatform* out_platform)
{
    if (out_platform == nullptr) {
        return false;
    }
    const QString lowered = name.trimmed().toLower();
    if (lowered == QLatin1StringView("c64") || lowered == QLatin1StringView("vic2")
        || lowered == QLatin1StringView("vic-ii")) {
        *out_platform = HardwarePlatform::kC64VicII;
        return true;
    }
    if (lowered == QLatin1StringView("atari") || lowered == QLatin1StringView("atari8")
        || lowered == QLatin1StringView("antic")) {
        *out_platform = HardwarePlatform::kAtari8BitAntic;
        return true;
    }
    if (lowered == QLatin1StringView("ted") || lowered == QLatin1StringView("c16")
        || lowered == QLatin1StringView("plus4")) {
        *out_platform = HardwarePlatform::kC16Plus4Ted;
        return true;
    }
    if (lowered == QLatin1StringView("vdc") || lowered == QLatin1StringView("c128")) {
        *out_platform = HardwarePlatform::kC128Vdc;
        return true;
    }
    if (lowered == QLatin1StringView("zx") || lowered == QLatin1StringView("zxspectrum")
        || lowered == QLatin1StringView("spectrum")) {
        *out_platform = HardwarePlatform::kZxSpectrum;
        return true;
    }
    return false;
}

QByteArray SerializeHardwareProfileChunk(HardwarePlatform platform)
{
    QByteArray payload;
    payload.append(static_cast<char>(kHardwareChunkVersion));
    payload.append(static_cast<char>(static_cast<uint8_t>(platform)));
    return payload;
}

bool DeserializeHardwareProfileChunk(const QByteArray& payload, HardwarePlatform* out_platform) noexcept
{
    if (out_platform == nullptr || payload.size() < 2) {
        return false;
    }
    const uint8_t version = static_cast<uint8_t>(static_cast<unsigned char>(payload[0]));
    const uint8_t raw_platform = static_cast<uint8_t>(static_cast<unsigned char>(payload[1]));
    if (version != kHardwareChunkVersion || raw_platform > static_cast<uint8_t>(HardwarePlatform::kZxSpectrum)) {
        return false;
    }
    *out_platform = static_cast<HardwarePlatform>(raw_platform);
    return true;
}

} // namespace vchar64
