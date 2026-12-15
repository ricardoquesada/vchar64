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

// Interactive C64 hardware sprite editor supporting 24x21 Hi-Res and 12x21
// Multicolor sprites, Hi-Res overlay compositing, sprite animations, direct
// VICE snapshot (.vsf) sprite import, and RAW/PRG/ASM/C export.

#include "spriteeditordialog.h"

#include <algorithm>
#include <cstddef>
#include <utility>

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>

#include "core/animation.h"
#include "importvicedialog.h"
#include "palette.h"
#include "preferences.h"
#include "state.h"
#include "stateexport.h"
#include "vice/vicemerge.h"

namespace {

constexpr int kCanvasCellPx = 14;

void PopulateC64ColorCombo(QComboBox* combo)
{
    for (int i = 0; i < 16; ++i) {
        QPixmap swatch(14, 14);
        swatch.fill(Palette::getColor(i));
        combo->addItem(QIcon(swatch), QStringLiteral("$%1 (%2)").arg(i, 1, 16).toUpper().arg(i), i);
    }
}

[[nodiscard]] QString FormatFrameList(const std::vector<uint16_t>& frames)
{
    QStringList parts;
    parts.reserve(static_cast<qsizetype>(frames.size()));
    for (const uint16_t idx : frames) {
        parts.append(QString::number(idx));
    }
    return parts.join(QStringLiteral(", "));
}

[[nodiscard]] std::vector<uint16_t> ParseFrameList(const QString& text, size_t max_sprite_count)
{
    std::vector<uint16_t> out;
    const QStringList parts = text.split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (const QString& raw : parts) {
        bool ok = false;
        const int val = raw.trimmed().toInt(&ok);
        if (ok && val >= 0 && static_cast<size_t>(val) < max_sprite_count) {
            out.push_back(static_cast<uint16_t>(val));
        }
    }
    return out;
}

} // namespace

SpriteCanvasWidget::SpriteCanvasWidget(QWidget* parent)
    : QWidget(parent)
{
    setFixedSize(
        vchar64::HardwareSprite::kWidthPx * kCanvasCellPx + 1,
        vchar64::HardwareSprite::kHeightPx * kCanvasCellPx + 1);
    setMouseTracking(true);
}

void SpriteCanvasWidget::setSpriteBank(vchar64::SpriteBank* bank, int sprite_index)
{
    _bank = bank;
    _spriteIndex = sprite_index;
    update();
}

void SpriteCanvasWidget::setActivePen(uint8_t pen)
{
    _activePen = pen;
}

void SpriteCanvasWidget::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event)
    QPainter painter(this);

    // Checkerboard background for transparent pen 0
    for (int y = 0; y < vchar64::HardwareSprite::kHeightPx; ++y) {
        for (int x = 0; x < vchar64::HardwareSprite::kWidthPx; ++x) {
            const bool dark = ((x + y) & 1) != 0;
            painter.fillRect(
                x * kCanvasCellPx,
                y * kCanvasCellPx,
                kCanvasCellPx,
                kCanvasCellPx,
                dark ? QColor(36, 36, 40) : QColor(48, 48, 54));
        }
    }

    if (_bank != nullptr && _spriteIndex >= 0 && static_cast<size_t>(_spriteIndex) < _bank->sprites.size()) {
        const QImage rendered = vchar64::RenderSpriteImage(*_bank, _spriteIndex, true);
        painter.drawImage(
            QRect(0, 0, vchar64::HardwareSprite::kWidthPx * kCanvasCellPx, vchar64::HardwareSprite::kHeightPx * kCanvasCellPx),
            rendered);

        const bool is_mc = _bank->sprites[static_cast<size_t>(_spriteIndex)].multicolor;
        painter.setPen(QColor(90, 90, 100, 140));
        const int x_step = is_mc ? 2 : 1;
        for (int x = 0; x <= vchar64::HardwareSprite::kWidthPx; x += x_step) {
            painter.drawLine(x * kCanvasCellPx, 0, x * kCanvasCellPx, vchar64::HardwareSprite::kHeightPx * kCanvasCellPx);
        }
        for (int y = 0; y <= vchar64::HardwareSprite::kHeightPx; ++y) {
            painter.drawLine(0, y * kCanvasCellPx, vchar64::HardwareSprite::kWidthPx * kCanvasCellPx, y * kCanvasCellPx);
        }
    }

    painter.setPen(QColor(150, 150, 165));
    painter.drawRect(0, 0, width() - 1, height() - 1);
}

void SpriteCanvasWidget::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton) {
        _painting = true;
        _erasing = false;
        paintAtPosition(event->position().toPoint(), false);
    } else if (event->button() == Qt::RightButton) {
        _painting = true;
        _erasing = true;
        paintAtPosition(event->position().toPoint(), true);
    }
}

void SpriteCanvasWidget::mouseMoveEvent(QMouseEvent* event)
{
    if (_painting) {
        paintAtPosition(event->position().toPoint(), _erasing);
    }
}

void SpriteCanvasWidget::mouseReleaseEvent(QMouseEvent* event)
{
    Q_UNUSED(event)
    _painting = false;
    _erasing = false;
}

