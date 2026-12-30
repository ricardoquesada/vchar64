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

#include "materialpalettedialog.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

#include <QAction>
#include <QCache>
#include <QCheckBox>
#include <QColor>
#include <QColorDialog>
#include <QDialog>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFont>
#include <QFontDatabase>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHash>
#include <QIcon>
#include <QImage>
#include <QLabel>
#include <QLatin1Char>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPalette>
#include <QPen>
#include <QPixmap>
#include <QPoint>
#include <QPointer>
#include <QPushButton>
#include <QRect>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSize>
#include <QSplitter>
#include <QString>
#include <QVBoxLayout>
#include <QWidget>
#include <Qt>

#include "core/documentimagerenderer.h"
#include "state.h"
#include "ui/dialoghelpers.h"

namespace {

constexpr int kMaterialSwatchWidthPx = 28;
constexpr int kMaterialSwatchHeightPx = 13;
constexpr int kCharCellPx = 22;
constexpr int kCharGapPx = 2;
constexpr int kCharCols = 16;
constexpr int kGridPaddingPx = 6;

using ::vchar64::ui::ApplyMutedLabelPalette;
using ::vchar64::ui::ResolveOwningTileIndex;

// Renders a material swatch icon, returning an empty icon for transparent colors.
[[nodiscard]] QIcon BuildMaterialSwatchIcon(const QColor& color)
{
    return vchar64::ui::BuildColorSwatchIcon(
        color,
        kMaterialSwatchWidthPx,
        kMaterialSwatchHeightPx,
        /*transparentReturnsEmpty=*/true);
}

// Renders a small square swatch pixmap for the active brush header banner.
[[nodiscard]] QPixmap BuildBrushSwatchPixmap(const QColor& color, int size_px)
{
    QPixmap pixmap(size_px, size_px);
    pixmap.fill(QColor(34, 36, 42));
    QPainter painter(&pixmap);
    if (color.alpha() > 0) {
        painter.fillRect(1, 1, size_px - 2, size_px - 2, QColor(color.red(), color.green(), color.blue(), 255));
    } else {
        painter.setPen(QColor(140, 146, 158));
        painter.drawLine(2, size_px - 3, size_px - 3, 2);
    }
    painter.setPen(QColor(180, 186, 198, 160));
    painter.drawRect(0, 0, size_px - 1, size_px - 1);
    return pixmap;
}

// Builds a Top-Down RPG / Fortress material preset palette.
[[nodiscard]] vchar64::MaterialPalette MakeTopDownRpgPreset()
{
    vchar64::MaterialPalette palette = vchar64::MaterialPalette::makeDefault();
    palette.entries[1].name = QStringLiteral("Solid");
    palette.entries[2].name = QStringLiteral("Pit");
    palette.entries[3].name = QStringLiteral("Hazard");
    palette.entries[4].name = QStringLiteral("Water");
    palette.entries[5].name = QStringLiteral("Stairs");
    palette.entries[6].name = QStringLiteral("Bridge");
    palette.entries[6].color = QColor(155, 89, 245, 255);
    palette.entries[7].name = QStringLiteral("Gate");
    palette.entries[7].color = QColor(245, 224, 66, 255);
    palette.entries[8].name = QStringLiteral("Tall Grass");
    palette.entries[9].name = QStringLiteral("Ice");
    return palette;
}

// Builds a Shoot-'em-Up material preset palette.
[[nodiscard]] vchar64::MaterialPalette MakeShmupPreset()
{
    vchar64::MaterialPalette palette = vchar64::MaterialPalette::makeDefault();
    palette.entries[1].name = QStringLiteral("Ground");
    palette.entries[2].name = QStringLiteral("Destructible");
    palette.entries[3].name = QStringLiteral("Hazard");
    palette.entries[4].name = QStringLiteral("Water");
    palette.entries[5].name = QStringLiteral("Wall");
    return palette;
}

} // namespace

// Interactive 16-column Charset grid with live Material Vision overlays and
// click/drag bulk painting (Left-drag paints active material, Right-drag clears
// back to 0).
class MaterialPaletteDialog::CharsetPainterWidget final : public QWidget {
public:
    explicit CharsetPainterWidget(
        const State* state,
        const vchar64::MaterialPalette* palette,
        const std::vector<uint8_t>* char_materials,
        QWidget* parent = nullptr)
        : QWidget(parent)
        , _state(state)
        , _palette(palette)
        , _charMaterials(char_materials)
        , _scratchGlyph(8, 8, QImage::Format_ARGB32)
    {
        _glyphCache.setMaxCost(kMaxCachedGlyphs);
        setMouseTracking(true);
        setCursor(Qt::CrossCursor);
        rebuildGlyphCache();
    }

