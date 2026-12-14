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
 * @file spritebank.h
 * @brief Authentic 64-byte aligned Commodore 64 hardware sprite bank & animations (`vchar64_core`).
 *
 * Models VIC-II hardware sprites (`24x21` Hi-Res 1bpp or `12x21` Multicolor 2bpp, 63 pixel
 * bytes + 1 SpritePad/C64 attribute byte = 64 bytes per sprite), sprite overlays (hi-res
 * outline sprite composited over a multicolor fill sprite), and sprite animation sequences.
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <QByteArray>
#include <QImage>
#include <QString>

#include "core/asmdialect.h"

namespace vchar64 {

/** @brief Single VIC-II hardware sprite (`24x21` Hi-Res or `12x21` Multicolor, 64-byte aligned). */
struct HardwareSprite {
    static constexpr int kWidthPx = 24;
    static constexpr int kHeightPx = 21;
    static constexpr int kBytesPerRow = 3;
    static constexpr size_t kPixelBytes = 63U;
    static constexpr size_t kAlignedBytes = 64U;

    std::array<uint8_t, kPixelBytes> pixels { };
    uint8_t color = 1U; /**< Per-sprite `$D027+n` color (`0..15`). */
    bool multicolor = false; /**< `false` = 24x21 Hi-Res (1bpp), `true` = 12x21 Multicolor (2bpp). */
    int16_t overlaySpriteIndex = -1; /**< Optional companion sprite index rendered on top (`-1` = none). */
    QString name;

    /** @brief Reads the pen (`0..1` Hi-Res, `0..3` Multicolor) at display pixel `(x, y)` in `[0..23, 0..20]`. */
    [[nodiscard]] uint8_t pixelPen(int x, int y) const noexcept;

    /** @brief Writes pen (`0..1` Hi-Res, `0..3` Multicolor) at display pixel `(x, y)` in `[0..23, 0..20]`. */
    void setPixelPen(int x, int y, uint8_t pen) noexcept;

    /** @brief Mirrors pixels horizontally (reversing 1-bit pixels in Hi-Res or 2-bit pairs in Multicolor). */
    void flipHorizontally() noexcept;

    /** @brief Mirrors the 21 pixel rows vertically. */
    void flipVertically() noexcept;

    /** @brief Shifts pixels with wraparound by `(dx, dy)` (in 2-px steps for MC X). */
    void shift(int dx, int dy) noexcept;

    /** @brief Clears all 63 pixel bytes to `0`. */
    void clear() noexcept { pixels.fill(0U); }

    /** @brief Returns the 64th metadata byte (bit 7 = multicolor, bit 4 = overlay flag, bits 3..0 = `$D027` color). */
    [[nodiscard]] uint8_t attributeByte() const noexcept
    {
        return static_cast<uint8_t>(
            (multicolor ? 0x80U : 0x00U)
            | ((overlaySpriteIndex >= 0) ? 0x10U : 0x00U)
            | (color & 0x0FU));
    }

    /** @brief Packs the sprite into a 64-byte C64 hardware-aligned block. */
    [[nodiscard]] std::array<uint8_t, kAlignedBytes> toAlignedBlock() const noexcept;

    [[nodiscard]] bool operator==(const HardwareSprite& other) const noexcept
    {
        return pixels == other.pixels
            && color == other.color
            && multicolor == other.multicolor
            && overlaySpriteIndex == other.overlaySpriteIndex
            && name == other.name;
    }
    [[nodiscard]] bool operator!=(const HardwareSprite& other) const noexcept { return !(*this == other); }
};

/** @brief Named hardware sprite animation sequence. */
struct SpriteAnimation {
    QString name;
    std::vector<uint16_t> frames;
    uint16_t durationFrames = 6U; /**< 50 Hz / 60 Hz video frames per sprite frame (`>= 1`). */
    bool pingPong = false;

    [[nodiscard]] uint16_t resolveFrame(uint64_t frameTick) const noexcept;

    [[nodiscard]] bool operator==(const SpriteAnimation& other) const noexcept
    {
        return name == other.name
            && frames == other.frames
            && durationFrames == other.durationFrames
            && pingPong == other.pingPong;
    }
    [[nodiscard]] bool operator!=(const SpriteAnimation& other) const noexcept { return !(*this == other); }
};

/** @brief Project sprite bank storing shared `$D025`/`$D026` multicolor registers, sprites, and animations. */
struct SpriteBank {
    static constexpr size_t kMaxSprites = 256U;
    static constexpr size_t kMaxAnimations = 64U;

    uint8_t multicolor0 = 11U; /**< Shared VIC-II `$D025` Sprite Multicolor #0 (`0..15`, pen `1`). */
    uint8_t multicolor1 = 12U; /**< Shared VIC-II `$D026` Sprite Multicolor #1 (`0..15`, pen `3`). */
    std::vector<HardwareSprite> sprites;
    std::vector<SpriteAnimation> animations;

    [[nodiscard]] bool isEmpty() const noexcept
    {
        return sprites.empty() && animations.empty();
    }

    /**
     * @brief Removes the sprite at `index`, clearing or shifting `overlaySpriteIndex`
     *        and every `SpriteAnimation::frames` entry so no dangling indices remain.
     */
    bool removeSpriteAt(size_t index);

    [[nodiscard]] bool operator==(const SpriteBank& other) const noexcept
    {
        return multicolor0 == other.multicolor0
            && multicolor1 == other.multicolor1
            && sprites == other.sprites
            && animations == other.animations;
    }
    [[nodiscard]] bool operator!=(const SpriteBank& other) const noexcept { return !(*this == other); }
};

/**
 * @brief Renders `spriteIndex` (plus its optional `overlaySpriteIndex` companion) into a
 *        `24x21` `QImage::Format_ARGB32_Premultiplied` with transparent background.
 */
[[nodiscard]] QImage RenderSpriteImage(
    const SpriteBank& bank,
    int spriteIndex,
    bool includeOverlay = true);

/** @brief Packs all sprites in `bank` into contiguous 64-byte aligned hardware blocks. */
[[nodiscard]] std::vector<uint8_t> PackSpritesAligned64(const SpriteBank& bank);

/** @brief Formats `bank` as 64-byte aligned 6502 assembly in `dialect`. */
[[nodiscard]] QString FormatSpritesAsm(
    const SpriteBank& bank,
    const QString& label,
    AsmDialect dialect = AsmDialect::kDefault);

/** @brief Formats `bank` as ISO C17 `uint8_t` 64-byte aligned sprite arrays. */
[[nodiscard]] QString FormatSpritesC(
    const SpriteBank& bank,
    const QString& label);

/** @brief Serializes `bank` into a v6 `"SPRT"` metadata chunk payload. */
[[nodiscard]] QByteArray SerializeSpriteBankChunk(const SpriteBank& bank);

/** @brief Deserializes a v6 `"SPRT"` metadata chunk payload into `outBank`. */
[[nodiscard]] bool DeserializeSpriteBankChunk(const QByteArray& payload, SpriteBank* outBank);

} // namespace vchar64