void SpriteCanvasWidget::paintAtPosition(const QPoint& pos, bool erase)
{
    if (_bank == nullptr || _spriteIndex < 0 || static_cast<size_t>(_spriteIndex) >= _bank->sprites.size()) {
        return;
    }
    const int px = pos.x() / kCanvasCellPx;
    const int py = pos.y() / kCanvasCellPx;
    if (px < 0 || px >= vchar64::HardwareSprite::kWidthPx || py < 0 || py >= vchar64::HardwareSprite::kHeightPx) {
        return;
    }
    vchar64::HardwareSprite& sprite = _bank->sprites[static_cast<size_t>(_spriteIndex)];
    const uint8_t target_pen = erase ? 0U : (sprite.multicolor ? _activePen : (_activePen == 0U ? 0U : 1U));
    if (sprite.pixelPen(px, py) != target_pen) {
        sprite.setPixelPen(px, py, target_pen);
        update();
        emit spriteModified();
    }
}

SpriteEditorDialog::SpriteEditorDialog(const State* state, QWidget* parent)
    : QDialog(parent)
    , _state(state)
    , _bank(state != nullptr ? state->spriteBank() : vchar64::SpriteBank { })
{
    setWindowTitle(tr("C64 Hardware Sprite Editor (24x21 / 64-Byte Aligned)"));
    resize(980, 620);

    if (_bank.sprites.empty()) {
        vchar64::HardwareSprite first;
        first.name = tr("Sprite 0");
        first.color = 1U;
        _bank.sprites.push_back(first);
        _hasUntouchedPlaceholder = true;
    }

    QVBoxLayout* const root = new QVBoxLayout(this);
    QHBoxLayout* const main_row = new QHBoxLayout();

    // Left column: Sprite bank list + shared $D025 / $D026 registers
    QVBoxLayout* const left_col = new QVBoxLayout();
    left_col->addWidget(new QLabel(tr("Sprites (64 bytes each):"), this));
    _spriteList = new QListWidget(this);
    _spriteList->setObjectName(QStringLiteral("spriteList"));
    _spriteList->setIconSize(QSize(36, 32));
    left_col->addWidget(_spriteList, 1);

    QHBoxLayout* const list_btns = new QHBoxLayout();
    QPushButton* const add_btn = new QPushButton(tr("Add"), this);
    QPushButton* const dup_btn = new QPushButton(tr("Dup"), this);
    QPushButton* const del_btn = new QPushButton(tr("Delete"), this);
    list_btns->addWidget(add_btn);
    list_btns->addWidget(dup_btn);
    list_btns->addWidget(del_btn);
    left_col->addLayout(list_btns);

    QPushButton* const import_vice_btn = new QPushButton(tr("Import VICE (.vsf)..."), this);
    import_vice_btn->setObjectName(QStringLiteral("importViceButton"));
    import_vice_btn->setToolTip(
        tr("Import 64-byte hardware sprites directly from a VICE C64/C128 snapshot (.vsf)"));
    left_col->addWidget(import_vice_btn);

    QGroupBox* const shared_box = new QGroupBox(tr("Shared Sprite Registers"), this);
    QFormLayout* const shared_form = new QFormLayout(shared_box);
    _mc0Combo = new QComboBox(shared_box);
    _mc0Combo->setObjectName(QStringLiteral("mc0Combo"));
    _mc1Combo = new QComboBox(shared_box);
    _mc1Combo->setObjectName(QStringLiteral("mc1Combo"));
    PopulateC64ColorCombo(_mc0Combo);
    PopulateC64ColorCombo(_mc1Combo);
    _mc0Combo->setCurrentIndex(static_cast<int>(_bank.multicolor0 & 0x0FU));
    _mc1Combo->setCurrentIndex(static_cast<int>(_bank.multicolor1 & 0x0FU));
    shared_form->addRow(tr("$D025 (MC0 / Pen 1):"), _mc0Combo);
    shared_form->addRow(tr("$D026 (MC1 / Pen 3):"), _mc1Combo);
    left_col->addWidget(shared_box);
    main_row->addLayout(left_col, 1);

    // Center column: Interactive 24x21 canvas + pens + pixel transforms
    QVBoxLayout* const center_col = new QVBoxLayout();
    _canvas = new SpriteCanvasWidget(this);
    _canvas->setObjectName(QStringLiteral("spriteCanvas"));
    center_col->addWidget(_canvas, 0, Qt::AlignCenter);

    QHBoxLayout* const pen_row = new QHBoxLayout();
    for (int p = 0; p < 4; ++p) {
        _penButtons[p] = new QPushButton(this);
        _penButtons[p]->setCheckable(true);
        pen_row->addWidget(_penButtons[p]);
        connect(_penButtons[p], &QPushButton::clicked, this, [this, p]() {
            _activePen = static_cast<uint8_t>(p);
            _canvas->setActivePen(_activePen);
            updatePenButtons();
        });
    }
    center_col->addLayout(pen_row);

    QHBoxLayout* const xform_row = new QHBoxLayout();
    QPushButton* const flip_h_btn = new QPushButton(tr("Flip H"), this);
    QPushButton* const flip_v_btn = new QPushButton(tr("Flip V"), this);
    QPushButton* const shift_l_btn = new QPushButton(QStringLiteral("\u2190"), this);
    QPushButton* const shift_r_btn = new QPushButton(QStringLiteral("\u2192"), this);
    QPushButton* const shift_u_btn = new QPushButton(QStringLiteral("\u2191"), this);
    QPushButton* const shift_d_btn = new QPushButton(QStringLiteral("\u2193"), this);
    QPushButton* const clear_btn = new QPushButton(tr("Clear"), this);
    xform_row->addWidget(flip_h_btn);
    xform_row->addWidget(flip_v_btn);
    xform_row->addWidget(shift_l_btn);
    xform_row->addWidget(shift_r_btn);
    xform_row->addWidget(shift_u_btn);
    xform_row->addWidget(shift_d_btn);
    xform_row->addWidget(clear_btn);
    center_col->addLayout(xform_row);
    center_col->addStretch(1);
    main_row->addLayout(center_col, 2);

    // Right column: Sprite properties + Sprite animations + Export buttons
    QVBoxLayout* const right_col = new QVBoxLayout();

    QGroupBox* const prop_box = new QGroupBox(tr("Sprite Properties"), this);
    QFormLayout* const prop_form = new QFormLayout(prop_box);
    _nameEdit = new QLineEdit(prop_box);
    _nameEdit->setObjectName(QStringLiteral("spriteNameEdit"));
    _mcCheck = new QCheckBox(tr("Multicolor (12x21, 2bpp)"), prop_box);
    _colorCombo = new QComboBox(prop_box);
    PopulateC64ColorCombo(_colorCombo);
    _overlayCombo = new QComboBox(prop_box);
    prop_form->addRow(tr("Name:"), _nameEdit);
    prop_form->addRow(QString(), _mcCheck);
    prop_form->addRow(tr("$D027+n Color:"), _colorCombo);
    prop_form->addRow(tr("Overlay Sprite:"), _overlayCombo);
    right_col->addWidget(prop_box);

    QGroupBox* const anim_box = new QGroupBox(tr("Sprite Animations"), this);
    QVBoxLayout* const anim_layout = new QVBoxLayout(anim_box);
    QHBoxLayout* const anim_top = new QHBoxLayout();
    _animList = new QListWidget(anim_box);
    _animList->setObjectName(QStringLiteral("animList"));
    _animList->setMaximumHeight(90);
    anim_top->addWidget(_animList, 1);
    _animPreviewLabel = new QLabel(anim_box);
    _animPreviewLabel->setFixedSize(72, 63);
    _animPreviewLabel->setAlignment(Qt::AlignCenter);
    _animPreviewLabel->setFrameShape(QFrame::Box);
    anim_top->addWidget(_animPreviewLabel);
    anim_layout->addLayout(anim_top);

    QHBoxLayout* const anim_btns = new QHBoxLayout();
    QPushButton* const add_anim_btn = new QPushButton(tr("Add Anim"), anim_box);
    QPushButton* const del_anim_btn = new QPushButton(tr("Remove"), anim_box);
    _animPlayBtn = new QPushButton(tr("Play"), anim_box);
    _animPlayBtn->setObjectName(QStringLiteral("animPlayButton"));
    _animPlayBtn->setCheckable(true);
    anim_btns->addWidget(add_anim_btn);
    anim_btns->addWidget(del_anim_btn);
    anim_btns->addWidget(_animPlayBtn);
    anim_layout->addLayout(anim_btns);

    QFormLayout* const anim_form = new QFormLayout();
    _animNameEdit = new QLineEdit(anim_box);
    _animFramesEdit = new QLineEdit(anim_box);
    _animFramesEdit->setPlaceholderText(QStringLiteral("0, 1, 2"));
    _animDurationSpin = new QSpinBox(anim_box);
    _animDurationSpin->setRange(1, 300);
    _animDurationSpin->setValue(6);
    _animPingPongCheck = new QCheckBox(tr("Ping-Pong"), anim_box);
    anim_form->addRow(tr("Name:"), _animNameEdit);
    anim_form->addRow(tr("Frames:"), _animFramesEdit);
    anim_form->addRow(tr("Delay (frames):"), _animDurationSpin);
    anim_form->addRow(QString(), _animPingPongCheck);
    anim_layout->addLayout(anim_form);
    right_col->addWidget(anim_box, 1);

    QGroupBox* const export_box = new QGroupBox(tr("Export 64-Byte Aligned Sprites"), this);
    QHBoxLayout* const exp_btns = new QHBoxLayout(export_box);
    QPushButton* const exp_raw_btn = new QPushButton(tr("RAW..."), export_box);
    QPushButton* const exp_prg_btn = new QPushButton(tr("PRG..."), export_box);
    QPushButton* const exp_asm_btn = new QPushButton(tr("ASM..."), export_box);
    QPushButton* const exp_c_btn = new QPushButton(tr("C..."), export_box);
    exp_btns->addWidget(exp_raw_btn);
    exp_btns->addWidget(exp_prg_btn);
    exp_btns->addWidget(exp_asm_btn);
    exp_btns->addWidget(exp_c_btn);
    right_col->addWidget(export_box);

    main_row->addLayout(right_col, 1);
    root->addLayout(main_row, 1);

    QDialogButtonBox* const buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
        this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(buttons);

    connect(_spriteList, &QListWidget::currentRowChanged, this, &SpriteEditorDialog::onSpriteSelected);
    connect(add_btn, &QPushButton::clicked, this, &SpriteEditorDialog::onAddSprite);
    connect(dup_btn, &QPushButton::clicked, this, &SpriteEditorDialog::onDuplicateSprite);
    connect(del_btn, &QPushButton::clicked, this, &SpriteEditorDialog::onRemoveSprite);
    connect(import_vice_btn, &QPushButton::clicked, this, &SpriteEditorDialog::onImportFromVice);
    connect(_mc0Combo, qOverload<int>(&QComboBox::currentIndexChanged), this, &SpriteEditorDialog::onSharedColorChanged);
    connect(_mc1Combo, qOverload<int>(&QComboBox::currentIndexChanged), this, &SpriteEditorDialog::onSharedColorChanged);
    connect(_nameEdit, &QLineEdit::textEdited, this, &SpriteEditorDialog::onSpriteFieldEdited);
    connect(_mcCheck, &QCheckBox::toggled, this, &SpriteEditorDialog::onSpriteFieldEdited);
    connect(_colorCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, &SpriteEditorDialog::onSpriteFieldEdited);
    connect(_overlayCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, &SpriteEditorDialog::onSpriteFieldEdited);
    connect(_canvas, &SpriteCanvasWidget::spriteModified, this, &SpriteEditorDialog::onSpriteCanvasModified);

    connect(flip_h_btn, &QPushButton::clicked, this, &SpriteEditorDialog::onFlipH);
    connect(flip_v_btn, &QPushButton::clicked, this, &SpriteEditorDialog::onFlipV);
    connect(shift_l_btn, &QPushButton::clicked, this, &SpriteEditorDialog::onShiftLeft);
    connect(shift_r_btn, &QPushButton::clicked, this, &SpriteEditorDialog::onShiftRight);
    connect(shift_u_btn, &QPushButton::clicked, this, &SpriteEditorDialog::onShiftUp);
    connect(shift_d_btn, &QPushButton::clicked, this, &SpriteEditorDialog::onShiftDown);
    connect(clear_btn, &QPushButton::clicked, this, &SpriteEditorDialog::onClearSprite);

    connect(_animList, &QListWidget::currentRowChanged, this, &SpriteEditorDialog::onAnimSelected);
    connect(add_anim_btn, &QPushButton::clicked, this, &SpriteEditorDialog::onAddAnim);
    connect(del_anim_btn, &QPushButton::clicked, this, &SpriteEditorDialog::onRemoveAnim);
    connect(_animNameEdit, &QLineEdit::textEdited, this, &SpriteEditorDialog::onAnimFieldEdited);
    connect(_animFramesEdit, &QLineEdit::textEdited, this, &SpriteEditorDialog::onAnimFieldEdited);
    connect(_animFramesEdit, &QLineEdit::editingFinished, this, &SpriteEditorDialog::onAnimFieldEdited);
    connect(_animDurationSpin, qOverload<int>(&QSpinBox::valueChanged), this, &SpriteEditorDialog::onAnimFieldEdited);
    connect(_animPingPongCheck, &QCheckBox::toggled, this, &SpriteEditorDialog::onAnimFieldEdited);
    connect(_animPlayBtn, &QPushButton::toggled, this, &SpriteEditorDialog::onAnimPlayToggled);
    connect(&_animTimer, &QTimer::timeout, this, &SpriteEditorDialog::onAnimTimerTick);

    connect(exp_raw_btn, &QPushButton::clicked, this, &SpriteEditorDialog::onExportRaw);
    connect(exp_prg_btn, &QPushButton::clicked, this, &SpriteEditorDialog::onExportPrg);
    connect(exp_asm_btn, &QPushButton::clicked, this, &SpriteEditorDialog::onExportAsm);
    connect(exp_c_btn, &QPushButton::clicked, this, &SpriteEditorDialog::onExportC);

    refreshSpriteList();
    refreshAnimList();
}