    // Clears non-owning pointers and callbacks prior to parent member teardown.
    void detach()
    {
        _palette = nullptr;
        _charMaterials = nullptr;
        _onPaint = nullptr;
        _onHover = nullptr;
    }

    void setBrushContext(int active_material_id, bool isolate_selected)
    {
        _activeMaterialId = active_material_id;
        _isolateSelected = isolate_selected;
        update();
    }

    void setCallbacks(
        std::function<void(int, uint8_t)> on_paint,
        std::function<void(int)> on_hover)
    {
        _onPaint = std::move(on_paint);
        _onHover = std::move(on_hover);
    }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        const QRect exposed = event->rect();
        QPainter painter(this);
        painter.fillRect(exposed, QColor(22, 23, 27));

        QFont id_font = painter.font();
        id_font.setPixelSize(10);
        id_font.setBold(true);
        painter.setFont(id_font);

        const int step = kCharCellPx + kCharGapPx;
        const int total_rows = (_charCount + kCharCols - 1) / kCharCols;
        const int first_row = (exposed.top() > kGridPaddingPx)
            ? std::clamp((exposed.top() - kGridPaddingPx) / step, 0, total_rows)
            : 0;
        const int exposed_bottom = exposed.top() + exposed.height();
        const int end_row = (exposed_bottom > kGridPaddingPx)
            ? std::clamp((exposed_bottom - kGridPaddingPx + step - 1) / step, 0, total_rows)
            : 0;
        const int first_char = first_row * kCharCols;
        const int last_char = std::min(_charCount, end_row * kCharCols);
        const int exposed_count = std::max(0, last_char - first_char);
        if (exposed_count * 2 > _glyphCache.maxCost()) {
            _glyphCache.setMaxCost(exposed_count * 2);
        }

        for (int char_index = first_char; char_index < last_char; ++char_index) {
            const QRect cell = cellRect(char_index);
            if (!cell.intersects(exposed)) {
                continue;
            }
            const QImage glyph_image = glyphImageForChar(char_index);
            if (!glyph_image.isNull()) {
                painter.drawImage(cell.topLeft(), glyph_image);
            }

            const uint8_t material_id = (_charMaterials != nullptr && static_cast<size_t>(char_index) < _charMaterials->size())
                ? static_cast<uint8_t>((*_charMaterials)[static_cast<size_t>(char_index)] & 0x0FU)
                : 0U;

            if (_palette != nullptr) {
                const QColor material_color = _palette->colorForId(static_cast<int>(material_id));
                const bool matches_active = (static_cast<int>(material_id) == _activeMaterialId);
                if (material_color.alpha() > 0) {
                    QColor overlay = material_color;
                    overlay.setAlpha(_isolateSelected ? (matches_active ? 150 : 28) : 112);
                    painter.fillRect(cell, overlay);
                } else if (_isolateSelected && _activeMaterialId != 0) {
                    painter.fillRect(cell, QColor(0, 0, 0, 95));
                }

                if (material_id != 0U && (!_isolateSelected || matches_active)) {
                    const QString digit = QString::number(static_cast<int>(material_id), 16).toUpper();
                    painter.setPen(QColor(0, 0, 0, 200));
                    painter.drawText(cell.translated(1, 1), Qt::AlignCenter, digit);
                    painter.setPen(QColor(255, 255, 255, 245));
                    painter.drawText(cell, Qt::AlignCenter, digit);
                } else if (_isolateSelected && matches_active && material_id == 0U) {
                    painter.setPen(QPen(QColor(180, 220, 255, 190), 1.0));
                    painter.drawRect(cell.adjusted(0, 0, -1, -1));
                }
            }

            if (char_index == _hoverIndex) {
                painter.setPen(QPen(QColor(255, 232, 102, 255), 2.0));
                painter.drawRect(cell.adjusted(1, 1, -1, -1));
            } else {
                painter.setPen(QColor(48, 52, 62));
                painter.drawRect(cell.adjusted(0, 0, -1, -1));
            }
        }
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        const int hit = charIndexAt(event->pos());
        if (hit < 0) {
            QWidget::mousePressEvent(event);
            return;
        }
        if (event->button() == Qt::LeftButton) {
            _painting = true;
            _paintValue = static_cast<uint8_t>(_activeMaterialId & 0x0F);
            _lastPaintedChar = hit;
            if (_onPaint) {
                _onPaint(hit, _paintValue);
            }
            event->accept();
            return;
        }
        if (event->button() == Qt::RightButton) {
            _painting = true;
            _paintValue = 0U;
            _lastPaintedChar = hit;
            if (_onPaint) {
                _onPaint(hit, 0U);
            }
            event->accept();
            return;
        }
        QWidget::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        const int hit = charIndexAt(event->pos());
        if (hit != _hoverIndex) {
            const int previous_hover = _hoverIndex;
            _hoverIndex = hit;
            if (_onHover) {
                _onHover(hit);
            }
            if (previous_hover >= 0) {
                update(cellRect(previous_hover));
            }
            if (_hoverIndex >= 0) {
                update(cellRect(_hoverIndex));
            }
        }
        if (_painting && hit >= 0 && hit != _lastPaintedChar) {
            _lastPaintedChar = hit;
            if (_onPaint) {
                _onPaint(hit, _paintValue);
            }
            event->accept();
            return;
        }
        QWidget::mouseMoveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (_painting && (event->button() == Qt::LeftButton || event->button() == Qt::RightButton)) {
            _painting = false;
            _lastPaintedChar = -1;
            event->accept();
            return;
        }
        QWidget::mouseReleaseEvent(event);
    }

    void leaveEvent(QEvent* event) override
    {
        if (_hoverIndex >= 0) {
            const int previous_hover = _hoverIndex;
            _hoverIndex = -1;
            if (_onHover) {
                _onHover(-1);
            }
            update(cellRect(previous_hover));
        }
        QWidget::leaveEvent(event);
    }

