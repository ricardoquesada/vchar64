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
 * @file animation.h
 * @brief C64-aware tile frame-sequence and charset pixel-cycling animation model (`vchar64_core`).
 */

#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include <QByteArray>
#include <QString>

namespace vchar64 {

/** @brief Target video refresh standard determining frame duration in milliseconds. */
enum class VideoStandard : uint8_t {
    kPal50Hz = 0, /**< 50 Hz PAL (20 ms per VIC-II frame). */
    kNtsc60Hz = 1, /**< 60 Hz NTSC (~16.67 ms per VIC-II frame). */
};

/** @brief Cyclic shift direction for zero-extra-char C64 charset pixel-cycling animations. */
enum class CycleDirection : uint8_t {
    kUp = 0,
    kDown = 1,
    kLeft = 2,
    kRight = 3,
};

/** @brief Single frame in a frame-sequence tile animation. */
struct TileAnimationFrame {
    uint16_t tileIndex = 0U;
    uint16_t durationFrames = 8U; /**< Duration in 50 Hz PAL or 60 Hz NTSC video frames (`>= 1`). */

    [[nodiscard]] bool operator==(const TileAnimationFrame& other) const noexcept
    {
        return tileIndex == other.tileIndex && durationFrames == other.durationFrames;
    }
    [[nodiscard]] bool operator!=(const TileAnimationFrame& other) const noexcept { return !(*this == other); }
};

/** @brief Frame-sequence animation replacing `sourceTile` during playback. */
struct TileAnimation {
    QString name;
    uint16_t sourceTile = 0U;
    std::vector<TileAnimationFrame> frames;
    bool pingPong = false;

    [[nodiscard]] bool operator==(const TileAnimation& other) const noexcept
    {
        return name == other.name
            && sourceTile == other.sourceTile
            && frames == other.frames
            && pingPong == other.pingPong;
    }
    [[nodiscard]] bool operator!=(const TileAnimation& other) const noexcept { return !(*this == other); }
};

/** @brief Charset pixel-cycling animation scrolling a character glyph in place (waterfalls, torches, conveyors). */
struct CharCycleAnimation {
    QString name;
    uint16_t charIndex = 0U;
    CycleDirection direction = CycleDirection::kDown;
    uint16_t intervalFrames = 4U; /**< Frames between each 1-pixel (or 2-bit MC) shift (`>= 1`). */
    bool multicolor = false; /**< When true, horizontal shifts rotate 2-bit pixel pairs instead of 1 bit. */

    [[nodiscard]] bool operator==(const CharCycleAnimation& other) const noexcept
    {
        return name == other.name
            && charIndex == other.charIndex
            && direction == other.direction
            && intervalFrames == other.intervalFrames
            && multicolor == other.multicolor;
    }
    [[nodiscard]] bool operator!=(const CharCycleAnimation& other) const noexcept { return !(*this == other); }
};

/** @brief Project-wide background animation set (persisted in v6 `"ANIM"` chunk). */
struct AnimationSet {
    static constexpr size_t kMaxTileAnimations = 256U;
    static constexpr size_t kMaxCharCycles = 256U;
    static constexpr size_t kMaxFramesPerAnim = 64U;

    VideoStandard videoStandard = VideoStandard::kPal50Hz;
    std::vector<TileAnimation> tileAnimations;
    std::vector<CharCycleAnimation> charCycles;

    [[nodiscard]] bool isEmpty() const noexcept
    {
        return tileAnimations.empty() && charCycles.empty();
    }

    [[nodiscard]] bool operator==(const AnimationSet& other) const noexcept
    {
        return videoStandard == other.videoStandard
            && tileAnimations == other.tileAnimations
            && charCycles == other.charCycles;
    }
    [[nodiscard]] bool operator!=(const AnimationSet& other) const noexcept { return !(*this == other); }
};

/** @brief Returns frame interval in milliseconds for `standard` (`20` for PAL 50 Hz, `17` for NTSC 60 Hz). */
[[nodiscard]] constexpr int VideoStandardFrameIntervalMs(VideoStandard standard) noexcept
{
    return (standard == VideoStandard::kNtsc60Hz) ? 17 : 20;
}

/** @brief Resolves the active tile index for `sourceTile` at `frameTick`, or returns `sourceTile` if unanimated. */
[[nodiscard]] uint16_t ResolveAnimatedTile(
    const AnimationSet& animSet,
    uint16_t sourceTile,
    uint64_t frameTick) noexcept;

/** @brief Evaluates a single 8-byte glyph after applying `cycle` at `frameTick` without mutating the source charset. */
[[nodiscard]] std::array<uint8_t, 8> EvaluateCycledCharGlyph(
    const uint8_t sourceGlyph[8],
    const CharCycleAnimation& cycle,
    uint64_t frameTick) noexcept;

/** @brief Serializes `animSet` into a v6 `"ANIM"` metadata chunk payload. */
[[nodiscard]] QByteArray SerializeAnimationChunk(const AnimationSet& animSet);

/** @brief Deserializes a v6 `"ANIM"` metadata chunk payload into `outSet`. */
[[nodiscard]] bool DeserializeAnimationChunk(const QByteArray& payload, AnimationSet* outSet);

} // namespace vchar64