void SpriteEditorDialog::onSpriteSelected(int row)
{
    Q_UNUSED(row)
    syncSpriteEditors();
}

void SpriteEditorDialog::onAddSprite()
{
    if (_bank.sprites.size() >= vchar64::SpriteBank::kMaxSprites) {
        return;
    }
    _hasUntouchedPlaceholder = false;
    vchar64::HardwareSprite sp;
    sp.name = tr("Sprite %1").arg(static_cast<int>(_bank.sprites.size()));
    sp.color = 1U;
    _bank.sprites.push_back(sp);
    refreshSpriteList();
    _spriteList->setCurrentRow(static_cast<int>(_bank.sprites.size()) - 1);
}

void SpriteEditorDialog::onDuplicateSprite()
{
    if (_bank.sprites.size() >= vchar64::SpriteBank::kMaxSprites) {
        return;
    }
    const int row = _spriteList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _bank.sprites.size()) {
        return;
    }
    _hasUntouchedPlaceholder = false;
    vchar64::HardwareSprite copy = _bank.sprites[static_cast<size_t>(row)];
    copy.name = tr("%1 Copy").arg(copy.name.isEmpty() ? tr("Sprite") : copy.name);
    _bank.sprites.push_back(copy);
    refreshSpriteList();
    _spriteList->setCurrentRow(static_cast<int>(_bank.sprites.size()) - 1);
}