private:
    static constexpr int kMaxCachedGlyphs = 512;

    void rebuildGlyphCache()
    {
        _glyphCache.clear();
        _charCount = (_state != nullptr) ? std::max(0, _state->activeCharCount()) : 0;
        const int rows = std::max(1, (_charCount + kCharCols - 1) / kCharCols);
        const int width = kGridPaddingPx * 2 + kCharCols * (kCharCellPx + kCharGapPx) - kCharGapPx;
        const int height = kGridPaddingPx * 2 + rows * (kCharCellPx + kCharGapPx) - kCharGapPx;
        setMinimumSize(width, height);
        resize(width, height);
    }

    [[nodiscard]] QImage glyphImageForChar(int char_index)
    {
        if (const QImage* const cached = _glyphCache.object(char_index)) {
            return *cached;
        }
        QImage rendered;
        if (!_state.isNull() && !_scratchGlyph.isNull()) {
            const int owning_tile = ResolveOwningTileIndex(_state, char_index);
            DocumentImageRenderer::drawCharToImage(*_state, _scratchGlyph, 0, 0, char_index, owning_tile, false);
            rendered = _scratchGlyph.scaled(kCharCellPx, kCharCellPx, Qt::IgnoreAspectRatio, Qt::FastTransformation);
        }
        _glyphCache.insert(char_index, new QImage(rendered));
        return rendered;
    }

    [[nodiscard]] QRect cellRect(int char_index) const noexcept
    {
        const int col = char_index % kCharCols;
        const int row = char_index / kCharCols;
        return QRect(
            kGridPaddingPx + col * (kCharCellPx + kCharGapPx),
            kGridPaddingPx + row * (kCharCellPx + kCharGapPx),
            kCharCellPx,
            kCharCellPx);
    }

    [[nodiscard]] int charIndexAt(const QPoint& pos) const noexcept
    {
        const int x = pos.x() - kGridPaddingPx;
        const int y = pos.y() - kGridPaddingPx;
        if (x < 0 || y < 0) {
            return -1;
        }
        const int step = kCharCellPx + kCharGapPx;
        const int col = x / step;
        const int row = y / step;
        if (col >= kCharCols || (x % step) >= kCharCellPx || (y % step) >= kCharCellPx) {
            return -1;
        }
        const int char_index = row * kCharCols + col;
        return (char_index >= 0 && char_index < _charCount) ? char_index : -1;
    }

    QPointer<const State> _state;
    const vchar64::MaterialPalette* _palette = nullptr;
    const std::vector<uint8_t>* _charMaterials = nullptr;
    int _charCount = 0;
    QCache<int, QImage> _glyphCache;
    QImage _scratchGlyph;
    int _activeMaterialId = 1;
    bool _isolateSelected = false;
    bool _painting = false;
    uint8_t _paintValue = 1U;
    int _lastPaintedChar = -1;
    int _hoverIndex = -1;
    std::function<void(int, uint8_t)> _onPaint;
    std::function<void(int)> _onHover;
};

