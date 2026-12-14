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

#include "animationeditordialog.h"

#include <algorithm>
#include <array>

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPixmap>
#include <QPushButton>
#include <QSpinBox>
#include <QTabWidget>
#include <QVBoxLayout>

#include "palette.h"
#include "state.h"

namespace {

// Renders a single 8x8 glyph into an ARGB32 QImage using State's current colors.
[[nodiscard]] QImage RenderCharGlyphImage(
    const State& state,
    const uint8_t glyph[8],
    bool multicolor)
{
    QImage image(8, 8, QImage::Format_ARGB32);
    const QColor bg = Palette::getColor(state.getGlobalColorForPen(State::PEN_BACKGROUND));
    const QColor mc1 = Palette::getColor(state.getGlobalColorForPen(State::PEN_MULTICOLOR1));
    const QColor mc2 = Palette::getColor(state.getGlobalColorForPen(State::PEN_MULTICOLOR2));
    const QColor fg = Palette::getColor(state.getGlobalColorForPen(State::PEN_FOREGROUND));

    for (int y = 0; y < 8; ++y) {
        const uint8_t row = glyph[y];
        if (multicolor) {
            for (int pair = 0; pair < 4; ++pair) {
                const uint8_t bits = static_cast<uint8_t>((row >> (6 - pair * 2)) & 0x03U);
                QColor col = bg;
                if (bits == 1U) {
                    col = mc1;
                } else if (bits == 2U) {
                    col = mc2;
                } else if (bits == 3U) {
                    col = fg;
                }
                image.setPixelColor(pair * 2, y, col);
                image.setPixelColor(pair * 2 + 1, y, col);
            }
        } else {
            for (int x = 0; x < 8; ++x) {
                const bool on = ((row >> (7 - x)) & 0x01U) != 0U;
                image.setPixelColor(x, y, on ? fg : bg);
            }
        }
    }
    return image;
}

// Renders a tile by compositing its constituent 8x8 characters from State.
[[nodiscard]] QImage RenderTileImage(const State& state, int tile_index)
{
    const State::TileProperties props = state.tileProperties();
    const int tw = std::max(1, props.size.width());
    const int th = std::max(1, props.size.height());
    QImage image(tw * 8, th * 8, QImage::Format_ARGB32);
    const bool is_mc = state.isMulticolorMode();
    const State::CharsetBuffer& cs = state.charset();
    const int max_chars = state.activeCharCount();

    for (int sy = 0; sy < th; ++sy) {
        for (int sx = 0; sx < tw; ++sx) {
            const int char_idx = state.getTileCharIndex(tile_index, sx, sy);
            std::array<uint8_t, 8> glyph { };
            if (char_idx >= 0 && char_idx < max_chars) {
                const size_t offset = static_cast<size_t>(char_idx) * 8U;
                if (offset + 8U <= cs.size()) {
                    std::copy_n(cs.data() + offset, 8U, glyph.data());
                }
            }
            const QImage char_img = RenderCharGlyphImage(state, glyph.data(), is_mc);
            for (int py = 0; py < 8; ++py) {
                for (int px = 0; px < 8; ++px) {
                    image.setPixelColor(sx * 8 + px, sy * 8 + py, char_img.pixelColor(px, py));
                }
            }
        }
    }
    return image;
}

} // namespace