void SpriteEditorDialog::onRemoveSprite()
{
    const int row = _spriteList->currentRow();
    if (row < 0 || !_bank.removeSpriteAt(static_cast<size_t>(row))) {
        return;
    }
    _hasUntouchedPlaceholder = false;
    refreshSpriteList();
    refreshAnimList();
}

void SpriteEditorDialog::onImportFromVice()
{
    // Treat an unedited seed placeholder as an empty sprite bank so the VICE
    // dialog computes base offset #0, defaults to adopting $D025/$D026, and
    // replaces the placeholder cleanly without leaving an empty Sprite 0 behind.
    vchar64::SpriteBank empty_bank;
    empty_bank.multicolor0 = _bank.multicolor0;
    empty_bank.multicolor1 = _bank.multicolor1;
    const vchar64::SpriteBank& effective_bank = _hasUntouchedPlaceholder ? empty_bank : _bank;

    ImportVICEDialog dialog(
        this,
        _state,
        QString(),
        ViceImportLaunchMode::kSpritesOnly,
        &effective_bank);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }

    const vchar64::ViceMergePayload payload = dialog.takeMergePayload();
    const vchar64::ViceMergeSelection selection = dialog.mergeSelection();
    if (!selection.importSprites || payload.sprites.sprites.empty()) {
        return;
    }

    size_t base_offset = 0U;
    size_t appended_count = 0U;
    vchar64::SpriteBank merged = vchar64::MergeSpriteBanks(
        effective_bank,
        payload.sprites,
        selection.spriteMode,
        selection.updateSharedSpriteColors,
        &base_offset,
        &appended_count);
    // Skip UI refresh if appending into a full 256-sprite bank produced a no-op.
    if (appended_count == 0U && merged == effective_bank) {
        return;
    }
    _bank = std::move(merged);
    _hasUntouchedPlaceholder = false;

    // Sync shared $D025/$D026 combos silently so onSharedColorChanged() does not
    // re-enter before the sprite list and animation UI finish refreshing.
    {
        const QSignalBlocker mc0_blocker(_mc0Combo);
        const QSignalBlocker mc1_blocker(_mc1Combo);
        _mc0Combo->setCurrentIndex(static_cast<int>(_bank.multicolor0 & 0x0FU));
        _mc1Combo->setCurrentIndex(static_cast<int>(_bank.multicolor1 & 0x0FU));
    }

    // Stop active animation playback if Replace mode cleared stale animations.
    if (_bank.animations.empty()) {
        _animTimer.stop();
        if (_animPlayBtn->isChecked()) {
            _animPlayBtn->setChecked(false);
        } else {
            _animPlayBtn->setText(tr("Play"));
        }
    }

    refreshSpriteList();
    refreshAnimList();

    if (appended_count > 0U && !_bank.sprites.empty()) {
        const int target_row = std::clamp(
            static_cast<int>(base_offset),
            0,
            static_cast<int>(_bank.sprites.size()) - 1);
        _spriteList->setCurrentRow(target_row);
    }
}

