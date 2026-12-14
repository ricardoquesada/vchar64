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

#include <QtEndian>

namespace {

constexpr uint8_t kAnimChunkVersion = 1U;
constexpr size_t kMaxNameBytes = 32U;

void AppendU16Le(QByteArray& out, uint16_t value)
{
    std::array<char, 2> buf { };
    qToLittleEndian<quint16>(value, reinterpret_cast<uchar*>(buf.data()));
    out.append(buf.data(), 2);
}

[[nodiscard]] bool ReadU8(const QByteArray& in, size_t& pos, uint8_t* out) noexcept
{
    if (pos >= static_cast<size_t>(in.size())) {
        return false;
    }
    *out = static_cast<uint8_t>(static_cast<unsigned char>(in[static_cast<qsizetype>(pos++)]));
    return true;
}

[[nodiscard]] bool ReadU16Le(const QByteArray& in, size_t& pos, uint16_t* out) noexcept
{
    if (pos + 2U > static_cast<size_t>(in.size())) {
        return false;
    }
    *out = qFromLittleEndian<quint16>(
        reinterpret_cast<const uchar*>(in.constData() + static_cast<qsizetype>(pos)));
    pos += 2U;
    return true;
}

[[nodiscard]] QByteArray SanitizeAsciiName(const QString& name)
{
    QByteArray out;
    const QByteArray latin = name.trimmed().toLatin1();
    for (char ch : latin) {
        const unsigned char uch = static_cast<unsigned char>(ch);
        if (uch >= 0x20U && uch <= 0x7EU) {
            out.append(ch);
            if (static_cast<size_t>(out.size()) >= kMaxNameBytes) {
                break;
            }
        }
    }
    return out;
}

[[nodiscard]] uint8_t RotateLeftByte(uint8_t byte_val, unsigned int bits) noexcept
{
    const unsigned int shift = bits & 7U;
    if (shift == 0U) {
        return byte_val;
    }
    const unsigned int u = static_cast<unsigned int>(byte_val);
    return static_cast<uint8_t>(((u << shift) | (u >> (8U - shift))) & 0xFFU);
}

[[nodiscard]] uint8_t RotateRightByte(uint8_t byte_val, unsigned int bits) noexcept
{
    const unsigned int shift = bits & 7U;
    if (shift == 0U) {
        return byte_val;
    }
    const unsigned int u = static_cast<unsigned int>(byte_val);
    return static_cast<uint8_t>(((u >> shift) | (u << (8U - shift))) & 0xFFU);
}

} // namespace