MaterialPaletteDialog::MaterialPaletteDialog(
    const vchar64::MaterialPalette& initial_palette,
    QWidget* parent)
    : QDialog(parent)
    , _workingPalette(initial_palette)
{
    buildUi();
}

MaterialPaletteDialog::MaterialPaletteDialog(
    const State* state,
    QWidget* parent)
    : QDialog(parent)
    , _state(state)
    , _workingPalette(state != nullptr ? state->materialPalette() : vchar64::MaterialPalette::makeDefault())
{
    if (state != nullptr) {
        const int char_count = std::max(0, state->activeCharCount());
        _workingCharMaterials.resize(static_cast<size_t>(char_count), 0U);
        for (int char_index = 0; char_index < char_count; ++char_index) {
            _workingCharMaterials[static_cast<size_t>(char_index)] = state->getCharMaterial(char_index);
        }
        _initialCharMaterials = _workingCharMaterials;
    }
    buildUi();
}

MaterialPaletteDialog::~MaterialPaletteDialog()
{
    for (QLineEdit* const edit : findChildren<QLineEdit*>()) {
        edit->disconnect(this);
    }
    if (_charsetPainter != nullptr) {
        _charsetPainter->detach();
    }
}

vchar64::MaterialPalette MaterialPaletteDialog::resultPalette() const
{
    vchar64::MaterialPalette result = _workingPalette;
    for (int material_id = 0; material_id < vchar64::MaterialPalette::kMaterialCount; ++material_id) {
        result.entries[static_cast<size_t>(material_id)].name = vchar64::MaterialPalette::sanitizeName(
            _nameEdits[static_cast<size_t>(material_id)]->text());
    }
    return result;
}

bool MaterialPaletteDialog::hasEditedCharMaterials() const noexcept
{
    if (_state == nullptr) {
        return false;
    }
    const size_t max_len = std::max(_workingCharMaterials.size(), _initialCharMaterials.size());
    for (size_t char_index = 0U; char_index < max_len; ++char_index) {
        const uint8_t working = (char_index < _workingCharMaterials.size())
            ? static_cast<uint8_t>(_workingCharMaterials[char_index] & 0x0FU)
            : 0U;
        const uint8_t initial = (char_index < _initialCharMaterials.size())
            ? static_cast<uint8_t>(_initialCharMaterials[char_index] & 0x0FU)
            : 0U;
        if (working != initial) {
            return true;
        }
    }
    return false;
}