void SpriteEditorDialog::onSpriteFieldEdited()
{
    if (_updatingUi) {
        return;
    }
    const int row = _spriteList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _bank.sprites.size()) {
        return;
    }
    _hasUntouchedPlaceholder = false;
    vchar64::HardwareSprite& sp = _bank.sprites[static_cast<size_t>(row)];
    sp.name = _nameEdit->text().trimmed();
    sp.multicolor = _mcCheck->isChecked();
    sp.color = static_cast<uint8_t>(static_cast<unsigned int>(_colorCombo->currentIndex()) & 0x0FU);
    const int overlay = _overlayCombo->currentData().toInt();
    sp.overlaySpriteIndex = (overlay == row) ? int16_t { -1 } : static_cast<int16_t>(overlay);

    updatePenButtons();
    _canvas->update();
    if (QListWidgetItem* const item = _spriteList->item(row)) {
        item->setText(tr("#%1 %2%3")
                .arg(row)
                .arg(sp.name.isEmpty() ? tr("<unnamed>") : sp.name)
                .arg(sp.multicolor ? tr(" [MC]") : tr(" [HR]")));
        item->setIcon(QIcon(QPixmap::fromImage(
            vchar64::RenderSpriteImage(_bank, row, true).scaled(36, 32, Qt::KeepAspectRatio, Qt::FastTransformation))));
    }
    updateAnimPreview();
}

void SpriteEditorDialog::onSharedColorChanged()
{
    _hasUntouchedPlaceholder = false;
    _bank.multicolor0 = static_cast<uint8_t>(static_cast<unsigned int>(_mc0Combo->currentIndex()) & 0x0FU);
    _bank.multicolor1 = static_cast<uint8_t>(static_cast<unsigned int>(_mc1Combo->currentIndex()) & 0x0FU);
    updatePenButtons();
    _canvas->update();
    refreshSpriteList();
    updateAnimPreview();
}

