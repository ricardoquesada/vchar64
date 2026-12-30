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

#include "core/animation.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

#include <QByteArray>
#include <QString>
#include <QtTypes>

#include "core/binaryio.h"

namespace {

constexpr uint8_t kAnimationChunkVersionV1 = 1U;
constexpr uint8_t kAnimationChunkVersionV2 = 2U;
constexpr int kMaxNameLength = 32;

// Returns `byte_value` rotated left by `bit_count` bits (modulo 8).
[[nodiscard]] uint8_t RotateLeftByte(uint8_t byte_value, unsigned int bit_count) noexcept
{
    const unsigned int shift = bit_count & 7U;
    if (shift == 0U) {
        return byte_value;
    }
    const unsigned int unsigned_value = static_cast<unsigned int>(byte_value);
    return static_cast<uint8_t>(((unsigned_value << shift) | (unsigned_value >> (8U - shift))) & 0xFFU);
}

// Returns `byte_value` rotated right by `bit_count` bits (modulo 8).
[[nodiscard]] uint8_t RotateRightByte(uint8_t byte_value, unsigned int bit_count) noexcept
{
    const unsigned int shift = bit_count & 7U;
    if (shift == 0U) {
        return byte_value;
    }
    const unsigned int unsigned_value = static_cast<unsigned int>(byte_value);
    return static_cast<uint8_t>(((unsigned_value >> shift) | (unsigned_value << (8U - shift))) & 0xFFU);
}

} // namespace