namespace vchar64 {

uint16_t ResolveAnimatedTile(
    const AnimationSet& anim_set,
    uint16_t source_tile,
    uint64_t frame_tick) noexcept
{
    for (const TileAnimation& anim : anim_set.tileAnimations) {
        if (anim.sourceTile != source_tile || anim.frames.empty()) {
            continue;
        }
        const size_t n = anim.frames.size();
        if (n == 1U) {
            return anim.frames[0].tileIndex;
        }

        // Build effective sequence length (forward + inner reverse for ping-pong).
        const size_t seq_len = (anim.pingPong && n > 2U) ? (2U * n - 2U) : n;
        auto frame_at_seq = [&](size_t s) -> const TileAnimationFrame& {
            if (s < n) {
                return anim.frames[s];
            }
            return anim.frames[seq_len - s];
        };

        uint64_t total_duration = 0U;
        for (size_t s = 0U; s < seq_len; ++s) {
            total_duration += std::max<uint16_t>(1U, frame_at_seq(s).durationFrames);
        }
        if (total_duration == 0U) {
            return anim.frames[0].tileIndex;
        }

        uint64_t phase = frame_tick % total_duration;
        for (size_t s = 0U; s < seq_len; ++s) {
            const TileAnimationFrame& f = frame_at_seq(s);
            const uint64_t dur = std::max<uint16_t>(1U, f.durationFrames);
            if (phase < dur) {
                return f.tileIndex;
            }
            phase -= dur;
        }
        return anim.frames[0].tileIndex;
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

QByteArray SerializeAnimationChunk(const AnimationSet& anim_set)
{
    QByteArray out;
    out.append(static_cast<char>(kAnimChunkVersion));
    out.append(static_cast<char>(static_cast<uint8_t>(anim_set.videoStandard)));

    const size_t tile_count = std::min(anim_set.tileAnimations.size(), AnimationSet::kMaxTileAnimations);
    const size_t cycle_count = std::min(anim_set.charCycles.size(), AnimationSet::kMaxCharCycles);
    AppendU16Le(out, static_cast<uint16_t>(tile_count));
    AppendU16Le(out, static_cast<uint16_t>(cycle_count));

    for (size_t i = 0U; i < tile_count; ++i) {
        const TileAnimation& anim = anim_set.tileAnimations[i];
        const QByteArray name = SanitizeAsciiName(anim.name);
        out.append(static_cast<char>(static_cast<uint8_t>(name.size())));
        out.append(name);
        AppendU16Le(out, anim.sourceTile);
        out.append(static_cast<char>(anim.pingPong ? 1U : 0U));
        const size_t fcount = std::min(anim.frames.size(), AnimationSet::kMaxFramesPerAnim);
        AppendU16Le(out, static_cast<uint16_t>(fcount));
        for (size_t f = 0U; f < fcount; ++f) {
            AppendU16Le(out, anim.frames[f].tileIndex);
            AppendU16Le(out, std::max<uint16_t>(1U, anim.frames[f].durationFrames));
        }
    }

    for (size_t i = 0U; i < cycle_count; ++i) {
        const CharCycleAnimation& cyc = anim_set.charCycles[i];
        const QByteArray name = SanitizeAsciiName(cyc.name);
        out.append(static_cast<char>(static_cast<uint8_t>(name.size())));
        out.append(name);
        AppendU16Le(out, cyc.charIndex);
        out.append(static_cast<char>(static_cast<uint8_t>(cyc.direction)));
        AppendU16Le(out, std::max<uint16_t>(1U, cyc.intervalFrames));
        out.append(static_cast<char>(cyc.multicolor ? 1U : 0U));
    }

    return out;
}

bool DeserializeAnimationChunk(const QByteArray& payload, AnimationSet* out_set)
{
    if (out_set == nullptr) {
        return false;
    }
    size_t pos = 0U;
    uint8_t version = 0U;
    uint8_t standard_raw = 0U;
    uint16_t tile_count = 0U;
    uint16_t cycle_count = 0U;
    if (!ReadU8(payload, pos, &version)
        || version != kAnimChunkVersion
        || !ReadU8(payload, pos, &standard_raw)
        || !ReadU16Le(payload, pos, &tile_count)
        || !ReadU16Le(payload, pos, &cycle_count)) {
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
        uint8_t name_len = 0U;
        if (!ReadU8(payload, pos, &name_len) || pos + name_len > static_cast<size_t>(payload.size())) {
            return false;
        }
        TileAnimation anim;
        anim.name = QString::fromLatin1(
            payload.constData() + static_cast<qsizetype>(pos),
            static_cast<qsizetype>(name_len));
        pos += name_len;

        uint8_t ping_pong = 0U;
        uint16_t frame_count = 0U;
        if (!ReadU16Le(payload, pos, &anim.sourceTile)
            || !ReadU8(payload, pos, &ping_pong)
            || !ReadU16Le(payload, pos, &frame_count)
            || frame_count > AnimationSet::kMaxFramesPerAnim) {
            return false;
        }
        anim.pingPong = (ping_pong != 0U);
        anim.frames.reserve(frame_count);
        for (uint16_t f = 0U; f < frame_count; ++f) {
            TileAnimationFrame frame;
            if (!ReadU16Le(payload, pos, &frame.tileIndex)
                || !ReadU16Le(payload, pos, &frame.durationFrames)) {
                return false;
            }
            frame.durationFrames = std::max<uint16_t>(1U, frame.durationFrames);
            anim.frames.push_back(frame);
        }
        parsed.tileAnimations.push_back(std::move(anim));
    }

    for (uint16_t i = 0U; i < cycle_count; ++i) {
        uint8_t name_len = 0U;
        if (!ReadU8(payload, pos, &name_len) || pos + name_len > static_cast<size_t>(payload.size())) {
            return false;
        }
        CharCycleAnimation cyc;
        cyc.name = QString::fromLatin1(
            payload.constData() + static_cast<qsizetype>(pos),
            static_cast<qsizetype>(name_len));
        pos += name_len;

        uint8_t dir_raw = 0U;
        uint8_t mc_raw = 0U;
        if (!ReadU16Le(payload, pos, &cyc.charIndex)
            || !ReadU8(payload, pos, &dir_raw)
            || !ReadU16Le(payload, pos, &cyc.intervalFrames)
            || !ReadU8(payload, pos, &mc_raw)) {
            return false;
        }
        cyc.direction = (dir_raw <= static_cast<uint8_t>(CycleDirection::kRight))
            ? static_cast<CycleDirection>(dir_raw)
            : CycleDirection::kDown;
        cyc.intervalFrames = std::max<uint16_t>(1U, cyc.intervalFrames);
        cyc.multicolor = (mc_raw != 0U);
        parsed.charCycles.push_back(std::move(cyc));
    }

    *out_set = std::move(parsed);
    return true;
}

} // namespace vchar64