void SpriteEditorDialog::onSpriteCanvasModified()
{
    _hasUntouchedPlaceholder = false;
    const int row = _spriteList->currentRow();
    if (row >= 0 && static_cast<size_t>(row) < _bank.sprites.size()) {
        if (QListWidgetItem* const item = _spriteList->item(row)) {
            item->setIcon(QIcon(QPixmap::fromImage(
                vchar64::RenderSpriteImage(_bank, row, true).scaled(36, 32, Qt::KeepAspectRatio, Qt::FastTransformation))));
        }
    }
    updateAnimPreview();
}

void SpriteEditorDialog::onFlipH()
{
    const int row = _spriteList->currentRow();
    if (row >= 0 && static_cast<size_t>(row) < _bank.sprites.size()) {
        _bank.sprites[static_cast<size_t>(row)].flipHorizontally();
        _canvas->update();
        onSpriteCanvasModified();
    }
}

void SpriteEditorDialog::onFlipV()
{
    const int row = _spriteList->currentRow();
    if (row >= 0 && static_cast<size_t>(row) < _bank.sprites.size()) {
        _bank.sprites[static_cast<size_t>(row)].flipVertically();
        _canvas->update();
        onSpriteCanvasModified();
    }
}

void SpriteEditorDialog::onShiftLeft()
{
    const int row = _spriteList->currentRow();
    if (row >= 0 && static_cast<size_t>(row) < _bank.sprites.size()) {
        _bank.sprites[static_cast<size_t>(row)].shift(-1, 0);
        _canvas->update();
        onSpriteCanvasModified();
    }
}

void SpriteEditorDialog::onShiftRight()
{
    const int row = _spriteList->currentRow();
    if (row >= 0 && static_cast<size_t>(row) < _bank.sprites.size()) {
        _bank.sprites[static_cast<size_t>(row)].shift(1, 0);
        _canvas->update();
        onSpriteCanvasModified();
    }
}

void SpriteEditorDialog::onShiftUp()
{
    const int row = _spriteList->currentRow();
    if (row >= 0 && static_cast<size_t>(row) < _bank.sprites.size()) {
        _bank.sprites[static_cast<size_t>(row)].shift(0, -1);
        _canvas->update();
        onSpriteCanvasModified();
    }
}

void SpriteEditorDialog::onShiftDown()
{
    const int row = _spriteList->currentRow();
    if (row >= 0 && static_cast<size_t>(row) < _bank.sprites.size()) {
        _bank.sprites[static_cast<size_t>(row)].shift(0, 1);
        _canvas->update();
        onSpriteCanvasModified();
    }
}

void SpriteEditorDialog::onClearSprite()
{
    const int row = _spriteList->currentRow();
    if (row >= 0 && static_cast<size_t>(row) < _bank.sprites.size()) {
        _bank.sprites[static_cast<size_t>(row)].clear();
        _canvas->update();
        onSpriteCanvasModified();
    }
}

void SpriteEditorDialog::onAnimSelected(int row)
{
    Q_UNUSED(row)
    syncAnimEditors();
    updateAnimPreview();
}

void SpriteEditorDialog::onAddAnim()
{
    if (_bank.animations.size() >= vchar64::SpriteBank::kMaxAnimations) {
        return;
    }
    _hasUntouchedPlaceholder = false;
    vchar64::SpriteAnimation anim;
    anim.name = tr("SpriteAnim %1").arg(static_cast<int>(_bank.animations.size()) + 1);
    if (!_bank.sprites.empty()) {
        anim.frames.push_back(0U);
    }
    _bank.animations.push_back(std::move(anim));
    refreshAnimList();
    _animList->setCurrentRow(static_cast<int>(_bank.animations.size()) - 1);
}

void SpriteEditorDialog::onRemoveAnim()
{
    const int row = _animList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _bank.animations.size()) {
        return;
    }
    _hasUntouchedPlaceholder = false;
    _bank.animations.erase(_bank.animations.begin() + static_cast<std::ptrdiff_t>(row));
    refreshAnimList();
}

void SpriteEditorDialog::onAnimFieldEdited()
{
    if (_updatingUi) {
        return;
    }
    const int row = _animList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _bank.animations.size()) {
        return;
    }
    _hasUntouchedPlaceholder = false;
    vchar64::SpriteAnimation& anim = _bank.animations[static_cast<size_t>(row)];
    anim.name = _animNameEdit->text().trimmed();
    anim.frames = ParseFrameList(_animFramesEdit->text(), _bank.sprites.size());
    anim.durationFrames = static_cast<uint16_t>(_animDurationSpin->value());
    anim.pingPong = _animPingPongCheck->isChecked();
    if (QListWidgetItem* const item = _animList->item(row)) {
        item->setText(tr("%1 (%2f)").arg(anim.name.isEmpty() ? tr("<unnamed>") : anim.name).arg(static_cast<int>(anim.frames.size())));
    }
    updateAnimPreview();
}