void MaterialPaletteDialog::buildUi()
{
    const bool has_charset = (_state != nullptr && _state->activeCharCount() > 0);
    setWindowTitle(has_charset ? tr("Material Editor (0–15)") : tr("Material Definitions (0–15)"));
    if (has_charset) {
        resize(960, 620);
        setMinimumSize(860, 560);
    } else {
        resize(560, 590);
        setMinimumSize(500, 540);
    }

    const QFont mono_font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    auto* const main_layout = new QVBoxLayout(this);
    main_layout->setSpacing(8);

    auto* const hint = new QLabel(
        has_charset
            ? tr("Define 4-bit character collision materials (0–15), then select any material on the left and click or drag across the charset on the right to paint it.")
            : tr("Assign names and Material Vision colors for character collision IDs 0–15. Named materials are exported as constants in 6502 ASM and ISO C17."),
        this);
    hint->setWordWrap(true);
    ApplyMutedLabelPalette(hint);
    main_layout->addWidget(hint);

    // Left panel: all 16 material definitions (0..15) visible at once without scrolling.
    auto* const defs_group = new QGroupBox(tr("Material Definitions (0–15)"), this);
    auto* const defs_vbox = new QVBoxLayout(defs_group);
    defs_vbox->setContentsMargins(8, 8, 8, 8);

    auto* const grid = new QGridLayout();
    grid->setHorizontalSpacing(6);
    grid->setVerticalSpacing(2);

    grid->addWidget(new QLabel(tr("<b>ID</b>"), defs_group), 0, 0);
    grid->addWidget(new QLabel(tr("<b>Color</b>"), defs_group), 0, 1);
    grid->addWidget(new QLabel(tr("<b>Name</b>"), defs_group), 0, 2);
    grid->addWidget(new QLabel(tr("<b>Export Constant</b>"), defs_group), 0, 3);
    if (has_charset) {
        auto* const chars_header = new QLabel(tr("<b>Chars</b>"), defs_group);
        chars_header->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        grid->addWidget(chars_header, 0, 4);
    }
    grid->setColumnStretch(2, 1);

    for (int material_id = 0; material_id < vchar64::MaterialPalette::kMaterialCount; ++material_id) {
        const int row = material_id + 1;

        if (has_charset) {
            auto* const select_button = new QPushButton(
                QStringLiteral("%1 ($%2)").arg(material_id).arg(material_id, 1, 16).toUpper(),
                defs_group);
            select_button->setCheckable(true);
            select_button->setAutoDefault(false);
            select_button->setFixedWidth(56);
            select_button->setFixedHeight(22);
            select_button->setFont(mono_font);
            select_button->setToolTip(tr("Select Material %1 as the active charset paint brush").arg(material_id));
            select_button->setStyleSheet(QStringLiteral(
                "QPushButton { padding: 1px 4px; text-align: left; } "
                "QPushButton:checked { background-color: #2f74c0; color: #ffffff; border: 1px solid #5aa3f0; font-weight: bold; }"));
            _selectButtons[static_cast<size_t>(material_id)] = select_button;
            grid->addWidget(select_button, row, 0);
            connect(select_button, &QPushButton::clicked, this, [this, material_id]() {
                setActiveMaterial(material_id);
            });
        } else {
            auto* const id_label = new QLabel(
                QStringLiteral("%1 ($%2)").arg(material_id).arg(material_id, 1, 16).toUpper(),
                defs_group);
            id_label->setFont(mono_font);
            grid->addWidget(id_label, row, 0);
        }

        auto* const color_button = new QPushButton(defs_group);
        color_button->setAutoDefault(false);
        color_button->setAttribute(Qt::WA_MacSmallSize);
        color_button->setIconSize(QSize(kMaterialSwatchWidthPx, kMaterialSwatchHeightPx));
        color_button->setFixedSize(46, 22);
        color_button->setToolTip(tr("Pick Material Vision overlay color (set Alpha = 0 for transparent Off)"));
        _colorButtons[static_cast<size_t>(material_id)] = color_button;
        grid->addWidget(color_button, row, 1);

        auto* const name_edit = new QLineEdit(defs_group);
        name_edit->setMaxLength(vchar64::MaterialPalette::kMaxNameLength);
        name_edit->setFixedHeight(22);
        name_edit->setPlaceholderText((material_id == 0) ? tr("(None / Air)") : tr("Unnamed"));
        _nameEdits[static_cast<size_t>(material_id)] = name_edit;
        grid->addWidget(name_edit, row, 2);

        auto* const macro_label = new QLabel(defs_group);
        macro_label->setFont(mono_font);
        macro_label->setMinimumWidth(118);
        _macroLabels[static_cast<size_t>(material_id)] = macro_label;
        grid->addWidget(macro_label, row, 3);

        if (has_charset) {
            auto* const count_label = new QLabel(defs_group);
            count_label->setFont(mono_font);
            count_label->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            count_label->setMinimumWidth(34);
            _countLabels[static_cast<size_t>(material_id)] = count_label;
            grid->addWidget(count_label, row, 4);
        }

        connect(color_button, &QPushButton::clicked, this, [this, material_id]() {
            if (_state != nullptr) {
                setActiveMaterial(material_id);
            }
            const QColor current_color = _workingPalette.entries[static_cast<size_t>(material_id)].color;
            const QColor picked_color = QColorDialog::getColor(
                current_color.alpha() == 0 ? QColor(128, 128, 128, 255) : current_color,
                this,
                tr("Material %1 Color").arg(material_id),
                QColorDialog::ShowAlphaChannel);
            if (picked_color.isValid()) {
                _workingPalette.entries[static_cast<size_t>(material_id)].color = picked_color;
                syncRow(material_id);
                syncBrushBanner();
                if (_charsetPainter != nullptr) {
                    _charsetPainter->update();
                }
            }
        });

        connect(name_edit, &QLineEdit::textChanged, this, [this, material_id](const QString& text) {
            _workingPalette.entries[static_cast<size_t>(material_id)].name = vchar64::MaterialPalette::sanitizeName(text);
            syncUsageCountsAndDuplicates();
            syncBrushBanner();
            syncHoverStatus(_hoveredCharIndex);
        });
    }
    defs_vbox->addLayout(grid);
    defs_vbox->addStretch(1);

    if (has_charset) {
        auto* const splitter = new QSplitter(Qt::Horizontal, this);
        splitter->setChildrenCollapsible(false);
        splitter->addWidget(defs_group);

        // Right panel: interactive 16-column Charset Material Painter.
        auto* const painter_group = new QGroupBox(
            tr("Charset Material Painter (%1 chars)").arg(_state->activeCharCount()),
            this);
        auto* const painter_vbox = new QVBoxLayout(painter_group);
        painter_vbox->setSpacing(6);

        // Active brush status & isolation toolbar.
        auto* const brush_row = new QHBoxLayout();
        brush_row->setSpacing(8);
        _brushSwatchLabel = new QLabel(painter_group);
        _brushSwatchLabel->setFixedSize(18, 18);
        _brushInfoLabel = new QLabel(painter_group);
        _brushInfoLabel->setTextFormat(Qt::PlainText);
        QFont bold_font = _brushInfoLabel->font();
        bold_font.setBold(true);
        _brushInfoLabel->setFont(bold_font);
        _clearBrushCharsBtn = new QPushButton(tr("Clear Chars"), painter_group);
        _clearBrushCharsBtn->setAutoDefault(false);
        _clearBrushCharsBtn->setToolTip(tr("Reset every character assigned to the active material back to 0 (Air)"));
        connect(_clearBrushCharsBtn, &QPushButton::clicked, this, [this]() {
            clearActiveMaterialFromCharset();
        });
        brush_row->addWidget(_brushSwatchLabel);
        brush_row->addWidget(_brushInfoLabel, 1);
        brush_row->addWidget(_clearBrushCharsBtn);
        painter_vbox->addLayout(brush_row);

        _isolateCheck = new QCheckBox(tr("Isolate selected material (dim all other IDs)"), painter_group);
        connect(_isolateCheck, &QCheckBox::toggled, this, [this](bool checked) {
            if (_charsetPainter != nullptr) {
                _charsetPainter->setBrushContext(_activeMaterialId, checked);
            }
        });
        painter_vbox->addWidget(_isolateCheck);

        auto* const painter_scroll = new QScrollArea(painter_group);
        painter_scroll->setWidgetResizable(false);
        painter_scroll->setFrameShape(QFrame::StyledPanel);
        painter_scroll->setAlignment(Qt::AlignCenter);
        _charsetPainter = new CharsetPainterWidget(
            _state,
            &_workingPalette,
            &_workingCharMaterials,
            painter_scroll);
        _charsetPainter->setObjectName(QStringLiteral("materialCharsetPainter"));
        _charsetPainter->setCallbacks(
            [this](int char_index, uint8_t material_id) { paintCharMaterial(char_index, material_id); },
            [this](int char_index) { syncHoverStatus(char_index); });
        painter_scroll->setWidget(_charsetPainter);
        painter_vbox->addWidget(painter_scroll, 1);

        _hoverStatusLabel = new QLabel(
            tr("Left-click/drag: Paint active material • Right-click/drag: Clear to 0 (Air)"),
            painter_group);
        _hoverStatusLabel->setTextFormat(Qt::PlainText);
        ApplyMutedLabelPalette(_hoverStatusLabel);
        painter_vbox->addWidget(_hoverStatusLabel);

        splitter->addWidget(painter_group);
        splitter->setStretchFactor(0, 5);
        splitter->setStretchFactor(1, 5);
        splitter->setSizes({ 465, 465 });
        main_layout->addWidget(splitter, 1);
    } else {
        main_layout->addWidget(defs_group, 1);
    }

    // Bottom action row: Presets menu, Reset Defaults, OK / Cancel.
    auto* const bottom_row = new QHBoxLayout();
    auto* const presets_button = new QPushButton(tr("Presets"), this);
    presets_button->setAutoDefault(false);
    auto* const presets_menu = new QMenu(presets_button);
    connect(presets_menu->addAction(tr("Platformer (Default)")), &QAction::triggered, this, [this]() {
        applyPresetPalette(vchar64::MaterialPalette::makeDefault());
    });
    connect(presets_menu->addAction(tr("Top-Down RPG / Fortress")), &QAction::triggered, this, [this]() {
        applyPresetPalette(MakeTopDownRpgPreset());
    });
    connect(presets_menu->addAction(tr("Shoot-'em-Up")), &QAction::triggered, this, [this]() {
        applyPresetPalette(MakeShmupPreset());
    });
    presets_button->setMenu(presets_menu);
    bottom_row->addWidget(presets_button);

    auto* const reset_button = new QPushButton(tr("Reset Defaults"), this);
    reset_button->setAutoDefault(false);
    connect(reset_button, &QPushButton::clicked, this, [this]() {
        applyPresetPalette(vchar64::MaterialPalette::makeDefault());
    });
    bottom_row->addWidget(reset_button);
    bottom_row->addStretch(1);

    auto* const button_box = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
        this);
    connect(button_box, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(button_box, &QDialogButtonBox::rejected, this, &QDialog::reject);
    bottom_row->addWidget(button_box);
    main_layout->addLayout(bottom_row);

    syncAllRows();
    if (has_charset) {
        setActiveMaterial(1);
    }
}