AnimationEditorDialog::AnimationEditorDialog(const State* state, QWidget* parent)
    : QDialog(parent)
    , _state(state)
    , _animSet(state != nullptr ? state->animationSet() : vchar64::AnimationSet { })
{
    setWindowTitle(tr("Tile & Charset Animation Editor"));
    resize(720, 480);

    const int max_tile = (state != nullptr) ? std::max(0, state->maxTiles() - 1) : 255;
    const int max_char = (state != nullptr) ? std::max(0, state->activeCharCount() - 1) : 255;

    QVBoxLayout* const root = new QVBoxLayout(this);

    // Top bar: Video standard selector + live animation preview box
    QHBoxLayout* const top_bar = new QHBoxLayout();
    top_bar->addWidget(new QLabel(tr("Video Standard:"), this));
    _videoStandardCombo = new QComboBox(this);
    _videoStandardCombo->addItem(tr("PAL 50 Hz (20 ms/frame)"), static_cast<int>(vchar64::VideoStandard::kPal50Hz));
    _videoStandardCombo->addItem(tr("NTSC 60 Hz (16.7 ms/frame)"), static_cast<int>(vchar64::VideoStandard::kNtsc60Hz));
    _videoStandardCombo->setCurrentIndex(
        _animSet.videoStandard == vchar64::VideoStandard::kNtsc60Hz ? 1 : 0);
    top_bar->addWidget(_videoStandardCombo);
    top_bar->addStretch(1);
    top_bar->addWidget(new QLabel(tr("Live Preview:"), this));
    _previewLabel = new QLabel(this);
    _previewLabel->setFixedSize(64, 64);
    _previewLabel->setAlignment(Qt::AlignCenter);
    _previewLabel->setFrameShape(QFrame::Box);
    top_bar->addWidget(_previewLabel);
    root->addLayout(top_bar);

    _tabs = new QTabWidget(this);

    // Tab 1: Tile Frame-Sequence Animations
    QWidget* const tile_tab = new QWidget(_tabs);
    QHBoxLayout* const tile_layout = new QHBoxLayout(tile_tab);

    QVBoxLayout* const anim_left = new QVBoxLayout();
    _tileAnimList = new QListWidget(tile_tab);
    anim_left->addWidget(_tileAnimList, 1);
    QHBoxLayout* const anim_btns = new QHBoxLayout();
    QPushButton* const add_anim_btn = new QPushButton(tr("Add Animation"), tile_tab);
    QPushButton* const remove_anim_btn = new QPushButton(tr("Remove"), tile_tab);
    anim_btns->addWidget(add_anim_btn);
    anim_btns->addWidget(remove_anim_btn);
    anim_left->addLayout(anim_btns);
    tile_layout->addLayout(anim_left, 1);

    QVBoxLayout* const anim_right = new QVBoxLayout();
    QFormLayout* const anim_form = new QFormLayout();
    _tileAnimNameEdit = new QLineEdit(tile_tab);
    _tileAnimSourceSpin = new QSpinBox(tile_tab);
    _tileAnimSourceSpin->setRange(0, max_tile);
    _tileAnimPingPongCheck = new QCheckBox(tr("Ping-Pong (reverse at end)"), tile_tab);
    anim_form->addRow(tr("Name:"), _tileAnimNameEdit);
    anim_form->addRow(tr("Source Tile:"), _tileAnimSourceSpin);
    anim_form->addRow(QString(), _tileAnimPingPongCheck);
    anim_right->addLayout(anim_form);

    anim_right->addWidget(new QLabel(tr("Frames (tile index & duration in VIC-II frames):"), tile_tab));
    _framesList = new QListWidget(tile_tab);
    anim_right->addWidget(_framesList, 1);

    QHBoxLayout* const frame_edit_row = new QHBoxLayout();
    frame_edit_row->addWidget(new QLabel(tr("Tile:"), tile_tab));
    _frameTileSpin = new QSpinBox(tile_tab);
    _frameTileSpin->setRange(0, max_tile);
    frame_edit_row->addWidget(_frameTileSpin);
    frame_edit_row->addWidget(new QLabel(tr("Frames:"), tile_tab));
    _frameDurationSpin = new QSpinBox(tile_tab);
    _frameDurationSpin->setRange(1, 300);
    _frameDurationSpin->setValue(8);
    frame_edit_row->addWidget(_frameDurationSpin);
    QPushButton* const add_frame_btn = new QPushButton(tr("+ Frame"), tile_tab);
    QPushButton* const remove_frame_btn = new QPushButton(tr("- Frame"), tile_tab);
    frame_edit_row->addWidget(add_frame_btn);
    frame_edit_row->addWidget(remove_frame_btn);
    anim_right->addLayout(frame_edit_row);
    tile_layout->addLayout(anim_right, 2);

    _tabs->addTab(tile_tab, tr("Tile Animations"));

    // Tab 2: Charset Pixel-Cycling Animations
    QWidget* const cycle_tab = new QWidget(_tabs);
    QHBoxLayout* const cycle_layout = new QHBoxLayout(cycle_tab);

    QVBoxLayout* const cycle_left = new QVBoxLayout();
    _cycleList = new QListWidget(cycle_tab);
    cycle_left->addWidget(_cycleList, 1);
    QHBoxLayout* const cycle_btns = new QHBoxLayout();
    QPushButton* const add_cycle_btn = new QPushButton(tr("Add Pixel Cycle"), cycle_tab);
    QPushButton* const remove_cycle_btn = new QPushButton(tr("Remove"), cycle_tab);
    cycle_btns->addWidget(add_cycle_btn);
    cycle_btns->addWidget(remove_cycle_btn);
    cycle_left->addLayout(cycle_btns);
    cycle_layout->addLayout(cycle_left, 1);

    QFormLayout* const cycle_form = new QFormLayout();
    _cycleNameEdit = new QLineEdit(cycle_tab);
    _cycleCharSpin = new QSpinBox(cycle_tab);
    _cycleCharSpin->setRange(0, max_char);
    _cycleDirCombo = new QComboBox(cycle_tab);
    _cycleDirCombo->addItem(tr("Up"), static_cast<int>(vchar64::CycleDirection::kUp));
    _cycleDirCombo->addItem(tr("Down"), static_cast<int>(vchar64::CycleDirection::kDown));
    _cycleDirCombo->addItem(tr("Left"), static_cast<int>(vchar64::CycleDirection::kLeft));
    _cycleDirCombo->addItem(tr("Right"), static_cast<int>(vchar64::CycleDirection::kRight));
    _cycleIntervalSpin = new QSpinBox(cycle_tab);
    _cycleIntervalSpin->setRange(1, 300);
    _cycleIntervalSpin->setValue(4);
    _cycleMcCheck = new QCheckBox(tr("Multicolor 2-bit horizontal step"), cycle_tab);
    cycle_form->addRow(tr("Name:"), _cycleNameEdit);
    cycle_form->addRow(tr("Character Index:"), _cycleCharSpin);
    cycle_form->addRow(tr("Scroll Direction:"), _cycleDirCombo);
    cycle_form->addRow(tr("Interval (frames):"), _cycleIntervalSpin);
    cycle_form->addRow(QString(), _cycleMcCheck);
    cycle_layout->addLayout(cycle_form, 2);

    _tabs->addTab(cycle_tab, tr("Charset Pixel Cycles"));
    root->addWidget(_tabs, 1);

    QDialogButtonBox* const buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
        this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(buttons);

    connect(_videoStandardCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, &AnimationEditorDialog::onVideoStandardChanged);
    connect(_tabs, &QTabWidget::currentChanged, this, [this](int) { updatePreviewPixmap(); });

    connect(_tileAnimList, &QListWidget::currentRowChanged, this, &AnimationEditorDialog::onTileAnimSelected);
    connect(add_anim_btn, &QPushButton::clicked, this, &AnimationEditorDialog::onAddTileAnim);
    connect(remove_anim_btn, &QPushButton::clicked, this, &AnimationEditorDialog::onRemoveTileAnim);
    connect(_tileAnimNameEdit, &QLineEdit::textEdited, this, &AnimationEditorDialog::onTileAnimFieldEdited);
    connect(_tileAnimSourceSpin, qOverload<int>(&QSpinBox::valueChanged), this, &AnimationEditorDialog::onTileAnimFieldEdited);
    connect(_tileAnimPingPongCheck, &QCheckBox::toggled, this, &AnimationEditorDialog::onTileAnimFieldEdited);
    connect(add_frame_btn, &QPushButton::clicked, this, &AnimationEditorDialog::onAddFrame);
    connect(remove_frame_btn, &QPushButton::clicked, this, &AnimationEditorDialog::onRemoveFrame);
    connect(_framesList, &QListWidget::currentRowChanged, this, &AnimationEditorDialog::onFrameSelected);
    connect(_frameTileSpin, qOverload<int>(&QSpinBox::valueChanged), this, &AnimationEditorDialog::onFrameFieldEdited);
    connect(_frameDurationSpin, qOverload<int>(&QSpinBox::valueChanged), this, &AnimationEditorDialog::onFrameFieldEdited);

    connect(_cycleList, &QListWidget::currentRowChanged, this, &AnimationEditorDialog::onCycleSelected);
    connect(add_cycle_btn, &QPushButton::clicked, this, &AnimationEditorDialog::onAddCycle);
    connect(remove_cycle_btn, &QPushButton::clicked, this, &AnimationEditorDialog::onRemoveCycle);
    connect(_cycleNameEdit, &QLineEdit::textEdited, this, &AnimationEditorDialog::onCycleFieldEdited);
    connect(_cycleCharSpin, qOverload<int>(&QSpinBox::valueChanged), this, &AnimationEditorDialog::onCycleFieldEdited);
    connect(_cycleDirCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, &AnimationEditorDialog::onCycleFieldEdited);
    connect(_cycleIntervalSpin, qOverload<int>(&QSpinBox::valueChanged), this, &AnimationEditorDialog::onCycleFieldEdited);
    connect(_cycleMcCheck, &QCheckBox::toggled, this, &AnimationEditorDialog::onCycleFieldEdited);

    connect(&_previewTimer, &QTimer::timeout, this, &AnimationEditorDialog::onPreviewTick);
    _previewTimer.start(vchar64::VideoStandardFrameIntervalMs(_animSet.videoStandard));

    refreshTileAnimList();
    refreshCycleList();
    updatePreviewPixmap();
}