namespace vchar64 {

uint64_t ComputeTileAnimationLoopFrames(const TileAnimation& animation) noexcept
{
    const size_t frame_count = animation.frames.size();
    if (frame_count == 0U) {
        return 0ULL;
    }
    if (frame_count == 1U) {
        return std::max<uint16_t>(1U, animation.frames[0].durationFrames);
    }

    const size_t sequence_length = (animation.pingPong && frame_count > 2U)
        ? (2U * frame_count - 2U)
        : frame_count;
    uint64_t total_duration = 0ULL;
    for (size_t sequence_index = 0U; sequence_index < sequence_length; ++sequence_index) {
        const size_t frame_index = (sequence_index < frame_count)
            ? sequence_index
            : (sequence_length - sequence_index);
        total_duration += std::max<uint16_t>(1U, animation.frames[frame_index].durationFrames);
    }
    return total_duration;
}

int ResolveTileAnimationFrameIndex(
    const TileAnimation& animation,
    uint64_t frame_tick) noexcept
{
    const size_t frame_count = animation.frames.size();
    if (frame_count == 0U) {
        return -1;
    }
    if (frame_count == 1U) {
        return 0;
    }

    const size_t sequence_length = (animation.pingPong && frame_count > 2U)
        ? (2U * frame_count - 2U)
        : frame_count;
    const uint64_t total_duration = ComputeTileAnimationLoopFrames(animation);
    if (total_duration == 0ULL) {
        return 0;
    }

    uint64_t phase = frame_tick % total_duration;
    for (size_t sequence_index = 0U; sequence_index < sequence_length; ++sequence_index) {
        const size_t frame_index = (sequence_index < frame_count)
            ? sequence_index
            : (sequence_length - sequence_index);
        const uint64_t frame_duration = std::max<uint16_t>(1U, animation.frames[frame_index].durationFrames);
        if (phase < frame_duration) {
            return static_cast<int>(frame_index);
        }
        phase -= frame_duration;
    }
    return 0;
}

uint16_t ResolveTileAnimation(
    const TileAnimation& animation,
    uint64_t frame_tick) noexcept
{
    const int frame_index = ResolveTileAnimationFrameIndex(animation, frame_tick);
    if (frame_index < 0) {
        return animation.sourceTile;
    }
    return animation.frames[static_cast<size_t>(frame_index)].tileIndex;
}

uint16_t ResolveAnimatedTile(
    const AnimationSet& animation_set,
    uint16_t source_tile,
    uint64_t frame_tick,
    int bank_index) noexcept
{
    for (const TileAnimation& animation : animation_set.tileAnimations) {
        if (animation.bankIndex != bank_index || animation.sourceTile != source_tile || animation.frames.empty()) {
            continue;
        }
        return ResolveTileAnimation(animation, frame_tick);
    }
    return source_tile;
}

std::array<uint8_t, 8> EvaluateCycledCharGlyph(
    const uint8_t source_glyph[8],
    const CharCycleAnimation& cycle,
    uint64_t frame_tick) noexcept
{
    std::array<uint8_t, 8> result { };
    if (source_glyph == nullptr) {
        return result;
    }
    const uint64_t interval = std::max<uint16_t>(1U, cycle.intervalFrames);
    const uint64_t steps = frame_tick / interval;

    switch (cycle.direction) {
    case CycleDirection::kUp: {
        const size_t offset = static_cast<size_t>(steps % 8U);
        for (size_t row = 0U; row < 8U; ++row) {
            result[row] = source_glyph[(row + offset) % 8U];
        }
        break;
    }
    case CycleDirection::kDown: {
        const size_t offset = static_cast<size_t>(steps % 8U);
        for (size_t row = 0U; row < 8U; ++row) {
            result[row] = source_glyph[(row + 8U - offset) % 8U];
        }
        break;
    }
    case CycleDirection::kLeft: {
        const unsigned int bit_shift = static_cast<unsigned int>((steps * (cycle.multicolor ? 2U : 1U)) % 8U);
        for (size_t row = 0U; row < 8U; ++row) {
            result[row] = RotateLeftByte(source_glyph[row], bit_shift);
        }
        break;
    }
    case CycleDirection::kRight: {
        const unsigned int bit_shift = static_cast<unsigned int>((steps * (cycle.multicolor ? 2U : 1U)) % 8U);
        for (size_t row = 0U; row < 8U; ++row) {
            result[row] = RotateRightByte(source_glyph[row], bit_shift);
        }
        break;
    }
    }
    return result;
}

QByteArray SerializeAnimationChunk(const AnimationSet& animation_set)
{
    const bool has_non_zero_bank = std::any_of(
                                       animation_set.tileAnimations.begin(),
                                       animation_set.tileAnimations.end(),
                                       [](const TileAnimation& animation) { return animation.bankIndex != 0; })
        || std::any_of(
            animation_set.charCycles.begin(),
            animation_set.charCycles.end(),
            [](const CharCycleAnimation& cycle) { return cycle.bankIndex != 0; });
    const uint8_t chunk_version = has_non_zero_bank ? kAnimationChunkVersionV2 : kAnimationChunkVersionV1;

    QByteArray payload;
    payload.append(static_cast<char>(chunk_version));
    payload.append(static_cast<char>(static_cast<uint8_t>(animation_set.videoStandard)));

    const size_t tile_count = std::min(animation_set.tileAnimations.size(), AnimationSet::kMaxTileAnimations);
    const size_t cycle_count = std::min(animation_set.charCycles.size(), AnimationSet::kMaxCharCycles);
    AppendUint16Le(payload, static_cast<uint16_t>(tile_count));
    AppendUint16Le(payload, static_cast<uint16_t>(cycle_count));

    for (size_t animation_index = 0U; animation_index < tile_count; ++animation_index) {
        const TileAnimation& animation = animation_set.tileAnimations[animation_index];
        const QByteArray name = SanitizePrintableAsciiBytes(
            animation.name, static_cast<size_t>(kMaxNameLength));
        payload.append(static_cast<char>(static_cast<uint8_t>(name.size())));
        payload.append(name);
        if (chunk_version >= kAnimationChunkVersionV2) {
            payload.append(static_cast<char>(static_cast<uint8_t>(std::clamp(animation.bankIndex, 0, 255))));
        }
        AppendUint16Le(payload, animation.sourceTile);
        payload.append(static_cast<char>(animation.pingPong ? 1U : 0U));
        const size_t frame_count = std::min(animation.frames.size(), AnimationSet::kMaxFramesPerAnim);
        AppendUint16Le(payload, static_cast<uint16_t>(frame_count));
        for (size_t frame_index = 0U; frame_index < frame_count; ++frame_index) {
            AppendUint16Le(payload, animation.frames[frame_index].tileIndex);
            AppendUint16Le(payload, std::max<uint16_t>(1U, animation.frames[frame_index].durationFrames));
        }
    }

    for (size_t cycle_index = 0U; cycle_index < cycle_count; ++cycle_index) {
        const CharCycleAnimation& cycle = animation_set.charCycles[cycle_index];
        const QByteArray name = SanitizePrintableAsciiBytes(
            cycle.name, static_cast<size_t>(kMaxNameLength));
        payload.append(static_cast<char>(static_cast<uint8_t>(name.size())));
        payload.append(name);
        if (chunk_version >= kAnimationChunkVersionV2) {
            payload.append(static_cast<char>(static_cast<uint8_t>(std::clamp(cycle.bankIndex, 0, 255))));
        }
        AppendUint16Le(payload, cycle.charIndex);
        payload.append(static_cast<char>(static_cast<uint8_t>(cycle.direction)));
        AppendUint16Le(payload, std::max<uint16_t>(1U, cycle.intervalFrames));
        payload.append(static_cast<char>(cycle.multicolor ? 1U : 0U));
    }

    return payload;
}

bool DeserializeAnimationChunk(
    const QByteArray& payload,
    AnimationSet* out_set,
    int max_tiles,
    int max_chars)
{
    if (out_set == nullptr) {
        return false;
    }
    size_t offset = 0U;
    uint8_t version = 0U;
    uint8_t standard_raw = 0U;
    uint16_t tile_count = 0U;
    uint16_t cycle_count = 0U;
    if (!ReadUint8(payload, offset, &version)
        || (version != kAnimationChunkVersionV1 && version != kAnimationChunkVersionV2)
        || !ReadUint8(payload, offset, &standard_raw)
        || standard_raw > static_cast<uint8_t>(VideoStandard::kNtsc60Hz)
        || !ReadUint16Le(payload, offset, &tile_count)
        || !ReadUint16Le(payload, offset, &cycle_count)) {
        return false;
    }
    if (tile_count > AnimationSet::kMaxTileAnimations || cycle_count > AnimationSet::kMaxCharCycles) {
        return false;
    }

    AnimationSet parsed;
    parsed.videoStandard = static_cast<VideoStandard>(standard_raw);
    parsed.tileAnimations.reserve(tile_count);
    parsed.charCycles.reserve(cycle_count);

    const size_t payload_size = static_cast<size_t>(payload.size());
    for (uint16_t animation_index = 0U; animation_index < tile_count; ++animation_index) {
        uint8_t name_length = 0U;
        if (!ReadUint8(payload, offset, &name_length)
            || static_cast<int>(name_length) > kMaxNameLength
            || payload_size - offset < static_cast<size_t>(name_length)) {
            return false;
        }
        TileAnimation animation;
        if (name_length > 0U) {
            animation.name = SanitizePrintableAsciiName(
                QString::fromLatin1(
                    payload.constData() + static_cast<qsizetype>(offset),
                    static_cast<qsizetype>(name_length)),
                kMaxNameLength);
            offset += static_cast<size_t>(name_length);
        }

        uint8_t bank_index_raw = 0U;
        uint8_t ping_pong = 0U;
        uint16_t frame_count = 0U;
        if ((version >= kAnimationChunkVersionV2 && !ReadUint8(payload, offset, &bank_index_raw))
            || !ReadUint16Le(payload, offset, &animation.sourceTile)
            || !ReadUint8(payload, offset, &ping_pong)
            || ping_pong > 1U
            || !ReadUint16Le(payload, offset, &frame_count)
            || frame_count > AnimationSet::kMaxFramesPerAnim) {
            return false;
        }
        animation.bankIndex = static_cast<int>(bank_index_raw);
        animation.pingPong = (ping_pong != 0U);
        animation.frames.reserve(frame_count);
        for (uint16_t frame_index = 0U; frame_index < frame_count; ++frame_index) {
            TileAnimationFrame frame;
            if (!ReadUint16Le(payload, offset, &frame.tileIndex)
                || !ReadUint16Le(payload, offset, &frame.durationFrames)) {
                return false;
            }
            frame.durationFrames = std::max<uint16_t>(1U, frame.durationFrames);
            if (max_tiles <= 0 || static_cast<int>(frame.tileIndex) < max_tiles) {
                animation.frames.push_back(frame);
            }
        }
        const bool source_in_bounds = (max_tiles <= 0 || static_cast<int>(animation.sourceTile) < max_tiles);
        const bool lost_all_frames = (frame_count > 0U && animation.frames.empty());
        if (source_in_bounds && !lost_all_frames) {
            parsed.tileAnimations.push_back(std::move(animation));
        }
    }

    for (uint16_t cycle_index = 0U; cycle_index < cycle_count; ++cycle_index) {
        uint8_t name_length = 0U;
        if (!ReadUint8(payload, offset, &name_length)
            || static_cast<int>(name_length) > kMaxNameLength
            || payload_size - offset < static_cast<size_t>(name_length)) {
            return false;
        }
        CharCycleAnimation cycle;
        if (name_length > 0U) {
            cycle.name = SanitizePrintableAsciiName(
                QString::fromLatin1(
                    payload.constData() + static_cast<qsizetype>(offset),
                    static_cast<qsizetype>(name_length)),
                kMaxNameLength);
            offset += static_cast<size_t>(name_length);
        }

        uint8_t bank_index_raw = 0U;
        uint8_t direction_raw = 0U;
        uint8_t multicolor_raw = 0U;
        if ((version >= kAnimationChunkVersionV2 && !ReadUint8(payload, offset, &bank_index_raw))
            || !ReadUint16Le(payload, offset, &cycle.charIndex)
            || !ReadUint8(payload, offset, &direction_raw)
            || direction_raw > static_cast<uint8_t>(CycleDirection::kRight)
            || !ReadUint16Le(payload, offset, &cycle.intervalFrames)
            || !ReadUint8(payload, offset, &multicolor_raw)
            || multicolor_raw > 1U) {
            return false;
        }
        cycle.bankIndex = static_cast<int>(bank_index_raw);
        cycle.direction = static_cast<CycleDirection>(direction_raw);
        cycle.intervalFrames = std::max<uint16_t>(1U, cycle.intervalFrames);
        cycle.multicolor = (multicolor_raw != 0U);
        if (max_chars <= 0 || static_cast<int>(cycle.charIndex) < max_chars) {
            parsed.charCycles.push_back(std::move(cycle));
        }
    }

    if (offset != payload_size) {
        return false;
    }

    *out_set = std::move(parsed);
    return true;
}

} // namespace vchar64
