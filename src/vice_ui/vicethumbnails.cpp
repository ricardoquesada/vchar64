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

#include "vice_ui/vicethumbnails.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <QColor>
#include <QIcon>
#include <QImage>
#include <QPainter>
#include <QPixmap>
#include <QRect>
#include <QRgb>
#include <QSize>
#include <Qt>

#include "palette.h"
#include "state.h"
#include "vice/vicememoryanalyzer.h"
#include "vice/viceripper.h"

namespace vchar64::vice::ui {

namespace {

    constexpr int kSwatchChipPx = 12;
    constexpr int kSwatchGapPx = 2;

    // Resolves a 4-color mini-palette (BG, MC1, MC2, FG) from `preview_state` when
    // available, falling back to the live VIC summary.
    [[nodiscard]] std::array<QRgb, 4> ResolveMiniPalette(
        const State* preview_state,
        const ActiveVicSummary& active_vic,
        bool is_multicolor) noexcept
    {
        const QRgb bg = (preview_state != nullptr)
            ? Palette::getColor(preview_state->getGlobalColorForPen(State::PEN_BACKGROUND)).rgba()
            : Palette::getColor(static_cast<int>(active_vic.vicBgColors[0] & 0x0FU)).rgba();
        const QRgb mc1 = (preview_state != nullptr)
            ? Palette::getColor(preview_state->getGlobalColorForPen(State::PEN_MULTICOLOR1)).rgba()
            : Palette::getColor(static_cast<int>(active_vic.vicBgColors[1] & 0x0FU)).rgba();
        const QRgb mc2 = (preview_state != nullptr)
            ? Palette::getColor(preview_state->getGlobalColorForPen(State::PEN_MULTICOLOR2)).rgba()
            : Palette::getColor(static_cast<int>(active_vic.vicBgColors[2] & 0x0FU)).rgba();
        const int raw_fg = (preview_state != nullptr)
            ? preview_state->getGlobalColorForPen(State::PEN_FOREGROUND)
            : 1;
        const QRgb fg = Palette::getColor(is_multicolor ? (raw_fg & 0x07) : (raw_fg & 0x0F)).rgba();
        return { bg, mc1, mc2, fg };
    }

} // namespace

QIcon RenderCharsetThumb(
    const uint8_t* ram_64k,
    uint16_t charset_address,
    bool multicolor_hint,
    const State* preview_state,
    const ActiveVicSummary& active_vic)
{
    if (ram_64k == nullptr) {
        return QIcon();
    }
    const std::array<QRgb, 4> palette = ResolveMiniPalette(preview_state, active_vic, multicolor_hint);

    std::array<int, 16> glyphs { };
    std::array<bool, 256> used { };
    int count = 0;
    for (int char_index = 0; char_index < 256 && count < 16; ++char_index) {
        bool all_zero = true;
        bool all_ff = true;
        for (int row = 0; row < 8; ++row) {
            const uint8_t row_byte = ram_64k[(static_cast<size_t>(charset_address) + static_cast<size_t>(char_index) * 8U + static_cast<size_t>(row)) & 0xFFFFU];
            if (row_byte != 0x00U) {
                all_zero = false;
            }
            if (row_byte != 0xFFU) {
                all_ff = false;
            }
        }
        if (!all_zero && !all_ff) {
            glyphs[static_cast<size_t>(count++)] = char_index;
            used[static_cast<size_t>(char_index)] = true;
        }
    }
    for (int char_index = 0; char_index < 256 && count < 16; ++char_index) {
        if (!used[static_cast<size_t>(char_index)]) {
            glyphs[static_cast<size_t>(count++)] = char_index;
        }
    }

    QImage image(32, 32, QImage::Format_ARGB32);
    image.fill(palette[0]);
    for (int slot = 0; slot < 16; ++slot) {
        const int glyph_index = glyphs[static_cast<size_t>(slot)];
        const int tile_x = (slot % 4) * 8;
        const int tile_y = (slot / 4) * 8;
        for (int row = 0; row < 8; ++row) {
            const uint8_t row_byte = ram_64k[(static_cast<size_t>(charset_address) + static_cast<size_t>(glyph_index) * 8U + static_cast<size_t>(row)) & 0xFFFFU];
            QRgb* const dest_line = static_cast<QRgb*>(static_cast<void*>(image.scanLine(tile_y + row))) + tile_x;
            if (multicolor_hint) {
                for (unsigned int pair_index = 0U; pair_index < 4U; ++pair_index) {
                    const QRgb pixel_color = palette[(static_cast<unsigned int>(row_byte) >> (6U - pair_index * 2U)) & 0x03U];
                    dest_line[pair_index * 2U] = pixel_color;
                    dest_line[pair_index * 2U + 1U] = pixel_color;
                }
            } else {
                for (unsigned int bit = 0U; bit < 8U; ++bit) {
                    dest_line[bit] = (((static_cast<unsigned int>(row_byte) >> (7U - bit)) & 0x01U) != 0U) ? palette[3] : palette[0];
                }
            }
        }
    }

    QPixmap pixmap = QPixmap::fromImage(image.scaled(kCharsetThumbPx, kCharsetThumbPx, Qt::IgnoreAspectRatio, Qt::FastTransformation));
    QPainter painter(&pixmap);
    painter.setPen(QColor(115, 125, 140, 180));
    painter.drawRect(0, 0, pixmap.width() - 1, pixmap.height() - 1);
    painter.end();
    return QIcon(pixmap);
}

QIcon RenderSwatchStripIcon(const std::vector<uint8_t>& colors)
{
    if (colors.empty()) {
        return QIcon();
    }
    const int swatch_count = static_cast<int>(colors.size());
    const int strip_width = swatch_count * kSwatchChipPx + (swatch_count - 1) * kSwatchGapPx + 2;
    const int strip_height = kSwatchChipPx + 2;
    QPixmap pixmap(strip_width, strip_height);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    for (int i = 0; i < swatch_count; ++i) {
        const int x = 1 + i * (kSwatchChipPx + kSwatchGapPx);
        painter.fillRect(QRect(x, 1, kSwatchChipPx, kSwatchChipPx), Palette::getColor(static_cast<int>(colors[static_cast<size_t>(i)] & 0x0FU)));
        painter.setPen(QColor(22, 24, 28, 220));
        painter.drawRect(QRect(x, 1, kSwatchChipPx - 1, kSwatchChipPx - 1));
    }
    painter.end();
    return QIcon(pixmap);
}

QIcon RenderTilesetThumb(
    const uint8_t* ram_64k,
    const TilesetDiscovery& discovery,
    const State* preview_state,
    const ActiveVicSummary& active_vic,
    uint8_t character_mode)
{
    if (ram_64k == nullptr) {
        return QIcon();
    }
    const int tile_width = std::clamp(discovery.tileSize.width(), 1, 16);
    const int tile_height = std::clamp(discovery.tileSize.height(), 1, 16);
    const int tile_area = tile_width * tile_height;
    const int count = std::max(1, discovery.tileCount);
    const bool is_multicolor = (character_mode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
    const bool is_ecm = (character_mode == static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR));
    const int formulaic_char_budget = FormulaicCharBudget(character_mode);
    const std::array<QRgb, 4> palette = ResolveMiniPalette(preview_state, active_vic, is_multicolor);
    const QRgb bg3 = (preview_state != nullptr)
        ? Palette::getColor(preview_state->getGlobalColorForPen(State::PEN_BACKGROUND3)).rgba()
        : Palette::getColor(static_cast<int>(active_vic.vicBgColors[3] & 0x0FU)).rgba();
    const std::array<QRgb, 4> ecm_bg { palette[0], palette[1], palette[2], bg3 };

    const int tiles_to_draw = std::min(count, 2);
    QImage strip(kTilesetThumbW, kTilesetThumbH, QImage::Format_ARGB32);
    strip.fill(palette[0]);

    const int slot_width = kTilesetThumbW / 2;
    QPainter strip_painter(&strip);

    for (int tile_index = 0; tile_index < tiles_to_draw; ++tile_index) {
        QImage tile_image(tile_width * 8, tile_height * 8, QImage::Format_ARGB32);
        tile_image.fill(palette[0]);
        for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
            for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                uint8_t char_index = 0U;
                if (discovery.sourceKind == TilesetSourceKind::kFormulaicCharset) {
                    const State::TileProperties tile_properties {
                        QSize(tile_width, tile_height),
                        discovery.tileInterleaved,
                        discovery.formulaicLayoutMode,
                        0
                    };
                    const int resolved = State::formulaTileCharIndex(
                        tile_properties,
                        tile_index,
                        sub_x,
                        sub_y,
                        formulaic_char_budget);
                    char_index = (resolved >= 0) ? static_cast<uint8_t>(resolved & 0xFF) : uint8_t { 0U };
                } else if (discovery.sourceKind == TilesetSourceKind::kLiveScreenBlocks) {
                    if (static_cast<size_t>((tile_index + 1) * tile_area) <= discovery.extractedTileTable.size()) {
                        char_index = static_cast<uint8_t>(
                            discovery.extractedTileTable[static_cast<size_t>(tile_index * tile_area + sub_y * tile_width + sub_x)] & 0xFFU);
                    }
                } else {
                    const uint32_t char_offset = ResolveViceTileTableOffset(
                        tile_index,
                        sub_x,
                        sub_y,
                        tile_width,
                        tile_height,
                        count,
                        discovery.layout);
                    char_index = ram_64k[(static_cast<size_t>(discovery.address) + static_cast<size_t>(char_offset)) & 0xFFFFU];
                }

                const uint8_t glyph_index = is_ecm ? static_cast<uint8_t>(char_index & 0x3FU) : char_index;
                const QRgb cell_bg = is_ecm
                    ? ecm_bg[static_cast<size_t>((static_cast<unsigned int>(char_index) >> 6U) & 0x03U)]
                    : palette[0];
                for (int row = 0; row < 8; ++row) {
                    const uint8_t row_byte = ram_64k[(static_cast<size_t>(discovery.charsetAddress) + static_cast<size_t>(glyph_index) * 8U + static_cast<size_t>(row)) & 0xFFFFU];
                    QRgb* const dest_line = static_cast<QRgb*>(static_cast<void*>(tile_image.scanLine(sub_y * 8 + row))) + sub_x * 8;
                    if (is_multicolor) {
                        for (unsigned int pair_index = 0U; pair_index < 4U; ++pair_index) {
                            const QRgb pixel_color = palette[(static_cast<unsigned int>(row_byte) >> (6U - pair_index * 2U)) & 0x03U];
                            dest_line[pair_index * 2U] = pixel_color;
                            dest_line[pair_index * 2U + 1U] = pixel_color;
                        }
                    } else {
                        for (unsigned int bit = 0U; bit < 8U; ++bit) {
                            dest_line[bit] = (((static_cast<unsigned int>(row_byte) >> (7U - bit)) & 0x01U) != 0U) ? palette[3] : cell_bg;
                        }
                    }
                }
            }
        }
        const QImage scaled = tile_image.scaled(slot_width - 2, kTilesetThumbH - 2, Qt::KeepAspectRatio, Qt::FastTransformation);
        const int draw_x = tile_index * slot_width + (slot_width - scaled.width()) / 2;
        const int draw_y = (kTilesetThumbH - scaled.height()) / 2;
        strip_painter.drawImage(draw_x, draw_y, scaled);
    }
    strip_painter.setPen(QColor(115, 125, 140, 180));
    strip_painter.drawRect(0, 0, kTilesetThumbW - 1, kTilesetThumbH - 1);
    strip_painter.end();
    return QIcon(QPixmap::fromImage(strip));
}