void SpriteEditorDialog::onAnimPlayToggled(bool playing)
{
    if (playing) {
        const vchar64::VideoStandard std_mode = (_state != nullptr)
            ? _state->animationSet().videoStandard
            : vchar64::VideoStandard::kPal50Hz;
        _animTimer.start(vchar64::VideoStandardFrameIntervalMs(std_mode));
        _animPlayBtn->setText(tr("Stop"));
    } else {
        _animTimer.stop();
        _animPlayBtn->setText(tr("Play"));
    }
}

void SpriteEditorDialog::onAnimTimerTick()
{
    ++_animTick;
    updateAnimPreview();
}

void SpriteEditorDialog::onExportRaw()
{
    const QString path = QFileDialog::getSaveFileName(
        this,
        tr("Export Sprites (64-byte aligned RAW)"),
        Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Export),
        tr("RAW binary (*.bin *.raw);;All files (*)"));
    if (path.isEmpty()) {
        return;
    }
    const vchar64::Result<qint64> res = StateExport::saveSpritesRaw(_bank, path);
    if (!res.isOk()) {
        QMessageBox::warning(this, tr("Export Failed"), res.errorMessage());
    }
}

void SpriteEditorDialog::onExportPrg()
{
    const QString path = QFileDialog::getSaveFileName(
        this,
        tr("Export Sprites (C64 PRG @ $2000)"),
        Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Export),
        tr("C64 PRG (*.prg);;All files (*)"));
    if (path.isEmpty()) {
        return;
    }
    const vchar64::Result<qint64> res = StateExport::saveSpritesPRG(_bank, path, 0x2000U);
    if (!res.isOk()) {
        QMessageBox::warning(this, tr("Export Failed"), res.errorMessage());
    }
}

void SpriteEditorDialog::onExportAsm()
{
    const QString path = QFileDialog::getSaveFileName(
        this,
        tr("Export Sprites (6502 ASM)"),
        Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Export),
        tr("Assembly (*.asm *.s);;All files (*)"));
    if (path.isEmpty()) {
        return;
    }
    const vchar64::AsmDialect dialect = (_state != nullptr)
        ? _state->exportProperties().asmDialect
        : vchar64::AsmDialect::k64tass;
    const vchar64::Result<qint64> res = StateExport::saveSpritesAsm(_bank, path, QStringLiteral("sprites"), dialect);
    if (!res.isOk()) {
        QMessageBox::warning(this, tr("Export Failed"), res.errorMessage());
    }
}

void SpriteEditorDialog::onExportC()
{
    const QString path = QFileDialog::getSaveFileName(
        this,
        tr("Export Sprites (ISO C17)"),
        Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Export),
        tr("C source (*.c *.h);;All files (*)"));
    if (path.isEmpty()) {
        return;
    }
    const vchar64::Result<qint64> res = StateExport::saveSpritesC(_bank, path, QStringLiteral("sprites"));
    if (!res.isOk()) {
        QMessageBox::warning(this, tr("Export Failed"), res.errorMessage());
    }
}

void SpriteEditorDialog::refreshSpriteList()
{
    const int prev_row = _spriteList->currentRow();
    _spriteList->clear();
    for (size_t i = 0U; i < _bank.sprites.size(); ++i) {
        const vchar64::HardwareSprite& sp = _bank.sprites[i];
        QListWidgetItem* const item = new QListWidgetItem(
            QIcon(QPixmap::fromImage(
                vchar64::RenderSpriteImage(_bank, static_cast<int>(i), true)
                    .scaled(36, 32, Qt::KeepAspectRatio, Qt::FastTransformation))),
            tr("#%1 %2%3")
                .arg(static_cast<int>(i))
                .arg(sp.name.isEmpty() ? tr("<unnamed>") : sp.name)
                .arg(sp.multicolor ? tr(" [MC]") : tr(" [HR]")),
            _spriteList);
        Q_UNUSED(item)
    }
    if (!_bank.sprites.empty()) {
        const int target = std::clamp(prev_row, 0, static_cast<int>(_bank.sprites.size()) - 1);
        _spriteList->setCurrentRow(target);
    }
    syncSpriteEditors();
}

void SpriteEditorDialog::syncSpriteEditors()
{
    _updatingUi = true;
    const int row = _spriteList->currentRow();
    const bool valid = (row >= 0 && static_cast<size_t>(row) < _bank.sprites.size());
    _nameEdit->setEnabled(valid);
    _mcCheck->setEnabled(valid);
    _colorCombo->setEnabled(valid);
    _overlayCombo->setEnabled(valid);
    _overlayCombo->clear();
    _overlayCombo->addItem(tr("None"), -1);

    if (valid) {
        const vchar64::HardwareSprite& sp = _bank.sprites[static_cast<size_t>(row)];
        int selected_overlay_idx = 0;
        for (size_t i = 0U; i < _bank.sprites.size(); ++i) {
            if (static_cast<int>(i) == row) {
                continue;
            }
            const vchar64::HardwareSprite& cand = _bank.sprites[i];
            const QIcon thumb(QPixmap::fromImage(
                vchar64::RenderSpriteImage(_bank, static_cast<int>(i), false)
                    .scaled(24, 21, Qt::KeepAspectRatio, Qt::FastTransformation)));
            _overlayCombo->addItem(
                thumb,
                tr("#%1 %2").arg(static_cast<int>(i)).arg(cand.name.isEmpty() ? tr("<unnamed>") : cand.name),
                static_cast<int>(i));
            if (static_cast<int>(i) == static_cast<int>(sp.overlaySpriteIndex)) {
                selected_overlay_idx = _overlayCombo->count() - 1;
            }
        }
        _nameEdit->setText(sp.name);
        _mcCheck->setChecked(sp.multicolor);
        _colorCombo->setCurrentIndex(static_cast<int>(sp.color & 0x0FU));
        _overlayCombo->setCurrentIndex(selected_overlay_idx);
        _canvas->setSpriteBank(&_bank, row);
    } else {
        _nameEdit->clear();
        _mcCheck->setChecked(false);
        _colorCombo->setCurrentIndex(1);
        _overlayCombo->setCurrentIndex(0);
        _canvas->setSpriteBank(&_bank, -1);
    }
    _updatingUi = false;
    updatePenButtons();
}

