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

// Implementation of 64-byte aligned C64 hardware sprites, overlay rendering, and export codecs.

#include "core/spritebank.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include <QColor>
#include <QRgb>
#include <QTextStream>
#include <QtEndian>

#include "palette.h"

namespace {

constexpr uint8_t kSpriteChunkVersion = 1U;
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

[[nodiscard]] QString SanitizeIdentifier(const QString& raw)
{
    QString out;
    for (const QChar ch : raw) {
        if (ch.isLetterOrNumber() || ch == QLatin1Char('_')) {
            out.append(ch);
        } else {
            out.append(QLatin1Char('_'));
        }
    }
    if (out.isEmpty() || out[0].isDigit()) {
        out.prepend(QLatin1Char('_'));
    }
    return out;
}

void PaintSpriteLayer(
    QImage& target,
    const vchar64::HardwareSprite& sprite,
    uint8_t mc0,
    uint8_t mc1)
{
    const QRgb c_sprite = Palette::getColor(static_cast<int>(sprite.color & 0x0FU)).rgba();
    const QRgb c_mc0 = Palette::getColor(static_cast<int>(mc0 & 0x0FU)).rgba();
    const QRgb c_mc1 = Palette::getColor(static_cast<int>(mc1 & 0x0FU)).rgba();

    for (int y = 0; y < vchar64::HardwareSprite::kHeightPx; ++y) {
        QRgb* const scanline = static_cast<QRgb*>(static_cast<void*>(target.scanLine(y)));
        for (int x = 0; x < vchar64::HardwareSprite::kWidthPx; ++x) {
            const uint8_t pen = sprite.pixelPen(x, y);
            if (pen == 0U) {
                continue;
            }
            if (!sprite.multicolor) {
                scanline[x] = c_sprite;
            } else {
                // VIC-II sprite multicolor decoding:
                // 01 -> $D025 (mc0), 10 -> $D027+n (sprite color), 11 -> $D026 (mc1).
                if (pen == 1U) {
                    scanline[x] = c_mc0;
                } else if (pen == 2U) {
                    scanline[x] = c_sprite;
                } else {
                    scanline[x] = c_mc1;
                }
            }
        }
    }
}

} // namespace