void MaterialPaletteDialog::setActiveMaterial(int material_id)
{
    _activeMaterialId = std::clamp(material_id, 0, vchar64::MaterialPalette::kMaterialCount - 1);
    for (int id = 0; id < vchar64::MaterialPalette::kMaterialCount; ++id) {
        if (_selectButtons[static_cast<size_t>(id)] != nullptr) {
            const QSignalBlocker blocker(_selectButtons[static_cast<size_t>(id)]);
            _selectButtons[static_cast<size_t>(id)]->setChecked(id == _activeMaterialId);
        }
    }
    syncBrushBanner();
    if (_charsetPainter != nullptr) {
        _charsetPainter->setBrushContext(
            _activeMaterialId,
            _isolateCheck != nullptr && _isolateCheck->isChecked());
    }
}

void MaterialPaletteDialog::applyPresetPalette(const vchar64::MaterialPalette& preset)
{
    _workingPalette = preset;
    syncAllRows();
    syncBrushBanner();
    syncHoverStatus(_hoveredCharIndex);
    if (_charsetPainter != nullptr) {
        _charsetPainter->update();
    }
}

void MaterialPaletteDialog::paintCharMaterial(int char_index, uint8_t material_id)
{
    if (char_index < 0 || static_cast<size_t>(char_index) >= _workingCharMaterials.size()) {
        return;
    }
    const uint8_t masked = static_cast<uint8_t>(material_id & 0x0FU);
    if (_workingCharMaterials[static_cast<size_t>(char_index)] == masked) {
        return;
    }
    _workingCharMaterials[static_cast<size_t>(char_index)] = masked;
    syncUsageCountsAndDuplicates();
    syncBrushBanner();
    syncHoverStatus(_hoveredCharIndex);
    if (_charsetPainter != nullptr) {
        _charsetPainter->update();
    }
}

