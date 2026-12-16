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

// Implementation of C64 tile frame-sequence and charset pixel-cycling animations.

#include "core/animation.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

#include <QByteArray>
#include <QString>
#include <QtEndian>
#include <QtGlobal>

namespace {

constexpr uint8_t kAnimationChunkVersion = 1U;
constexpr size_t kMaxNameBytes = 32U;

// Appends `value` as two little-endian bytes to `output`.
void AppendUint16Le(QByteArray& output, uint16_t value)
{
    std::array<char, 2> buffer { };
    qToLittleEndian<quint16>(value, reinterpret_cast<uchar*>(buffer.data()));
    output.append(buffer.data(), 2);
}

// Reads one byte from `input` at `offset` into `out_value` and advances
// `offset`. Returns false if `input` has no remaining bytes.
[[nodiscard]] bool ReadUint8(const QByteArray& input, size_t& offset, uint8_t* out_value) noexcept
{
    if (offset >= static_cast<size_t>(input.size())) {
        return false;
    }
    *out_value = static_cast<uint8_t>(static_cast<unsigned char>(input[static_cast<qsizetype>(offset++)]));
    return true;
}

// Reads a 16-bit little-endian integer from `input` at `offset` into
// `out_value` and advances `offset` by 2. Returns false if fewer than two bytes
// remain.
[[nodiscard]] bool ReadUint16Le(const QByteArray& input, size_t& offset, uint16_t* out_value) noexcept
{
    if (offset + 2U > static_cast<size_t>(input.size())) {
        return false;
    }
    *out_value = qFromLittleEndian<quint16>(
        reinterpret_cast<const uchar*>(input.constData() + static_cast<qsizetype>(offset)));
    offset += 2U;
    return true;
}

// Trims `name`, keeps printable ASCII bytes (0x20..0x7E), and caps the result
// at `kMaxNameBytes` bytes.
[[nodiscard]] QByteArray SanitizeAsciiName(const QString& name)
{
    QByteArray sanitized;
    const QByteArray latin1_bytes = name.trimmed().toLatin1();
    for (char character : latin1_bytes) {
        const unsigned char unsigned_byte = static_cast<unsigned char>(character);
        if (unsigned_byte >= 0x20U && unsigned_byte <= 0x7EU) {
            sanitized.append(character);
            if (static_cast<size_t>(sanitized.size()) >= kMaxNameBytes) {
                break;
            }
        }
    }
    return sanitized;
}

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

uint16_t ResolveAnimatedTile(
    const AnimationSet& animation_set,
    uint16_t source_tile,
    uint64_t frame_tick) noexcept
{
    for (const TileAnimation& animation : animation_set.tileAnimations) {
        if (animation.sourceTile != source_tile || animation.frames.empty()) {
            continue;
        }
        const size_t frame_count = animation.frames.size();
        if (frame_count == 1U) {
            return animation.frames[0].tileIndex;
        }

        // Build effective sequence length (forward + inner reverse for ping-pong).
        const size_t sequence_length = (animation.pingPong && frame_count > 2U)
            ? (2U * frame_count - 2U)
            : frame_count;
        auto frame_at_sequence = [&](size_t sequence_index) -> const TileAnimationFrame& {
            if (sequence_index < frame_count) {
                return animation.frames[sequence_index];
            }
            return animation.frames[sequence_length - sequence_index];
        };

        uint64_t total_duration = 0U;
        for (size_t sequence_index = 0U; sequence_index < sequence_length; ++sequence_index) {
            total_duration += std::max<uint16_t>(1U, frame_at_sequence(sequence_index).durationFrames);
        }
        if (total_duration == 0U) {
            return animation.frames[0].tileIndex;
        }

        uint64_t phase = frame_tick % total_duration;
        for (size_t sequence_index = 0U; sequence_index < sequence_length; ++sequence_index) {
            const TileAnimationFrame& frame = frame_at_sequence(sequence_index);
            const uint64_t frame_duration = std::max<uint16_t>(1U, frame.durationFrames);
            if (phase < frame_duration) {
                return frame.tileIndex;
            }
            phase -= frame_duration;
        }
        return animation.frames[0].tileIndex;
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
    QByteArray payload;
    payload.append(static_cast<char>(kAnimationChunkVersion));
    payload.append(static_cast<char>(static_cast<uint8_t>(animation_set.videoStandard)));

    const size_t tile_count = std::min(animation_set.tileAnimations.size(), AnimationSet::kMaxTileAnimations);
    const size_t cycle_count = std::min(animation_set.charCycles.size(), AnimationSet::kMaxCharCycles);
    AppendUint16Le(payload, static_cast<uint16_t>(tile_count));
    AppendUint16Le(payload, static_cast<uint16_t>(cycle_count));

    for (size_t i = 0U; i < tile_count; ++i) {
        const TileAnimation& animation = animation_set.tileAnimations[i];
        const QByteArray name = SanitizeAsciiName(animation.name);
        payload.append(static_cast<char>(static_cast<uint8_t>(name.size())));
        payload.append(name);
        AppendUint16Le(payload, animation.sourceTile);
        payload.append(static_cast<char>(animation.pingPong ? 1U : 0U));
        const size_t frame_count = std::min(animation.frames.size(), AnimationSet::kMaxFramesPerAnim);
        AppendUint16Le(payload, static_cast<uint16_t>(frame_count));
        for (size_t frame_index = 0U; frame_index < frame_count; ++frame_index) {
            AppendUint16Le(payload, animation.frames[frame_index].tileIndex);
            AppendUint16Le(payload, std::max<uint16_t>(1U, animation.frames[frame_index].durationFrames));
        }
    }

    for (size_t i = 0U; i < cycle_count; ++i) {
        const CharCycleAnimation& cycle = animation_set.charCycles[i];
        const QByteArray name = SanitizeAsciiName(cycle.name);
        payload.append(static_cast<char>(static_cast<uint8_t>(name.size())));
        payload.append(name);
        AppendUint16Le(payload, cycle.charIndex);
        payload.append(static_cast<char>(static_cast<uint8_t>(cycle.direction)));
        AppendUint16Le(payload, std::max<uint16_t>(1U, cycle.intervalFrames));
        payload.append(static_cast<char>(cycle.multicolor ? 1U : 0U));
    }

    return payload;
}

bool DeserializeAnimationChunk(const QByteArray& payload, AnimationSet* out_set)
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
        || version != kAnimationChunkVersion
        || !ReadUint8(payload, offset, &standard_raw)
        || !ReadUint16Le(payload, offset, &tile_count)
        || !ReadUint16Le(payload, offset, &cycle_count)) {
        return false;
    }
    if (tile_count > AnimationSet::kMaxTileAnimations || cycle_count > AnimationSet::kMaxCharCycles) {
        return false;
    }