void AnimationEditorDialog::onVideoStandardChanged(int index)
{
    _animSet.videoStandard = (index == 1)
        ? vchar64::VideoStandard::kNtsc60Hz
        : vchar64::VideoStandard::kPal50Hz;
    _previewTimer.setInterval(vchar64::VideoStandardFrameIntervalMs(_animSet.videoStandard));
}

void AnimationEditorDialog::onPreviewTick()
{
    ++_previewTick;
    updatePreviewPixmap();
}

void AnimationEditorDialog::onTileAnimSelected(int row)
{
    Q_UNUSED(row)
    syncTileAnimEditors();
    updatePreviewPixmap();
}

void AnimationEditorDialog::onAddTileAnim()
{
    if (_animSet.tileAnimations.size() >= vchar64::AnimationSet::kMaxTileAnimations) {
        return;
    }
    vchar64::TileAnimation anim;
    anim.name = tr("Anim %1").arg(static_cast<int>(_animSet.tileAnimations.size()) + 1);
    anim.sourceTile = 0U;
    anim.frames.push_back(vchar64::TileAnimationFrame { 0U, 8U });
    if (_state != nullptr && _state->maxTiles() > 1) {
        anim.frames.push_back(vchar64::TileAnimationFrame { 1U, 8U });
    }
    _animSet.tileAnimations.push_back(std::move(anim));
    refreshTileAnimList();
    _tileAnimList->setCurrentRow(static_cast<int>(_animSet.tileAnimations.size()) - 1);
}