void MaterialPaletteDialog::clearActiveMaterialFromCharset()
{
    if (_activeMaterialId <= 0 || _workingCharMaterials.empty()) {
        return;
    }
    bool changed = false;
    for (uint8_t& value : _workingCharMaterials) {
        if (static_cast<int>(value & 0x0FU) == _activeMaterialId) {
            value = 0U;
            changed = true;
        }
    }
    if (!changed) {
        return;
    }
    syncUsageCountsAndDuplicates();
    syncBrushBanner();
    syncHoverStatus(_hoveredCharIndex);
    if (_charsetPainter != nullptr) {
        _charsetPainter->update();
    }
}

void MaterialPaletteDialog::syncRow(int material_id)
{
    const vchar64::MaterialDefinition& entry = _workingPalette.entries[static_cast<size_t>(material_id)];
    QPushButton* const color_button = _colorButtons[static_cast<size_t>(material_id)];
    color_button->setIcon(BuildMaterialSwatchIcon(entry.color));
    color_button->setText((entry.color.alpha() == 0) ? tr("Off") : QString());

    QLineEdit* const name_edit = _nameEdits[static_cast<size_t>(material_id)];
    if (name_edit->text() != entry.name) {
        const QSignalBlocker blocker(name_edit);
        name_edit->setText(entry.name);
    }
}

void MaterialPaletteDialog::syncAllRows()
{
    for (int material_id = 0; material_id < vchar64::MaterialPalette::kMaterialCount; ++material_id) {
        syncRow(material_id);
    }
    syncUsageCountsAndDuplicates();
}