void SpriteEditorDialog::updatePenButtons()
{
    const int row = _spriteList->currentRow();
    const bool valid = (row >= 0 && static_cast<size_t>(row) < _bank.sprites.size());
    const bool is_mc = valid && _bank.sprites[static_cast<size_t>(row)].multicolor;
    const uint8_t spr_col = valid ? (_bank.sprites[static_cast<size_t>(row)].color & 0x0FU) : 1U;

    const auto set_swatch = [](QPushButton* btn, const QString& text, const QColor& col, bool checked, bool visible) {
        QPixmap px(12, 12);
        px.fill(col);
        btn->setIcon(QIcon(px));
        btn->setText(text);
        btn->setChecked(checked);
        btn->setVisible(visible);
    };

    if (is_mc) {
        set_swatch(_penButtons[0], tr("0: Trans"), QColor(42, 42, 48), _activePen == 0U, true);
        set_swatch(_penButtons[1], tr("1: $D025"), Palette::getColor(_bank.multicolor0), _activePen == 1U, true);
        set_swatch(_penButtons[2], tr("2: Sprite"), Palette::getColor(spr_col), _activePen == 2U, true);
        set_swatch(_penButtons[3], tr("3: $D026"), Palette::getColor(_bank.multicolor1), _activePen == 3U, true);
    } else {
        if (_activePen > 1U) {
            _activePen = 1U;
            _canvas->setActivePen(1U);
        }
        set_swatch(_penButtons[0], tr("0: Trans"), QColor(42, 42, 48), _activePen == 0U, true);
        set_swatch(_penButtons[1], tr("1: Sprite"), Palette::getColor(spr_col), _activePen == 1U, true);
        _penButtons[2]->setVisible(false);
        _penButtons[3]->setVisible(false);
    }
}

void SpriteEditorDialog::refreshAnimList()
{
    const int prev_row = _animList->currentRow();
    _animList->clear();
    for (const vchar64::SpriteAnimation& anim : _bank.animations) {
        _animList->addItem(tr("%1 (%2f)")
                .arg(anim.name.isEmpty() ? tr("<unnamed>") : anim.name)
                .arg(static_cast<int>(anim.frames.size())));
    }
    if (!_bank.animations.empty()) {
        const int target = std::clamp(prev_row, 0, static_cast<int>(_bank.animations.size()) - 1);
        _animList->setCurrentRow(target);
    }
    syncAnimEditors();
    updateAnimPreview();
}

void SpriteEditorDialog::syncAnimEditors()
{
    _updatingUi = true;
    const int row = _animList->currentRow();
    const bool valid = (row >= 0 && static_cast<size_t>(row) < _bank.animations.size());
    _animNameEdit->setEnabled(valid);
    _animFramesEdit->setEnabled(valid);
    _animDurationSpin->setEnabled(valid);
    _animPingPongCheck->setEnabled(valid);
    if (valid) {
        const vchar64::SpriteAnimation& anim = _bank.animations[static_cast<size_t>(row)];
        _animNameEdit->setText(anim.name);
        _animFramesEdit->setText(FormatFrameList(anim.frames));
        _animDurationSpin->setValue(static_cast<int>(anim.durationFrames));
        _animPingPongCheck->setChecked(anim.pingPong);
    } else {
        _animNameEdit->clear();
        _animFramesEdit->clear();
    }
    _updatingUi = false;
}

void SpriteEditorDialog::updateAnimPreview()
{
    if (_animPreviewLabel == nullptr) {
        return;
    }
    const int row = _animList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _bank.animations.size()) {
        _animPreviewLabel->clear();
        return;
    }
    const vchar64::SpriteAnimation& anim = _bank.animations[static_cast<size_t>(row)];
    if (anim.frames.empty()) {
        _animPreviewLabel->clear();
        return;
    }
    const uint16_t sp_idx = anim.resolveFrame(_animTick);
    const QImage img = vchar64::RenderSpriteImage(_bank, static_cast<int>(sp_idx), true);
    if (img.isNull()) {
        _animPreviewLabel->clear();
        return;
    }
    _animPreviewLabel->setPixmap(QPixmap::fromImage(
        img.scaled(72, 63, Qt::KeepAspectRatio, Qt::FastTransformation)));
}