void AnimationEditorDialog::onRemoveTileAnim()
{
    const int row = _tileAnimList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _animSet.tileAnimations.size()) {
        return;
    }
    _animSet.tileAnimations.erase(_animSet.tileAnimations.begin() + static_cast<std::ptrdiff_t>(row));
    refreshTileAnimList();
}

void AnimationEditorDialog::onTileAnimFieldEdited()
{
    if (_updatingUi) {
        return;
    }
    const int row = _tileAnimList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _animSet.tileAnimations.size()) {
        return;
    }
    vchar64::TileAnimation& anim = _animSet.tileAnimations[static_cast<size_t>(row)];
    anim.name = _tileAnimNameEdit->text().trimmed();
    anim.sourceTile = static_cast<uint16_t>(_tileAnimSourceSpin->value());
    anim.pingPong = _tileAnimPingPongCheck->isChecked();
    if (QListWidgetItem* const item = _tileAnimList->item(row)) {
        item->setText(tr("Tile #%1 - %2 (%3 frames)")
                .arg(anim.sourceTile)
                .arg(anim.name.isEmpty() ? tr("<unnamed>") : anim.name)
                .arg(static_cast<int>(anim.frames.size())));
    }
}

void AnimationEditorDialog::onAddFrame()
{
    const int row = _tileAnimList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _animSet.tileAnimations.size()) {
        return;
    }
    vchar64::TileAnimation& anim = _animSet.tileAnimations[static_cast<size_t>(row)];
    if (anim.frames.size() >= vchar64::AnimationSet::kMaxFramesPerAnim) {
        return;
    }
    const uint16_t next_tile = anim.frames.empty()
        ? anim.sourceTile
        : static_cast<uint16_t>(std::min(
              static_cast<int>(anim.frames.back().tileIndex) + 1,
              _frameTileSpin->maximum()));
    anim.frames.push_back(vchar64::TileAnimationFrame { next_tile, 8U });
    refreshFramesList();
    _framesList->setCurrentRow(static_cast<int>(anim.frames.size()) - 1);
    onTileAnimFieldEdited();
}