    AnimationSet parsed;
    parsed.videoStandard = (standard_raw == static_cast<uint8_t>(VideoStandard::kNtsc60Hz))
        ? VideoStandard::kNtsc60Hz
        : VideoStandard::kPal50Hz;
    parsed.tileAnimations.reserve(tile_count);
    parsed.charCycles.reserve(cycle_count);

    for (uint16_t i = 0U; i < tile_count; ++i) {
        uint8_t name_length = 0U;
        if (!ReadUint8(payload, offset, &name_length) || offset + name_length > static_cast<size_t>(payload.size())) {
            return false;
        }
        TileAnimation animation;
        animation.name = QString::fromLatin1(
            payload.constData() + static_cast<qsizetype>(offset),
            static_cast<qsizetype>(name_length));
        offset += name_length;

        uint8_t ping_pong = 0U;
        uint16_t frame_count = 0U;
        if (!ReadUint16Le(payload, offset, &animation.sourceTile)
            || !ReadUint8(payload, offset, &ping_pong)
            || !ReadUint16Le(payload, offset, &frame_count)
            || frame_count > AnimationSet::kMaxFramesPerAnim) {
            return false;
        }
        animation.pingPong = (ping_pong != 0U);
        animation.frames.reserve(frame_count);
        for (uint16_t frame_index = 0U; frame_index < frame_count; ++frame_index) {
            TileAnimationFrame frame;
            if (!ReadUint16Le(payload, offset, &frame.tileIndex)
                || !ReadUint16Le(payload, offset, &frame.durationFrames)) {
                return false;
            }
            frame.durationFrames = std::max<uint16_t>(1U, frame.durationFrames);
            animation.frames.push_back(frame);
        }
        parsed.tileAnimations.push_back(std::move(animation));
    }

    for (uint16_t i = 0U; i < cycle_count; ++i) {
        uint8_t name_length = 0U;
        if (!ReadUint8(payload, offset, &name_length) || offset + name_length > static_cast<size_t>(payload.size())) {
            return false;
        }
        CharCycleAnimation cycle;
        cycle.name = QString::fromLatin1(
            payload.constData() + static_cast<qsizetype>(offset),
            static_cast<qsizetype>(name_length));
        offset += name_length;

        uint8_t direction_raw = 0U;
        uint8_t multicolor_raw = 0U;
        if (!ReadUint16Le(payload, offset, &cycle.charIndex)
            || !ReadUint8(payload, offset, &direction_raw)
            || !ReadUint16Le(payload, offset, &cycle.intervalFrames)
            || !ReadUint8(payload, offset, &multicolor_raw)) {
            return false;
        }
        cycle.direction = (direction_raw <= static_cast<uint8_t>(CycleDirection::kRight))
            ? static_cast<CycleDirection>(direction_raw)
            : CycleDirection::kDown;
        cycle.intervalFrames = std::max<uint16_t>(1U, cycle.intervalFrames);
        cycle.multicolor = (multicolor_raw != 0U);
        parsed.charCycles.push_back(std::move(cycle));
    }

    *out_set = std::move(parsed);
    return true;
}

} // namespace vchar64