void MaterialPaletteDialog::syncUsageCountsAndDuplicates()
{
    std::array<int, vchar64::MaterialPalette::kMaterialCount> counts { };
    for (const uint8_t material_id : _workingCharMaterials) {
        ++counts[static_cast<size_t>(material_id & 0x0FU)];
    }

    QHash<QString, int> macro_counts;
    for (int id = 0; id < vchar64::MaterialPalette::kMaterialCount; ++id) {
        const QString macro = _workingPalette.macroIdentifier(id);
        if (!macro.isEmpty()) {
            macro_counts[macro] = macro_counts.value(macro, 0) + 1;
        }
    }

    for (int id = 0; id < vchar64::MaterialPalette::kMaterialCount; ++id) {
        const QString macro = _workingPalette.macroIdentifier(id);
        QLabel* const macro_label = _macroLabels[static_cast<size_t>(id)];
        const bool duplicate = !macro.isEmpty() && macro_counts.value(macro, 0) > 1;
        if (duplicate) {
            macro_label->setText(QStringLiteral("%1 !").arg(macro));
            macro_label->setStyleSheet(QStringLiteral("color: #f2994a; font-weight: bold;"));
            macro_label->setToolTip(tr("Duplicate export constant: %1 is used by multiple material IDs").arg(macro));
        } else {
            macro_label->setText(macro.isEmpty() ? QStringLiteral("—") : macro);
            macro_label->setStyleSheet(QString());
            macro_label->setToolTip(QString());
            if (macro.isEmpty()) {
                ApplyMutedLabelPalette(macro_label);
            } else {
                macro_label->setPalette(palette());
            }
        }

        if (_countLabels[static_cast<size_t>(id)] != nullptr) {
            const int count = counts[static_cast<size_t>(id)];
            _countLabels[static_cast<size_t>(id)]->setText(QString::number(count));
            if (count == 0) {
                ApplyMutedLabelPalette(_countLabels[static_cast<size_t>(id)]);
            } else {
                _countLabels[static_cast<size_t>(id)]->setPalette(palette());
            }
        }
    }
}

void MaterialPaletteDialog::syncBrushBanner()
{
    if (_brushInfoLabel == nullptr || _brushSwatchLabel == nullptr) {
        return;
    }
    const QColor color = _workingPalette.colorForId(_activeMaterialId);
    _brushSwatchLabel->setPixmap(BuildBrushSwatchPixmap(color, 18));

    const QString name = _workingPalette.nameForId(_activeMaterialId);
    const QString display_name = name.isEmpty()
        ? (_activeMaterialId == 0 ? tr("(None / Air)") : tr("Unnamed"))
        : name;
    int assigned_count = 0;
    for (const uint8_t value : _workingCharMaterials) {
        if (static_cast<int>(value & 0x0FU) == _activeMaterialId) {
            ++assigned_count;
        }
    }
    const QString macro = _workingPalette.macroIdentifier(_activeMaterialId);
    const QString macro_suffix = macro.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(macro);
    _brushInfoLabel->setText(
        tr("Brush: %1: %2%3 · %4 chars")
            .arg(_activeMaterialId)
            .arg(display_name, macro_suffix)
            .arg(assigned_count));
    if (_clearBrushCharsBtn != nullptr) {
        _clearBrushCharsBtn->setEnabled(_activeMaterialId > 0 && assigned_count > 0);
    }
}

void MaterialPaletteDialog::syncHoverStatus(int char_index)
{
    _hoveredCharIndex = char_index;
    if (_hoverStatusLabel == nullptr) {
        return;
    }
    if (char_index < 0 || static_cast<size_t>(char_index) >= _workingCharMaterials.size()) {
        _hoverStatusLabel->setText(
            tr("Left-click/drag: Paint active material • Right-click/drag: Clear to 0 (Air)"));
        return;
    }
    const uint8_t assigned = _workingCharMaterials[static_cast<size_t>(char_index)];
    const QString material_name = _workingPalette.nameForId(static_cast<int>(assigned));
    const QString material_description = material_name.isEmpty()
        ? (assigned == 0U ? tr("0: (None / Air)") : tr("%1: Unnamed").arg(static_cast<int>(assigned)))
        : QStringLiteral("%1: %2").arg(static_cast<int>(assigned)).arg(material_name);
    const int owning_tile = ResolveOwningTileIndex(_state, char_index);
    QString tile_info;
    if (owning_tile >= 0 && !_state.isNull()) {
        const QString tile_name = _state->getTileName(owning_tile);
        tile_info = tile_name.isEmpty()
            ? tr(" · Tile #%1").arg(owning_tile)
            : tr(" · Tile #%1 (%2)").arg(owning_tile).arg(tile_name);
    }
    const QString hex_code = QStringLiteral("%1")
                                 .arg(char_index, 2, 16, QLatin1Char('0'))
                                 .toUpper();
    _hoverStatusLabel->setText(
        tr("Char #%1 ($%2)%3 · %4")
            .arg(char_index)
            .arg(hex_code, tile_info, material_description));
}