void AnimationEditorDialog::onRemoveFrame()
{
    const int anim_row = _tileAnimList->currentRow();
    if (anim_row < 0 || static_cast<size_t>(anim_row) >= _animSet.tileAnimations.size()) {
        return;
    }
    vchar64::TileAnimation& anim = _animSet.tileAnimations[static_cast<size_t>(anim_row)];
    const int f_row = _framesList->currentRow();
    if (f_row < 0 || static_cast<size_t>(f_row) >= anim.frames.size()) {
        return;
    }
    anim.frames.erase(anim.frames.begin() + static_cast<std::ptrdiff_t>(f_row));
    refreshFramesList();
    onTileAnimFieldEdited();
}

void AnimationEditorDialog::onFrameSelected(int row)
{
    Q_UNUSED(row)
    syncFrameEditors();
}

void AnimationEditorDialog::onFrameFieldEdited()
{
    if (_updatingUi) {
        return;
    }
    const int anim_row = _tileAnimList->currentRow();
    if (anim_row < 0 || static_cast<size_t>(anim_row) >= _animSet.tileAnimations.size()) {
        return;
    }
    vchar64::TileAnimation& anim = _animSet.tileAnimations[static_cast<size_t>(anim_row)];
    const int f_row = _framesList->currentRow();
    if (f_row < 0 || static_cast<size_t>(f_row) >= anim.frames.size()) {
        return;
    }
    anim.frames[static_cast<size_t>(f_row)].tileIndex = static_cast<uint16_t>(_frameTileSpin->value());
    anim.frames[static_cast<size_t>(f_row)].durationFrames = static_cast<uint16_t>(_frameDurationSpin->value());
    if (QListWidgetItem* const item = _framesList->item(f_row)) {
        item->setText(tr("Frame %1: Tile #%2 (%3f)")
                .arg(f_row)
                .arg(anim.frames[static_cast<size_t>(f_row)].tileIndex)
                .arg(anim.frames[static_cast<size_t>(f_row)].durationFrames));
    }
}

void AnimationEditorDialog::onCycleSelected(int row)
{
    Q_UNUSED(row)
    syncCycleEditors();
    updatePreviewPixmap();
}

void AnimationEditorDialog::onAddCycle()
{
    if (_animSet.charCycles.size() >= vchar64::AnimationSet::kMaxCharCycles) {
        return;
    }
    vchar64::CharCycleAnimation cyc;
    cyc.name = tr("Cycle %1").arg(static_cast<int>(_animSet.charCycles.size()) + 1);
    cyc.charIndex = 0U;
    cyc.direction = vchar64::CycleDirection::kDown;
    cyc.intervalFrames = 4U;
    cyc.multicolor = (_state != nullptr) && _state->isMulticolorMode();
    _animSet.charCycles.push_back(std::move(cyc));
    refreshCycleList();
    _cycleList->setCurrentRow(static_cast<int>(_animSet.charCycles.size()) - 1);
}

void AnimationEditorDialog::onRemoveCycle()
{
    const int row = _cycleList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _animSet.charCycles.size()) {
        return;
    }
    _animSet.charCycles.erase(_animSet.charCycles.begin() + static_cast<std::ptrdiff_t>(row));
    refreshCycleList();
}

