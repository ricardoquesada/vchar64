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
#include <cstddef>
#include <cstdint>
#include <utility>

#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QListWidgetItem>
#include <QPixmap>
#include <QPushButton>
#include <QSpinBox>
#include <QString>
#include <QTabWidget>
#include <QVBoxLayout>
#include <QWidget>

#include "core/animation.h"
#include "palette.h"
#include "state.h"

namespace {

// Renders a single 8x8 glyph into an ARGB32 QImage using State's current colors
// and returns the rendered image.
[[nodiscard]] QImage RenderCharGlyphImage(
    const State& state,
    const uint8_t glyph[8],
    bool is_multicolor)
{
    QImage image(8, 8, QImage::Format_ARGB32);
    const QColor background_color = Palette::getColor(state.getGlobalColorForPen(State::PEN_BACKGROUND));
    const QColor multicolor1_color = Palette::getColor(state.getGlobalColorForPen(State::PEN_MULTICOLOR1));
    const QColor multicolor2_color = Palette::getColor(state.getGlobalColorForPen(State::PEN_MULTICOLOR2));
    const QColor foreground_color = Palette::getColor(state.getGlobalColorForPen(State::PEN_FOREGROUND));

    for (int y = 0; y < 8; ++y) {
        const uint8_t row_bits = glyph[y];
        if (is_multicolor) {
            for (int pair = 0; pair < 4; ++pair) {
                const uint8_t color_bits = static_cast<uint8_t>((row_bits >> (6 - pair * 2)) & 0x03U);
                QColor pixel_color = background_color;
                if (color_bits == 1U) {
                    pixel_color = multicolor1_color;
                } else if (color_bits == 2U) {
                    pixel_color = multicolor2_color;
                } else if (color_bits == 3U) {
                    pixel_color = foreground_color;
                }
                image.setPixelColor(pair * 2, y, pixel_color);
                image.setPixelColor(pair * 2 + 1, y, pixel_color);
            }
        } else {
            for (int x = 0; x < 8; ++x) {
                const bool is_foreground = ((row_bits >> (7 - x)) & 0x01U) != 0U;
                image.setPixelColor(x, y, is_foreground ? foreground_color : background_color);
            }
        }
    }
    return image;
}

// Renders a tile by compositing its constituent 8x8 characters from State and
// returns the resulting ARGB32 QImage.
[[nodiscard]] QImage RenderTileImage(const State& state, int tile_index)
{
    const State::TileProperties tile_properties = state.tileProperties();
    const int tile_width = std::max(1, tile_properties.size.width());
    const int tile_height = std::max(1, tile_properties.size.height());
    QImage image(tile_width * 8, tile_height * 8, QImage::Format_ARGB32);
    const bool is_multicolor = state.isMulticolorMode();
    const State::CharsetBuffer& charset = state.charset();
    const int max_chars = state.activeCharCount();

    for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
        for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
            const int char_index = state.getTileCharIndex(tile_index, sub_x, sub_y);
            std::array<uint8_t, 8> glyph { };
            if (char_index >= 0 && char_index < max_chars) {
                const size_t offset = static_cast<size_t>(char_index) * 8U;
                if (offset + 8U <= charset.size()) {
                    std::copy_n(charset.data() + offset, 8U, glyph.data());
                }
            }
            const QImage char_image = RenderCharGlyphImage(state, glyph.data(), is_multicolor);
            for (int pixel_y = 0; pixel_y < 8; ++pixel_y) {
                for (int pixel_x = 0; pixel_x < 8; ++pixel_x) {
                    image.setPixelColor(
                        sub_x * 8 + pixel_x,
                        sub_y * 8 + pixel_y,
                        char_image.pixelColor(pixel_x, pixel_y));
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

    // Top bar: video standard selector and live animation preview box.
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

    // Tab 1: tile frame-sequence animations.
    QWidget* const tile_tab = new QWidget(_tabs);
    QHBoxLayout* const tile_layout = new QHBoxLayout(tile_tab);

    QVBoxLayout* const animation_left_layout = new QVBoxLayout();
    _tileAnimList = new QListWidget(tile_tab);
    animation_left_layout->addWidget(_tileAnimList, 1);
    QHBoxLayout* const animation_buttons_layout = new QHBoxLayout();
    QPushButton* const add_animation_button = new QPushButton(tr("Add Animation"), tile_tab);
    QPushButton* const remove_animation_button = new QPushButton(tr("Remove"), tile_tab);
    animation_buttons_layout->addWidget(add_animation_button);
    animation_buttons_layout->addWidget(remove_animation_button);
    animation_left_layout->addLayout(animation_buttons_layout);
    tile_layout->addLayout(animation_left_layout, 1);

    QVBoxLayout* const animation_right_layout = new QVBoxLayout();
    QFormLayout* const animation_form = new QFormLayout();
    _tileAnimNameEdit = new QLineEdit(tile_tab);
    _tileAnimSourceSpin = new QSpinBox(tile_tab);
    _tileAnimSourceSpin->setRange(0, max_tile);
    _tileAnimPingPongCheck = new QCheckBox(tr("Ping-Pong (reverse at end)"), tile_tab);
    animation_form->addRow(tr("Name:"), _tileAnimNameEdit);
    animation_form->addRow(tr("Source Tile:"), _tileAnimSourceSpin);
    animation_form->addRow(QString(), _tileAnimPingPongCheck);
    animation_right_layout->addLayout(animation_form);

    animation_right_layout->addWidget(new QLabel(tr("Frames (tile index & duration in VIC-II frames):"), tile_tab));
    _framesList = new QListWidget(tile_tab);
    animation_right_layout->addWidget(_framesList, 1);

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
    QPushButton* const add_frame_button = new QPushButton(tr("+ Frame"), tile_tab);
    QPushButton* const remove_frame_button = new QPushButton(tr("- Frame"), tile_tab);
    frame_edit_row->addWidget(add_frame_button);
    frame_edit_row->addWidget(remove_frame_button);
    animation_right_layout->addLayout(frame_edit_row);
    tile_layout->addLayout(animation_right_layout, 2);

    _tabs->addTab(tile_tab, tr("Tile Animations"));

    // Tab 2: charset pixel-cycling animations.
    QWidget* const cycle_tab = new QWidget(_tabs);
    QHBoxLayout* const cycle_layout = new QHBoxLayout(cycle_tab);

    QVBoxLayout* const cycle_left_layout = new QVBoxLayout();
    _cycleList = new QListWidget(cycle_tab);
    cycle_left_layout->addWidget(_cycleList, 1);
    QHBoxLayout* const cycle_buttons_layout = new QHBoxLayout();
    QPushButton* const add_cycle_button = new QPushButton(tr("Add Pixel Cycle"), cycle_tab);
    QPushButton* const remove_cycle_button = new QPushButton(tr("Remove"), cycle_tab);
    cycle_buttons_layout->addWidget(add_cycle_button);
    cycle_buttons_layout->addWidget(remove_cycle_button);
    cycle_left_layout->addLayout(cycle_buttons_layout);
    cycle_layout->addLayout(cycle_left_layout, 1);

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
    connect(add_animation_button, &QPushButton::clicked, this, &AnimationEditorDialog::onAddTileAnim);
    connect(remove_animation_button, &QPushButton::clicked, this, &AnimationEditorDialog::onRemoveTileAnim);
    connect(_tileAnimNameEdit, &QLineEdit::textEdited, this, &AnimationEditorDialog::onTileAnimFieldEdited);
    connect(_tileAnimSourceSpin, qOverload<int>(&QSpinBox::valueChanged), this, &AnimationEditorDialog::onTileAnimFieldEdited);
    connect(_tileAnimPingPongCheck, &QCheckBox::toggled, this, &AnimationEditorDialog::onTileAnimFieldEdited);
    connect(add_frame_button, &QPushButton::clicked, this, &AnimationEditorDialog::onAddFrame);
    connect(remove_frame_button, &QPushButton::clicked, this, &AnimationEditorDialog::onRemoveFrame);
    connect(_framesList, &QListWidget::currentRowChanged, this, &AnimationEditorDialog::onFrameSelected);
    connect(_frameTileSpin, qOverload<int>(&QSpinBox::valueChanged), this, &AnimationEditorDialog::onFrameFieldEdited);
    connect(_frameDurationSpin, qOverload<int>(&QSpinBox::valueChanged), this, &AnimationEditorDialog::onFrameFieldEdited);

    connect(_cycleList, &QListWidget::currentRowChanged, this, &AnimationEditorDialog::onCycleSelected);
    connect(add_cycle_button, &QPushButton::clicked, this, &AnimationEditorDialog::onAddCycle);
    connect(remove_cycle_button, &QPushButton::clicked, this, &AnimationEditorDialog::onRemoveCycle);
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
    vchar64::TileAnimation animation;
    animation.name = tr("Anim %1").arg(static_cast<int>(_animSet.tileAnimations.size()) + 1);
    animation.sourceTile = 0U;
    animation.frames.push_back(vchar64::TileAnimationFrame { 0U, 8U });
    if (_state != nullptr && _state->maxTiles() > 1) {
        animation.frames.push_back(vchar64::TileAnimationFrame { 1U, 8U });
    }
    _animSet.tileAnimations.push_back(std::move(animation));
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
    vchar64::TileAnimation& animation = _animSet.tileAnimations[static_cast<size_t>(row)];
    animation.name = _tileAnimNameEdit->text().trimmed();
    animation.sourceTile = static_cast<uint16_t>(_tileAnimSourceSpin->value());
    animation.pingPong = _tileAnimPingPongCheck->isChecked();
    if (QListWidgetItem* const item = _tileAnimList->item(row)) {
        item->setText(tr("Tile #%1 - %2 (%3 frames)")
                .arg(animation.sourceTile)
                .arg(animation.name.isEmpty() ? tr("<unnamed>") : animation.name)
                .arg(static_cast<int>(animation.frames.size())));
    }
}

void AnimationEditorDialog::onAddFrame()
{
    const int row = _tileAnimList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _animSet.tileAnimations.size()) {
        return;
    }
    vchar64::TileAnimation& animation = _animSet.tileAnimations[static_cast<size_t>(row)];
    if (animation.frames.size() >= vchar64::AnimationSet::kMaxFramesPerAnim) {
        return;
    }
    const uint16_t next_tile = animation.frames.empty()
        ? animation.sourceTile
        : static_cast<uint16_t>(std::min(
              static_cast<int>(animation.frames.back().tileIndex) + 1,
              _frameTileSpin->maximum()));
    animation.frames.push_back(vchar64::TileAnimationFrame { next_tile, 8U });
    refreshFramesList();
    _framesList->setCurrentRow(static_cast<int>(animation.frames.size()) - 1);
    onTileAnimFieldEdited();
}

void AnimationEditorDialog::onRemoveFrame()
{
    const int animation_row = _tileAnimList->currentRow();
    if (animation_row < 0 || static_cast<size_t>(animation_row) >= _animSet.tileAnimations.size()) {
        return;
    }
    vchar64::TileAnimation& animation = _animSet.tileAnimations[static_cast<size_t>(animation_row)];
    const int frame_row = _framesList->currentRow();
    if (frame_row < 0 || static_cast<size_t>(frame_row) >= animation.frames.size()) {
        return;
    }
    animation.frames.erase(animation.frames.begin() + static_cast<std::ptrdiff_t>(frame_row));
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
    const int animation_row = _tileAnimList->currentRow();
    if (animation_row < 0 || static_cast<size_t>(animation_row) >= _animSet.tileAnimations.size()) {
        return;
    }
    vchar64::TileAnimation& animation = _animSet.tileAnimations[static_cast<size_t>(animation_row)];
    const int frame_row = _framesList->currentRow();
    if (frame_row < 0 || static_cast<size_t>(frame_row) >= animation.frames.size()) {
        return;
    }
    animation.frames[static_cast<size_t>(frame_row)].tileIndex = static_cast<uint16_t>(_frameTileSpin->value());
    animation.frames[static_cast<size_t>(frame_row)].durationFrames = static_cast<uint16_t>(_frameDurationSpin->value());
    if (QListWidgetItem* const item = _framesList->item(frame_row)) {
        item->setText(tr("Frame %1: Tile #%2 (%3f)")
                .arg(frame_row)
                .arg(animation.frames[static_cast<size_t>(frame_row)].tileIndex)
                .arg(animation.frames[static_cast<size_t>(frame_row)].durationFrames));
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
    vchar64::CharCycleAnimation cycle;
    cycle.name = tr("Cycle %1").arg(static_cast<int>(_animSet.charCycles.size()) + 1);
    cycle.charIndex = 0U;
    cycle.direction = vchar64::CycleDirection::kDown;
    cycle.intervalFrames = 4U;
    cycle.multicolor = (_state != nullptr) && _state->isMulticolorMode();
    _animSet.charCycles.push_back(std::move(cycle));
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
    vchar64::CharCycleAnimation& cycle = _animSet.charCycles[static_cast<size_t>(row)];
    cycle.name = _cycleNameEdit->text().trimmed();
    cycle.charIndex = static_cast<uint16_t>(_cycleCharSpin->value());
    cycle.direction = static_cast<vchar64::CycleDirection>(_cycleDirCombo->currentData().toInt());
    cycle.intervalFrames = static_cast<uint16_t>(_cycleIntervalSpin->value());
    cycle.multicolor = _cycleMcCheck->isChecked();
    if (QListWidgetItem* const item = _cycleList->item(row)) {
        item->setText(tr("Char #%1 - %2 (%3f)")
                .arg(cycle.charIndex)
                .arg(cycle.name.isEmpty() ? tr("<unnamed>") : cycle.name)
                .arg(cycle.intervalFrames));
    }
}

void AnimationEditorDialog::refreshTileAnimList()
{
    const int previous_row = _tileAnimList->currentRow();
    _tileAnimList->clear();
    for (const vchar64::TileAnimation& animation : _animSet.tileAnimations) {
        _tileAnimList->addItem(tr("Tile #%1 - %2 (%3 frames)")
                .arg(animation.sourceTile)
                .arg(animation.name.isEmpty() ? tr("<unnamed>") : animation.name)
                .arg(static_cast<int>(animation.frames.size())));
    }
    if (!_animSet.tileAnimations.empty()) {
        const int target_row = std::clamp(previous_row, 0, static_cast<int>(_animSet.tileAnimations.size()) - 1);
        _tileAnimList->setCurrentRow(target_row);
    }
    syncTileAnimEditors();
}

void AnimationEditorDialog::syncTileAnimEditors()
{
    _updatingUi = true;
    const int row = _tileAnimList->currentRow();
    const bool is_valid = (row >= 0 && static_cast<size_t>(row) < _animSet.tileAnimations.size());
    _tileAnimNameEdit->setEnabled(is_valid);
    _tileAnimSourceSpin->setEnabled(is_valid);
    _tileAnimPingPongCheck->setEnabled(is_valid);
    _framesList->setEnabled(is_valid);
    if (is_valid) {
        const vchar64::TileAnimation& animation = _animSet.tileAnimations[static_cast<size_t>(row)];
        _tileAnimNameEdit->setText(animation.name);
        _tileAnimSourceSpin->setValue(static_cast<int>(animation.sourceTile));
        _tileAnimPingPongCheck->setChecked(animation.pingPong);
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
    const int previous_row = _framesList->currentRow();
    _framesList->clear();
    const int animation_row = _tileAnimList->currentRow();
    if (animation_row >= 0 && static_cast<size_t>(animation_row) < _animSet.tileAnimations.size()) {
        const vchar64::TileAnimation& animation = _animSet.tileAnimations[static_cast<size_t>(animation_row)];
        for (size_t i = 0U; i < animation.frames.size(); ++i) {
            _framesList->addItem(tr("Frame %1: Tile #%2 (%3f)")
                    .arg(static_cast<int>(i))
                    .arg(animation.frames[i].tileIndex)
                    .arg(animation.frames[i].durationFrames));
        }
        if (!animation.frames.empty()) {
            const int target_row = std::clamp(previous_row, 0, static_cast<int>(animation.frames.size()) - 1);
            _framesList->setCurrentRow(target_row);
        }
    }
    syncFrameEditors();
}

void AnimationEditorDialog::syncFrameEditors()
{
    _updatingUi = true;
    const int animation_row = _tileAnimList->currentRow();
    const int frame_row = _framesList->currentRow();
    const bool is_valid = (animation_row >= 0 && static_cast<size_t>(animation_row) < _animSet.tileAnimations.size())
        && (frame_row >= 0 && static_cast<size_t>(frame_row) < _animSet.tileAnimations[static_cast<size_t>(animation_row)].frames.size());
    _frameTileSpin->setEnabled(is_valid);
    _frameDurationSpin->setEnabled(is_valid);
    if (is_valid) {
        const vchar64::TileAnimationFrame& frame = _animSet.tileAnimations[static_cast<size_t>(animation_row)].frames[static_cast<size_t>(frame_row)];
        _frameTileSpin->setValue(static_cast<int>(frame.tileIndex));
        _frameDurationSpin->setValue(static_cast<int>(frame.durationFrames));
    }
    _updatingUi = false;
}

void AnimationEditorDialog::refreshCycleList()
{
    const int previous_row = _cycleList->currentRow();
    _cycleList->clear();
    for (const vchar64::CharCycleAnimation& cycle : _animSet.charCycles) {
        _cycleList->addItem(tr("Char #%1 - %2 (%3f)")
                .arg(cycle.charIndex)
                .arg(cycle.name.isEmpty() ? tr("<unnamed>") : cycle.name)
                .arg(cycle.intervalFrames));
    }
    if (!_animSet.charCycles.empty()) {
        const int target_row = std::clamp(previous_row, 0, static_cast<int>(_animSet.charCycles.size()) - 1);
        _cycleList->setCurrentRow(target_row);
    }
    syncCycleEditors();
}

void AnimationEditorDialog::syncCycleEditors()
{
    _updatingUi = true;
    const int row = _cycleList->currentRow();
    const bool is_valid = (row >= 0 && static_cast<size_t>(row) < _animSet.charCycles.size());
    _cycleNameEdit->setEnabled(is_valid);
    _cycleCharSpin->setEnabled(is_valid);
    _cycleDirCombo->setEnabled(is_valid);
    _cycleIntervalSpin->setEnabled(is_valid);
    _cycleMcCheck->setEnabled(is_valid);
    if (is_valid) {
        const vchar64::CharCycleAnimation& cycle = _animSet.charCycles[static_cast<size_t>(row)];
        _cycleNameEdit->setText(cycle.name);
        _cycleCharSpin->setValue(static_cast<int>(cycle.charIndex));
        _cycleDirCombo->setCurrentIndex(static_cast<int>(cycle.direction));
        _cycleIntervalSpin->setValue(static_cast<int>(cycle.intervalFrames));
        _cycleMcCheck->setChecked(cycle.multicolor);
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

    QImage preview_image;
    if (_tabs->currentIndex() == 0) {
        const int row = _tileAnimList->currentRow();
        if (row >= 0 && static_cast<size_t>(row) < _animSet.tileAnimations.size()) {
            const vchar64::TileAnimation& animation = _animSet.tileAnimations[static_cast<size_t>(row)];
            const uint16_t resolved_tile = vchar64::ResolveAnimatedTile(_animSet, animation.sourceTile, _previewTick);
            preview_image = RenderTileImage(*_state, static_cast<int>(resolved_tile));
        }
    } else {
        const int row = _cycleList->currentRow();
        if (row >= 0 && static_cast<size_t>(row) < _animSet.charCycles.size()) {
            const vchar64::CharCycleAnimation& cycle = _animSet.charCycles[static_cast<size_t>(row)];
            std::array<uint8_t, 8> source_glyph { };
            const size_t offset = static_cast<size_t>(cycle.charIndex) * 8U;
            if (offset + 8U <= _state->charset().size()) {
                std::copy_n(_state->charset().data() + offset, 8U, source_glyph.data());
            }
            const std::array<uint8_t, 8> cycled_glyph = vchar64::EvaluateCycledCharGlyph(
                source_glyph.data(),
                cycle,
                _previewTick);
            preview_image = RenderCharGlyphImage(*_state, cycled_glyph.data(), cycle.multicolor);
        }
    }

    if (preview_image.isNull()) {
        _previewLabel->clear();
        return;
    }
    _previewLabel->setPixmap(QPixmap::fromImage(
        preview_image.scaled(60, 60, Qt::KeepAspectRatio, Qt::FastTransformation)));
}