QIcon RenderBitmapThumb(
    const uint8_t* ram_64k,
    const uint8_t* color_ram_1024,
    const BitmapDiscovery& discovery,
    const ActiveVicSummary& active_vic)
{
    if (ram_64k == nullptr) {
        return QIcon();
    }
    QImage image(kBitmapThumbW, kBitmapThumbH, QImage::Format_ARGB32);
    const QRgb bg = Palette::getColor(static_cast<int>(active_vic.vicBgColors[0] & 0x0FU)).rgba();
    image.fill(bg);

    for (int cell_y = 0; cell_y < 25; ++cell_y) {
        for (int cell_x = 0; cell_x < 40; ++cell_x) {
            const int cell = cell_y * 40 + cell_x;
            const uint8_t screen_byte = ram_64k[(static_cast<size_t>(discovery.screenRamAddress) + static_cast<size_t>(cell)) & 0xFFFFU];
            const QRgb high_color = Palette::getColor((screen_byte >> 4U) & 0x0FU).rgba();
            const QRgb low_color = Palette::getColor(screen_byte & 0x0FU).rgba();
            const QRgb color_ram_color = (color_ram_1024 != nullptr)
                ? Palette::getColor(color_ram_1024[cell] & 0x0FU).rgba()
                : low_color;

            for (int sub_y = 0; sub_y < 2; ++sub_y) {
                const uint8_t row_byte = ram_64k[(static_cast<size_t>(discovery.address) + static_cast<size_t>(cell) * 8U + static_cast<size_t>(sub_y * 4 + 2)) & 0xFFFFU];
                QRgb* const dest_line = static_cast<QRgb*>(static_cast<void*>(image.scanLine(cell_y * 2 + sub_y))) + cell_x * 2;
                for (int sub_x = 0; sub_x < 2; ++sub_x) {
                    if (discovery.suggestedMulticolor) {
                        const unsigned int pair = (static_cast<unsigned int>(row_byte) >> (6U - static_cast<unsigned int>(sub_x) * 4U)) & 0x03U;
                        dest_line[sub_x] = (pair == 0U) ? bg : ((pair == 1U) ? high_color : ((pair == 2U) ? low_color : color_ram_color));
                    } else {
                        const bool set = ((static_cast<unsigned int>(row_byte) >> (6U - static_cast<unsigned int>(sub_x) * 4U)) & 0x01U) != 0U;
                        dest_line[sub_x] = set ? high_color : low_color;
                    }
                }
            }
        }
    }

    QPixmap pixmap = QPixmap::fromImage(image);
    QPainter painter(&pixmap);
    painter.setPen(QColor(115, 125, 140, 180));
    painter.drawRect(0, 0, pixmap.width() - 1, pixmap.height() - 1);
    painter.end();
    return QIcon(pixmap);
}

} // namespace vchar64::vice::ui