void AnimationEditorDialog::onCycleFieldEdited()
{
    if (_updatingUi) {
        return;
    }
    const int row = _cycleList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _animSet.charCycles.size()) {
        return;
    }
    vchar64::CharCycleAnimation& cyc = _animSet.charCycles[static_cast<size_t>(row)];
    cyc.name = _cycleNameEdit->text().trimmed();
    cyc.charIndex = static_cast<uint16_t>(_cycleCharSpin->value());
    cyc.direction = static_cast<vchar64::CycleDirection>(_cycleDirCombo->currentData().toInt());
    cyc.intervalFrames = static_cast<uint16_t>(_cycleIntervalSpin->value());
    cyc.multicolor = _cycleMcCheck->isChecked();
    if (QListWidgetItem* const item = _cycleList->item(row)) {
        item->setText(tr("Char #%1 - %2 (%3f)")
                .arg(cyc.charIndex)
                .arg(cyc.name.isEmpty() ? tr("<unnamed>") : cyc.name)
                .arg(cyc.intervalFrames));
    }
}

void AnimationEditorDialog::refreshTileAnimList()
{
    const int prev_row = _tileAnimList->currentRow();
    _tileAnimList->clear();
    for (const vchar64::TileAnimation& anim : _animSet.tileAnimations) {
        _tileAnimList->addItem(tr("Tile #%1 - %2 (%3 frames)")
                .arg(anim.sourceTile)
                .arg(anim.name.isEmpty() ? tr("<unnamed>") : anim.name)
                .arg(static_cast<int>(anim.frames.size())));
    }
    if (!_animSet.tileAnimations.empty()) {
        const int target = std::clamp(prev_row, 0, static_cast<int>(_animSet.tileAnimations.size()) - 1);
        _tileAnimList->setCurrentRow(target);
    }
    syncTileAnimEditors();
}

void AnimationEditorDialog::syncTileAnimEditors()
{
    _updatingUi = true;
    const int row = _tileAnimList->currentRow();
    const bool valid = (row >= 0 && static_cast<size_t>(row) < _animSet.tileAnimations.size());
    _tileAnimNameEdit->setEnabled(valid);
    _tileAnimSourceSpin->setEnabled(valid);
    _tileAnimPingPongCheck->setEnabled(valid);
    _framesList->setEnabled(valid);
    if (valid) {
        const vchar64::TileAnimation& anim = _animSet.tileAnimations[static_cast<size_t>(row)];
        _tileAnimNameEdit->setText(anim.name);
        _tileAnimSourceSpin->setValue(static_cast<int>(anim.sourceTile));
        _tileAnimPingPongCheck->setChecked(anim.pingPong);
    } else {
        _tileAnimNameEdit->clear();
        _tileAnimSourceSpin->setValue(0);
        _tileAnimPingPongCheck->setChecked(false);
    }
    _updatingUi = false;
    refreshFramesList();
}

void AnimationEditorDialog::refreshFramesList()
{
    const int prev_row = _framesList->currentRow();
    _framesList->clear();
    const int anim_row = _tileAnimList->currentRow();
    if (anim_row >= 0 && static_cast<size_t>(anim_row) < _animSet.tileAnimations.size()) {
        const vchar64::TileAnimation& anim = _animSet.tileAnimations[static_cast<size_t>(anim_row)];
        for (size_t i = 0U; i < anim.frames.size(); ++i) {
            _framesList->addItem(tr("Frame %1: Tile #%2 (%3f)")
                    .arg(static_cast<int>(i))
                    .arg(anim.frames[i].tileIndex)
                    .arg(anim.frames[i].durationFrames));
        }
        if (!anim.frames.empty()) {
            const int target = std::clamp(prev_row, 0, static_cast<int>(anim.frames.size()) - 1);
            _framesList->setCurrentRow(target);
        }
    }
    syncFrameEditors();
}

void AnimationEditorDialog::syncFrameEditors()
{
    _updatingUi = true;
    const int anim_row = _tileAnimList->currentRow();
    const int f_row = _framesList->currentRow();
    const bool valid = (anim_row >= 0 && static_cast<size_t>(anim_row) < _animSet.tileAnimations.size())
        && (f_row >= 0 && static_cast<size_t>(f_row) < _animSet.tileAnimations[static_cast<size_t>(anim_row)].frames.size());
    _frameTileSpin->setEnabled(valid);
    _frameDurationSpin->setEnabled(valid);
    if (valid) {
        const vchar64::TileAnimationFrame& fr = _animSet.tileAnimations[static_cast<size_t>(anim_row)].frames[static_cast<size_t>(f_row)];
        _frameTileSpin->setValue(static_cast<int>(fr.tileIndex));
        _frameDurationSpin->setValue(static_cast<int>(fr.durationFrames));
    }
    _updatingUi = false;
}