namespace vchar64 {

uint8_t HardwareSprite::pixelPen(int x, int y) const noexcept
{
    if (x < 0 || x >= kWidthPx || y < 0 || y >= kHeightPx) {
        return 0U;
    }
    const size_t byte_off = static_cast<size_t>(y * kBytesPerRow + (x / 8));
    const uint8_t byte_val = pixels[byte_off];
    if (!multicolor) {
        const unsigned int shift = static_cast<unsigned int>(7 - (x % 8));
        return static_cast<uint8_t>((static_cast<unsigned int>(byte_val) >> shift) & 0x01U);
    }
    const int pair_in_byte = (x % 8) / 2;
    const unsigned int shift = static_cast<unsigned int>(6 - (pair_in_byte * 2));
    return static_cast<uint8_t>((static_cast<unsigned int>(byte_val) >> shift) & 0x03U);
}

void HardwareSprite::setPixelPen(int x, int y, uint8_t pen) noexcept
{
    if (x < 0 || x >= kWidthPx || y < 0 || y >= kHeightPx) {
        return;
    }
    const size_t byte_off = static_cast<size_t>(y * kBytesPerRow + (x / 8));
    if (!multicolor) {
        const unsigned int shift = static_cast<unsigned int>(7 - (x % 8));
        const uint8_t mask = static_cast<uint8_t>(1U << shift);
        if ((pen & 0x01U) != 0U) {
            pixels[byte_off] = static_cast<uint8_t>(pixels[byte_off] | mask);
        } else {
            pixels[byte_off] = static_cast<uint8_t>(pixels[byte_off] & static_cast<uint8_t>(~mask));
        }
        return;
    }
    const int pair_in_byte = (x % 8) / 2;
    const unsigned int shift = static_cast<unsigned int>(6 - (pair_in_byte * 2));
    const uint8_t clear_mask = static_cast<uint8_t>(~(0x03U << shift));
    const uint8_t bits = static_cast<uint8_t>((static_cast<unsigned int>(pen) & 0x03U) << shift);
    pixels[byte_off] = static_cast<uint8_t>((pixels[byte_off] & clear_mask) | bits);
}

void HardwareSprite::flipHorizontally() noexcept
{
    HardwareSprite copy = *this;
    const int step = multicolor ? 2 : 1;
    for (int y = 0; y < kHeightPx; ++y) {
        for (int x = 0; x < kWidthPx; x += step) {
            const int src_x = kWidthPx - step - x;
            setPixelPen(x, y, copy.pixelPen(src_x, y));
        }
    }
}

void HardwareSprite::flipVertically() noexcept
{
    for (int y = 0; y < kHeightPx / 2; ++y) {
        const size_t top = static_cast<size_t>(y * kBytesPerRow);
        const size_t bot = static_cast<size_t>((kHeightPx - 1 - y) * kBytesPerRow);
        for (size_t b = 0U; b < static_cast<size_t>(kBytesPerRow); ++b) {
            std::swap(pixels[top + b], pixels[bot + b]);
        }
    }
}

void HardwareSprite::shift(int dx, int dy) noexcept
{
    HardwareSprite copy = *this;
    const int step = multicolor ? 2 : 1;
    const int shift_x = dx * step;
    for (int y = 0; y < kHeightPx; ++y) {
        const int src_y = ((y - dy) % kHeightPx + kHeightPx) % kHeightPx;
        for (int x = 0; x < kWidthPx; x += step) {
            const int src_x = ((x - shift_x) % kWidthPx + kWidthPx) % kWidthPx;
            setPixelPen(x, y, copy.pixelPen(src_x, src_y));
        }
    }
}

std::array<uint8_t, HardwareSprite::kAlignedBytes> HardwareSprite::toAlignedBlock() const noexcept
{
    std::array<uint8_t, kAlignedBytes> block { };
    std::copy(pixels.begin(), pixels.end(), block.begin());
    block[kPixelBytes] = attributeByte();
    return block;
}

uint16_t SpriteAnimation::resolveFrame(uint64_t frame_tick) const noexcept
{
    if (frames.empty()) {
        return 0U;
    }
    const size_t n = frames.size();
    if (n == 1U) {
        return frames[0];
    }
    const uint64_t dur = std::max<uint16_t>(1U, durationFrames);
    const size_t seq_len = (pingPong && n > 2U) ? (2U * n - 2U) : n;
    const size_t idx = static_cast<size_t>((frame_tick / dur) % seq_len);
    return (idx < n) ? frames[idx] : frames[seq_len - idx];
}

bool SpriteBank::removeSpriteAt(size_t index)
{
    if (index >= sprites.size()) {
        return false;
    }
    sprites.erase(sprites.begin() + static_cast<std::ptrdiff_t>(index));
    const int removed = static_cast<int>(index);
    for (HardwareSprite& sp : sprites) {
        if (sp.overlaySpriteIndex == removed) {
            sp.overlaySpriteIndex = -1;
        } else if (sp.overlaySpriteIndex > removed) {
            --sp.overlaySpriteIndex;
        }
    }
    for (SpriteAnimation& anim : animations) {
        std::vector<uint16_t> updated;
        updated.reserve(anim.frames.size());
        for (const uint16_t frame_idx : anim.frames) {
            if (static_cast<size_t>(frame_idx) == index) {
                continue;
            }
            if (static_cast<size_t>(frame_idx) > index) {
                updated.push_back(static_cast<uint16_t>(frame_idx - 1U));
            } else {
                updated.push_back(frame_idx);
            }
        }
        anim.frames = std::move(updated);
    }
    return true;
}

QImage RenderSpriteImage(
    const SpriteBank& bank,
    int sprite_index,
    bool include_overlay)
{
    QImage image(HardwareSprite::kWidthPx, HardwareSprite::kHeightPx, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    if (sprite_index < 0 || sprite_index >= static_cast<int>(bank.sprites.size())) {
        return image;
    }

    const HardwareSprite& base = bank.sprites[static_cast<size_t>(sprite_index)];
    PaintSpriteLayer(image, base, bank.multicolor0, bank.multicolor1);

    if (include_overlay
        && base.overlaySpriteIndex >= 0
        && base.overlaySpriteIndex != sprite_index
        && base.overlaySpriteIndex < static_cast<int>(bank.sprites.size())) {
        const HardwareSprite& overlay = bank.sprites[static_cast<size_t>(base.overlaySpriteIndex)];
        PaintSpriteLayer(image, overlay, bank.multicolor0, bank.multicolor1);
    }
    return image;
}

std::vector<uint8_t> PackSpritesAligned64(const SpriteBank& bank)
{
    std::vector<uint8_t> out;
    out.reserve(bank.sprites.size() * HardwareSprite::kAlignedBytes);
    for (const HardwareSprite& sprite : bank.sprites) {
        const std::array<uint8_t, HardwareSprite::kAlignedBytes> block = sprite.toAlignedBlock();
        out.insert(out.end(), block.begin(), block.end());
    }
    return out;
}

QString FormatSpritesAsm(
    const SpriteBank& bank,
    const QString& label,
    AsmDialect dialect)
{
    const AsmDialectSpec& spec = GetAsmDialectSpec(dialect);
    const QString clean = SanitizeIdentifier(label);
    QString out_str;
    QTextStream out(&out_str);

    out << spec.commentPrefix << "C64 Hardware Sprites (64-byte aligned)\n";
    out << FormatAsmHexConst(dialect, clean.toUpper() + QStringLiteral("_MC0"), bank.multicolor0 & 0x0FU, 2) << "\n";
    out << FormatAsmHexConst(dialect, clean.toUpper() + QStringLiteral("_MC1"), bank.multicolor1 & 0x0FU, 2) << "\n";
    out << FormatAsmDecConst(dialect, clean.toUpper() + QStringLiteral("_COUNT"), bank.sprites.size()) << "\n\n";
    out << FormatAsmLabel(dialect, clean) << "\n";

    for (size_t idx = 0U; idx < bank.sprites.size(); ++idx) {
        const HardwareSprite& sprite = bank.sprites[idx];
        const std::array<uint8_t, HardwareSprite::kAlignedBytes> block = sprite.toAlignedBlock();
        out << spec.commentPrefix << "Sprite " << idx;
        if (!sprite.name.isEmpty()) {
            out << " (" << sprite.name << ")";
        }
        out << " [" << (sprite.multicolor ? "MC" : "HR") << ", color $"
            << QString::number(sprite.color & 0x0FU, 16).rightJustified(2, QLatin1Char('0')) << "]\n";

        for (size_t offset = 0U; offset < block.size(); offset += 16U) {
            out << spec.byteDirective;
            const size_t cols = std::min<size_t>(16U, block.size() - offset);
            for (size_t c = 0U; c < cols; ++c) {
                if (c != 0U) {
                    out << ",";
                }
                out << "$" << QString::number(block[offset + c], 16).rightJustified(2, QLatin1Char('0'));
            }
            out << "\n";
        }
    }
    return out_str;
}

QString FormatSpritesC(
    const SpriteBank& bank,
    const QString& label)
{
    const QString clean = SanitizeIdentifier(label);
    const std::vector<uint8_t> packed = PackSpritesAligned64(bank);
    QString out_str;
    QTextStream out(&out_str);

    out << "#include <stdint.h>\n\n";
    out << "#define " << clean.toUpper() << "_MC0 " << static_cast<unsigned int>(bank.multicolor0 & 0x0FU) << "U\n";
    out << "#define " << clean.toUpper() << "_MC1 " << static_cast<unsigned int>(bank.multicolor1 & 0x0FU) << "U\n";
    out << "#define " << clean.toUpper() << "_COUNT " << bank.sprites.size() << "U\n\n";

    if (packed.empty()) {
        out << "/* No sprites defined. */\n";
        return out_str;
    }

    out << "const uint8_t " << clean << "[" << packed.size() << "] = {\n";
    for (size_t offset = 0U; offset < packed.size(); offset += 16U) {
        const size_t cols = std::min<size_t>(16U, packed.size() - offset);
        out << "    ";
        for (size_t c = 0U; c < cols; ++c) {
            out << "0x" << QString::number(packed[offset + c], 16).rightJustified(2, QLatin1Char('0'));
            if (offset + c + 1U < packed.size()) {
                out << ", ";
            }
        }
        out << "\n";
    }
    out << "};\n";
    return out_str;
}

QByteArray SerializeSpriteBankChunk(const SpriteBank& bank)
{
    QByteArray out;
    out.append(static_cast<char>(kSpriteChunkVersion));
    out.append(static_cast<char>(bank.multicolor0 & 0x0FU));
    out.append(static_cast<char>(bank.multicolor1 & 0x0FU));

    const size_t sprite_count = std::min(bank.sprites.size(), SpriteBank::kMaxSprites);
    const size_t anim_count = std::min(bank.animations.size(), SpriteBank::kMaxAnimations);
    AppendU16Le(out, static_cast<uint16_t>(sprite_count));
    AppendU16Le(out, static_cast<uint16_t>(anim_count));

    for (size_t i = 0U; i < sprite_count; ++i) {
        const HardwareSprite& sp = bank.sprites[i];
        const QByteArray name = SanitizeAsciiName(sp.name);
        out.append(static_cast<char>(static_cast<uint8_t>(name.size())));
        out.append(name);
        out.append(static_cast<char>(sp.color & 0x0FU));
        out.append(static_cast<char>(sp.multicolor ? 1U : 0U));
        AppendU16Le(out, static_cast<uint16_t>(sp.overlaySpriteIndex));
        out.append(reinterpret_cast<const char*>(sp.pixels.data()), static_cast<qsizetype>(sp.pixels.size()));
    }

    for (size_t i = 0U; i < anim_count; ++i) {
        const SpriteAnimation& anim = bank.animations[i];
        const QByteArray name = SanitizeAsciiName(anim.name);
        out.append(static_cast<char>(static_cast<uint8_t>(name.size())));
        out.append(name);
        AppendU16Le(out, std::max<uint16_t>(1U, anim.durationFrames));
        out.append(static_cast<char>(anim.pingPong ? 1U : 0U));
        const size_t fcount = std::min<size_t>(anim.frames.size(), 64U);
        AppendU16Le(out, static_cast<uint16_t>(fcount));
        for (size_t f = 0U; f < fcount; ++f) {
            AppendU16Le(out, anim.frames[f]);
        }
    }

    return out;
}

bool DeserializeSpriteBankChunk(const QByteArray& payload, SpriteBank* out_bank)
{
    if (out_bank == nullptr) {
        return false;
    }
    size_t pos = 0U;
    uint8_t version = 0U;
    uint8_t mc0 = 0U;
    uint8_t mc1 = 0U;
    uint16_t sprite_count = 0U;
    uint16_t anim_count = 0U;
    if (!ReadU8(payload, pos, &version)
        || version != kSpriteChunkVersion
        || !ReadU8(payload, pos, &mc0)
        || !ReadU8(payload, pos, &mc1)
        || !ReadU16Le(payload, pos, &sprite_count)
        || !ReadU16Le(payload, pos, &anim_count)) {
        return false;
    }
    if (sprite_count > SpriteBank::kMaxSprites || anim_count > SpriteBank::kMaxAnimations) {
        return false;
    }

    SpriteBank parsed;
    parsed.multicolor0 = static_cast<uint8_t>(mc0 & 0x0FU);
    parsed.multicolor1 = static_cast<uint8_t>(mc1 & 0x0FU);
    parsed.sprites.reserve(sprite_count);
    parsed.animations.reserve(anim_count);

    for (uint16_t i = 0U; i < sprite_count; ++i) {
        uint8_t name_len = 0U;
        if (!ReadU8(payload, pos, &name_len) || pos + name_len > static_cast<size_t>(payload.size())) {
            return false;
        }
        HardwareSprite sp;
        sp.name = QString::fromLatin1(
            payload.constData() + static_cast<qsizetype>(pos),
            static_cast<qsizetype>(name_len));
        pos += name_len;

        uint8_t col = 0U;
        uint8_t mc = 0U;
        uint16_t ov_raw = 0U;
        if (!ReadU8(payload, pos, &col)
            || !ReadU8(payload, pos, &mc)
            || !ReadU16Le(payload, pos, &ov_raw)
            || pos + HardwareSprite::kPixelBytes > static_cast<size_t>(payload.size())) {
            return false;
        }
        sp.color = static_cast<uint8_t>(col & 0x0FU);
        sp.multicolor = (mc != 0U);
        sp.overlaySpriteIndex = static_cast<int16_t>(ov_raw);
        const char* const px_src = payload.constData() + static_cast<qsizetype>(pos);
        for (size_t b = 0U; b < HardwareSprite::kPixelBytes; ++b) {
            sp.pixels[b] = static_cast<uint8_t>(static_cast<unsigned char>(px_src[b]));
        }
        pos += HardwareSprite::kPixelBytes;
        parsed.sprites.push_back(std::move(sp));
    }

    for (uint16_t i = 0U; i < anim_count; ++i) {
        uint8_t name_len = 0U;
        if (!ReadU8(payload, pos, &name_len) || pos + name_len > static_cast<size_t>(payload.size())) {
            return false;
        }
        SpriteAnimation anim;
        anim.name = QString::fromLatin1(
            payload.constData() + static_cast<qsizetype>(pos),
            static_cast<qsizetype>(name_len));
        pos += name_len;

        uint8_t pp = 0U;
        uint16_t fcount = 0U;
        if (!ReadU16Le(payload, pos, &anim.durationFrames)
            || !ReadU8(payload, pos, &pp)
            || !ReadU16Le(payload, pos, &fcount)
            || fcount > 64U) {
            return false;
        }
        anim.durationFrames = std::max<uint16_t>(1U, anim.durationFrames);
        anim.pingPong = (pp != 0U);
        anim.frames.reserve(fcount);
        for (uint16_t f = 0U; f < fcount; ++f) {
            uint16_t idx = 0U;
            if (!ReadU16Le(payload, pos, &idx)) {
                return false;
            }
            anim.frames.push_back(idx);
        }
        parsed.animations.push_back(std::move(anim));
    }

    *out_bank = std::move(parsed);
    return true;
}

} // namespace vchar64
