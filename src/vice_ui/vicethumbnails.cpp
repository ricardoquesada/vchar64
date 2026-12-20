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
    for (int ch = 0; ch < 256 && count < 16; ++ch) {
        bool all_zero = true;
        bool all_ff = true;
        for (int row = 0; row < 8; ++row) {
            const uint8_t row_byte = ram_64k[(static_cast<size_t>(charset_address) + static_cast<size_t>(ch) * 8U + static_cast<size_t>(row)) & 0xFFFFU];
            if (row_byte != 0x00U) {
                all_zero = false;
            }
            if (row_byte != 0xFFU) {
                all_ff = false;
            }
        }
        if (!all_zero && !all_ff) {
            glyphs[static_cast<size_t>(count++)] = ch;
            used[static_cast<size_t>(ch)] = true;
        }
    }
    for (int ch = 0; ch < 256 && count < 16; ++ch) {
        if (!used[static_cast<size_t>(ch)]) {
            glyphs[static_cast<size_t>(count++)] = ch;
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
            QRgb* const dst = static_cast<QRgb*>(static_cast<void*>(image.scanLine(tile_y + row))) + tile_x;
            if (multicolor_hint) {
                for (unsigned int pair_index = 0U; pair_index < 4U; ++pair_index) {
                    const QRgb pixel_color = palette[(static_cast<unsigned int>(row_byte) >> (6U - pair_index * 2U)) & 0x03U];
                    dst[pair_index * 2U] = pixel_color;
                    dst[pair_index * 2U + 1U] = pixel_color;
                }
            } else {
                for (unsigned int bit = 0U; bit < 8U; ++bit) {
                    dst[bit] = (((static_cast<unsigned int>(row_byte) >> (7U - bit)) & 0x01U) != 0U) ? palette[3] : palette[0];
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
    const int formulaic_char_budget = FormulaicCharBudget(character_mode);
    const std::array<QRgb, 4> palette = ResolveMiniPalette(preview_state, active_vic, is_multicolor);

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
                uint8_t ch = 0U;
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
                    ch = (resolved >= 0) ? static_cast<uint8_t>(resolved & 0xFF) : uint8_t { 0U };
                } else if (discovery.sourceKind == TilesetSourceKind::kLiveScreenBlocks
                    && static_cast<size_t>((tile_index + 1) * tile_area) <= discovery.extractedTileTable.size()) {
                    ch = static_cast<uint8_t>(discovery.extractedTileTable[static_cast<size_t>(tile_index * tile_area + sub_y * tile_width + sub_x)] & 0xFFU);
                } else {
                    int char_offset = 0;
                    switch (discovery.layout) {
                    case ViceTileLayout::kInterleavedRowMajorFlipY:
                        char_offset = tile_index * tile_area + (tile_height - 1 - sub_y) * tile_width + sub_x;
                        break;
                    case ViceTileLayout::kInterleavedColMajor:
                        char_offset = tile_index * tile_area + sub_x * tile_height + sub_y;
                        break;
                    case ViceTileLayout::kPlanarRowMajor:
                        char_offset = (sub_y * tile_width + sub_x) * count + tile_index;
                        break;
                    case ViceTileLayout::kInterleavedRowMajor:
                    default:
                        char_offset = tile_index * tile_area + sub_y * tile_width + sub_x;
                        break;
                    }
                    ch = ram_64k[(static_cast<size_t>(discovery.address) + static_cast<size_t>(char_offset)) & 0xFFFFU];
                }

                for (int row = 0; row < 8; ++row) {
                    const uint8_t row_byte = ram_64k[(static_cast<size_t>(discovery.charsetAddress) + static_cast<size_t>(ch) * 8U + static_cast<size_t>(row)) & 0xFFFFU];
                    QRgb* const dst = static_cast<QRgb*>(static_cast<void*>(tile_image.scanLine(sub_y * 8 + row))) + sub_x * 8;
                    if (is_multicolor) {
                        for (unsigned int pair_index = 0U; pair_index < 4U; ++pair_index) {
                            const QRgb pixel_color = palette[(static_cast<unsigned int>(row_byte) >> (6U - pair_index * 2U)) & 0x03U];
                            dst[pair_index * 2U] = pixel_color;
                            dst[pair_index * 2U + 1U] = pixel_color;
                        }
                    } else {
                        for (unsigned int bit = 0U; bit < 8U; ++bit) {
                            dst[bit] = (((static_cast<unsigned int>(row_byte) >> (7U - bit)) & 0x01U) != 0U) ? palette[3] : palette[0];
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
    QImage img(kBitmapThumbW, kBitmapThumbH, QImage::Format_ARGB32);
    const QRgb bg = Palette::getColor(static_cast<int>(active_vic.vicBgColors[0] & 0x0FU)).rgba();
    img.fill(bg);

    for (int cy = 0; cy < 25; ++cy) {
        for (int cx = 0; cx < 40; ++cx) {
            const int cell = cy * 40 + cx;
            const uint8_t screen_byte = ram_64k[(static_cast<size_t>(discovery.screenRamAddress) + static_cast<size_t>(cell)) & 0xFFFFU];
            const QRgb hi_col = Palette::getColor((screen_byte >> 4U) & 0x0FU).rgba();
            const QRgb lo_col = Palette::getColor(screen_byte & 0x0FU).rgba();
            const QRgb cr_col = (color_ram_1024 != nullptr)
                ? Palette::getColor(color_ram_1024[cell] & 0x0FU).rgba()
                : lo_col;

            for (int sub_y = 0; sub_y < 2; ++sub_y) {
                const uint8_t row_byte = ram_64k[(static_cast<size_t>(discovery.address) + static_cast<size_t>(cell) * 8U + static_cast<size_t>(sub_y * 4 + 2)) & 0xFFFFU];
                QRgb* const dst = static_cast<QRgb*>(static_cast<void*>(img.scanLine(cy * 2 + sub_y))) + cx * 2;
                for (int sub_x = 0; sub_x < 2; ++sub_x) {
                    if (discovery.suggestedMulticolor) {
                        const unsigned int pair = (static_cast<unsigned int>(row_byte) >> (6U - static_cast<unsigned int>(sub_x) * 4U)) & 0x03U;
                        dst[sub_x] = (pair == 0U) ? bg : ((pair == 1U) ? hi_col : ((pair == 2U) ? lo_col : cr_col));
                    } else {
                        const bool set = ((static_cast<unsigned int>(row_byte) >> (6U - static_cast<unsigned int>(sub_x) * 4U)) & 0x01U) != 0U;
                        dst[sub_x] = set ? hi_col : lo_col;
                    }
                }
            }
        }
    }

    QPixmap pm = QPixmap::fromImage(img);
    QPainter painter(&pm);
    painter.setPen(QColor(115, 125, 140, 180));
    painter.drawRect(0, 0, pm.width() - 1, pm.height() - 1);
    painter.end();
    return QIcon(pm);
}

} // namespace vchar64::vice::ui