void AnimationEditorDialog::refreshCycleList()
{
    const int prev_row = _cycleList->currentRow();
    _cycleList->clear();
    for (const vchar64::CharCycleAnimation& cyc : _animSet.charCycles) {
        _cycleList->addItem(tr("Char #%1 - %2 (%3f)")
                .arg(cyc.charIndex)
                .arg(cyc.name.isEmpty() ? tr("<unnamed>") : cyc.name)
                .arg(cyc.intervalFrames));
    }
    if (!_animSet.charCycles.empty()) {
        const int target = std::clamp(prev_row, 0, static_cast<int>(_animSet.charCycles.size()) - 1);
        _cycleList->setCurrentRow(target);
    }
    syncCycleEditors();
}

void AnimationEditorDialog::syncCycleEditors()
{
    _updatingUi = true;
    const int row = _cycleList->currentRow();
    const bool valid = (row >= 0 && static_cast<size_t>(row) < _animSet.charCycles.size());
    _cycleNameEdit->setEnabled(valid);
    _cycleCharSpin->setEnabled(valid);
    _cycleDirCombo->setEnabled(valid);
    _cycleIntervalSpin->setEnabled(valid);
    _cycleMcCheck->setEnabled(valid);
    if (valid) {
        const vchar64::CharCycleAnimation& cyc = _animSet.charCycles[static_cast<size_t>(row)];
        _cycleNameEdit->setText(cyc.name);
        _cycleCharSpin->setValue(static_cast<int>(cyc.charIndex));
        _cycleDirCombo->setCurrentIndex(static_cast<int>(cyc.direction));
        _cycleIntervalSpin->setValue(static_cast<int>(cyc.intervalFrames));
        _cycleMcCheck->setChecked(cyc.multicolor);
    } else {
        _cycleNameEdit->clear();
        _cycleCharSpin->setValue(0);
        _cycleDirCombo->setCurrentIndex(1);
        _cycleIntervalSpin->setValue(4);
        _cycleMcCheck->setChecked(false);
    }
    _updatingUi = false;
}

void AnimationEditorDialog::updatePreviewPixmap()
{
    if (_state == nullptr || _previewLabel == nullptr) {
        return;
    }

    QImage preview_img;
    if (_tabs->currentIndex() == 0) {
        const int row = _tileAnimList->currentRow();
        if (row >= 0 && static_cast<size_t>(row) < _animSet.tileAnimations.size()) {
            const vchar64::TileAnimation& anim = _animSet.tileAnimations[static_cast<size_t>(row)];
            const uint16_t resolved = vchar64::ResolveAnimatedTile(_animSet, anim.sourceTile, _previewTick);
            preview_img = RenderTileImage(*_state, static_cast<int>(resolved));
        }
    } else {
        const int row = _cycleList->currentRow();
        if (row >= 0 && static_cast<size_t>(row) < _animSet.charCycles.size()) {
            const vchar64::CharCycleAnimation& cyc = _animSet.charCycles[static_cast<size_t>(row)];
            std::array<uint8_t, 8> src_glyph { };
            const size_t offset = static_cast<size_t>(cyc.charIndex) * 8U;
            if (offset + 8U <= _state->charset().size()) {
                std::copy_n(_state->charset().data() + offset, 8U, src_glyph.data());
            }
            const std::array<uint8_t, 8> cycled = vchar64::EvaluateCycledCharGlyph(
                src_glyph.data(),
                cyc,
                _previewTick);
            preview_img = RenderCharGlyphImage(*_state, cycled.data(), cyc.multicolor);
        }
    }

    if (preview_img.isNull()) {
        _previewLabel->clear();
        return;
    }
    _previewLabel->setPixmap(QPixmap::fromImage(
        preview_img.scaled(60, 60, Qt::KeepAspectRatio, Qt::FastTransformation)));
}
