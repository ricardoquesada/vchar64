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

// Interactive C64 4-bit Edge (NESW) and Corner (Wang) Terrain Set editor dialog.

#include "terraineditordialog.h"

#include <algorithm>
#include <cstddef>

#include <QColorDialog>
#include <QDialogButtonBox>
#include <QEvent>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QListWidget>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPen>
#include <QPixmap>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QToolTip>
#include <QVBoxLayout>
#include <QWidget>

#include "core/documentimagerenderer.h"
#include "state.h"

class TerrainTilesetCanvas : public QWidget {
public:
    explicit TerrainTilesetCanvas(const State& state, QWidget* parent = nullptr)
        : QWidget(parent)
        , _state(state)
    {
        setMouseTracking(true);
        rebuildTileImages();
    }

    void setContext(vchar64::TerrainSet* set, uint8_t active_terrain_id)
    {
        _terrainSet = set;
        _activeTerrainId = active_terrain_id;
        update();
    }

    std::function<void()> onMasksChanged;

protected:
    [[nodiscard]] QSize sizeHint() const override
    {
        const int cols = kColumns;
        const int rows = std::max(1, (_maxTiles + cols - 1) / cols);
        return QSize(cols * _cellPx + 8, rows * _cellPx + 8);
    }

    void paintEvent(QPaintEvent* event) override
    {
        Q_UNUSED(event)
        QPainter painter(this);
        painter.fillRect(rect(), palette().color(QPalette::Base));

        const int cols = kColumns;
        QFont idx_font = painter.font();
        idx_font.setPixelSize(9);
        idx_font.setBold(true);
        painter.setFont(idx_font);

        for (int tile_idx = 0; tile_idx < _maxTiles; ++tile_idx) {
            const int col = tile_idx % cols;
            const int row = tile_idx / cols;
            const QRect cell_rect(4 + col * _cellPx, 4 + row * _cellPx, _cellPx - 2, _cellPx - 2);

            if (static_cast<size_t>(tile_idx) < _tileImages.size()) {
                painter.drawImage(cell_rect, _tileImages[static_cast<size_t>(tile_idx)]);
            }
            painter.setPen(QColor(110, 110, 110, 160));
            painter.setBrush(Qt::NoBrush);
            painter.drawRect(cell_rect);

            if (_terrainSet != nullptr) {
                const auto it = _terrainSet->tileMasks.find(static_cast<uint16_t>(tile_idx));
                if (it != _terrainSet->tileMasks.end()) {
                    const vchar64::TerrainTileMask& mask = it->second;
                    const int w = cell_rect.width();
                    const int h = cell_rect.height();
                    const int band = std::max(5, std::min(w, h) / 4);

                    if (_terrainSet->matchType == vchar64::TerrainMatchType::kEdge4) {
                        if (mask.baseTerrain > 0U && static_cast<size_t>(mask.baseTerrain) <= _terrainSet->terrains.size()) {
                            QColor col_fill = _terrainSet->terrains[static_cast<size_t>(mask.baseTerrain - 1U)].color;
                            col_fill.setAlpha(110);
                            const QRect center_dot(
                                cell_rect.center().x() - band / 2,
                                cell_rect.center().y() - band / 2,
                                band,
                                band);
                            painter.fillRect(center_dot, col_fill);

                            col_fill.setAlpha(200);
                            if (mask.sides[0] != 0U) { // N
                                painter.fillRect(QRect(cell_rect.left() + band, cell_rect.top(), w - 2 * band, band), col_fill);
                            }
                            if (mask.sides[1] != 0U) { // E
                                painter.fillRect(QRect(cell_rect.right() - band + 1, cell_rect.top() + band, band, h - 2 * band), col_fill);
                            }
                            if (mask.sides[2] != 0U) { // S
                                painter.fillRect(QRect(cell_rect.left() + band, cell_rect.bottom() - band + 1, w - 2 * band, band), col_fill);
                            }
                            if (mask.sides[3] != 0U) { // W
                                painter.fillRect(QRect(cell_rect.left(), cell_rect.top() + band, band, h - 2 * band), col_fill);
                            }
                        }
                    } else {
                        const int half_w = w / 2;
                        const int half_h = h / 2;
                        const std::array<QRect, 4> corner_rects { {
                            QRect(cell_rect.left(), cell_rect.top(), half_w, half_h),
                            QRect(cell_rect.left() + half_w, cell_rect.top(), w - half_w, half_h),
                            QRect(cell_rect.left(), cell_rect.top() + half_h, half_w, h - half_h),
                            QRect(cell_rect.left() + half_w, cell_rect.top() + half_h, w - half_w, h - half_h),
                        } };
                        for (size_t i = 0U; i < 4U; ++i) {
                            const uint8_t tid = mask.sides[i];
                            if (tid > 0U && static_cast<size_t>(tid) <= _terrainSet->terrains.size()) {
                                QColor col_fill = _terrainSet->terrains[static_cast<size_t>(tid - 1U)].color;
                                col_fill.setAlpha(155);
                                painter.fillRect(corner_rects[i], col_fill);
                            }
                        }
                    }
                }

                // Live hover zone highlight so edge/corner targets are obvious before clicking.
                if (tile_idx == _hoverTile && _hoverZone >= 0) {
                    const int w = cell_rect.width();
                    const int h = cell_rect.height();
                    const int band = std::max(5, std::min(w, h) / 4);
                    QRect zone_rect;
                    if (_terrainSet->matchType == vchar64::TerrainMatchType::kEdge4) {
                        if (_hoverZone == 0) {
                            zone_rect = QRect(cell_rect.left() + band, cell_rect.top(), w - 2 * band, band);
                        } else if (_hoverZone == 1) {
                            zone_rect = QRect(cell_rect.right() - band + 1, cell_rect.top() + band, band, h - 2 * band);
                        } else if (_hoverZone == 2) {
                            zone_rect = QRect(cell_rect.left() + band, cell_rect.bottom() - band + 1, w - 2 * band, band);
                        } else if (_hoverZone == 3) {
                            zone_rect = QRect(cell_rect.left(), cell_rect.top() + band, band, h - 2 * band);
                        } else {
                            zone_rect = QRect(cell_rect.center().x() - band / 2, cell_rect.center().y() - band / 2, band, band);
                        }
                    } else {
                        const int half_w = w / 2;
                        const int half_h = h / 2;
                        const int cx = _hoverZone & 1;
                        const int cy = (_hoverZone >> 1) & 1;
                        zone_rect = QRect(
                            cell_rect.left() + (cx ? half_w : 0),
                            cell_rect.top() + (cy ? half_h : 0),
                            cx ? (w - half_w) : half_w,
                            cy ? (h - half_h) : half_h);
                    }
                    painter.fillRect(zone_rect, QColor(255, 255, 255, 95));
                    painter.setPen(QColor(255, 255, 255, 220));
                    painter.drawRect(zone_rect.adjusted(0, 0, -1, -1));
                }
            }

            // Small readable tile index badge in top-left corner so Erase Tile and tagging stay clear.
            const QRect badge_rect(cell_rect.left() + 1, cell_rect.top() + 1, 20, 11);
            painter.fillRect(badge_rect, QColor(0, 0, 0, 155));
            painter.setPen(QColor(240, 240, 240, 235));
            painter.drawText(badge_rect, Qt::AlignCenter, QString::number(tile_idx));
        }
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        const int col = (event->pos().x() - 4) / _cellPx;
        const int row = (event->pos().y() - 4) / _cellPx;
        int next_tile = -1;
        int next_zone = -1;
        if (col >= 0 && col < kColumns && row >= 0) {
            const int candidate = row * kColumns + col;
            const QRect cell_rect(4 + col * _cellPx, 4 + row * _cellPx, _cellPx - 2, _cellPx - 2);
            if (candidate >= 0 && candidate < _maxTiles && cell_rect.contains(event->pos())) {
                next_tile = candidate;
                const qreal rel_x = static_cast<qreal>(event->pos().x() - cell_rect.left()) / static_cast<qreal>(cell_rect.width());
                const qreal rel_y = static_cast<qreal>(event->pos().y() - cell_rect.top()) / static_cast<qreal>(cell_rect.height());
                if (_terrainSet != nullptr && _terrainSet->matchType == vchar64::TerrainMatchType::kEdge4) {
                    if (rel_y < 0.28) {
                        next_zone = 0; // N
                    } else if (rel_x > 0.72) {
                        next_zone = 1; // E
                    } else if (rel_y > 0.72) {
                        next_zone = 2; // S
                    } else if (rel_x < 0.28) {
                        next_zone = 3; // W
                    } else {
                        next_zone = 4; // Center (isolated)
                    }
                } else {
                    next_zone = (rel_y < 0.5 ? 0 : 2) + (rel_x < 0.5 ? 0 : 1);
                }
            }
        }

        if (next_tile != _hoverTile || next_zone != _hoverZone) {
            _hoverTile = next_tile;
            _hoverZone = next_zone;
            if (_hoverTile >= 0) {
                static constexpr const char* kEdgeZoneNames[5] = { "North edge", "East edge", "South edge", "West edge", "Center (isolated)" };
                static constexpr const char* kCornerZoneNames[4] = { "NW corner", "NE corner", "SW corner", "SE corner" };
                const char* zone_name = (_terrainSet != nullptr && _terrainSet->matchType == vchar64::TerrainMatchType::kEdge4)
                    ? kEdgeZoneNames[std::clamp(_hoverZone, 0, 4)]
                    : kCornerZoneNames[std::clamp(_hoverZone, 0, 3)];
                setToolTip(QStringLiteral("Tile #%1 — Left-click: toggle %2 | Right-click: clear")
                        .arg(_hoverTile)
                        .arg(QLatin1String(zone_name)));
            } else {
                setToolTip(QString());
            }
            update();
        }
    }

    void leaveEvent(QEvent* event) override
    {
        Q_UNUSED(event)
        if (_hoverTile != -1) {
            _hoverTile = -1;
            _hoverZone = -1;
            update();
        }
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        if (_terrainSet == nullptr
            || (event->button() != Qt::LeftButton && event->button() != Qt::RightButton)) {
            return;
        }
        const int col = (event->pos().x() - 4) / _cellPx;
        const int row = (event->pos().y() - 4) / _cellPx;
        if (col < 0 || col >= kColumns || row < 0) {
            return;
        }
        const int tile_idx = row * kColumns + col;
        if (tile_idx < 0 || tile_idx >= _maxTiles) {
            return;
        }

        const QRect cell_rect(4 + col * _cellPx, 4 + row * _cellPx, _cellPx - 2, _cellPx - 2);
        if (!cell_rect.contains(event->pos())) {
            return;
        }

        const qreal rel_x = static_cast<qreal>(event->pos().x() - cell_rect.left()) / static_cast<qreal>(cell_rect.width());
        const qreal rel_y = static_cast<qreal>(event->pos().y() - cell_rect.top()) / static_cast<qreal>(cell_rect.height());
        const uint16_t key = static_cast<uint16_t>(tile_idx);

        if (event->button() == Qt::RightButton) {
            if (_terrainSet->matchType == vchar64::TerrainMatchType::kEdge4) {
                _terrainSet->tileMasks.erase(key);
            } else {
                const auto it = _terrainSet->tileMasks.find(key);
                if (it != _terrainSet->tileMasks.end()) {
                    const size_t corner = (rel_y < 0.5 ? 0U : 2U) + (rel_x < 0.5 ? 0U : 1U);
                    it->second.sides[corner] = 0U;
                    if (it->second.isEmpty()) {
                        _terrainSet->tileMasks.erase(it);
                    }
                }
            }
            if (onMasksChanged) {
                onMasksChanged();
            }
            update();
            return;
        }

        if (_activeTerrainId == 0U || static_cast<size_t>(_activeTerrainId) > _terrainSet->terrains.size()) {
            return;
        }

        vchar64::TerrainTileMask& mask = _terrainSet->tileMasks[key];
        if (_terrainSet->matchType == vchar64::TerrainMatchType::kEdge4) {
            if (mask.baseTerrain != _activeTerrainId) {
                mask.baseTerrain = _activeTerrainId;
                mask.sides = { 0U, 0U, 0U, 0U };
            }
            // Clicking near an edge toggles that NESW side; clicking the center keeps/sets the isolated (0000) tile.
            if (rel_y < 0.28) {
                mask.sides[0] = (mask.sides[0] == 0U) ? _activeTerrainId : 0U;
            } else if (rel_x > 0.72) {
                mask.sides[1] = (mask.sides[1] == 0U) ? _activeTerrainId : 0U;
            } else if (rel_y > 0.72) {
                mask.sides[2] = (mask.sides[2] == 0U) ? _activeTerrainId : 0U;
            } else if (rel_x < 0.28) {
                mask.sides[3] = (mask.sides[3] == 0U) ? _activeTerrainId : 0U;
            }
        } else {
            const size_t corner = (rel_y < 0.5 ? 0U : 2U) + (rel_x < 0.5 ? 0U : 1U);
            mask.sides[corner] = (mask.sides[corner] == _activeTerrainId) ? 0U : _activeTerrainId;
            if (mask.isEmpty()) {
                _terrainSet->tileMasks.erase(key);
            }
        }

        if (onMasksChanged) {
            onMasksChanged();
        }
        update();
    }

private:
    static constexpr int kColumns = 8;

    void rebuildTileImages()
    {
        _maxTiles = std::max(1, _state.maxTiles());
        const State::TileProperties props = _state.getTileProperties();
        const int tw = std::max(1, props.size.width());
        const int th = std::max(1, props.size.height());
        _cellPx = std::clamp(std::max(tw, th) * 16 + 16, 40, 72);

        _tileImages.clear();
        _tileImages.reserve(static_cast<size_t>(_maxTiles));
        for (int i = 0; i < _maxTiles; ++i) {
            QImage img(tw * 8, th * 8, QImage::Format_ARGB32);
            img.fill(Qt::black);
            DocumentImageRenderer::drawTileToImage(_state, img, 0, 0, i, tw, th, false, -1, -1);
            _tileImages.push_back(std::move(img));
        }
        setMinimumSize(sizeHint());
    }

    const State& _state;
    std::vector<QImage> _tileImages;
    int _maxTiles = 1;
    int _cellPx = 48;
    vchar64::TerrainSet* _terrainSet = nullptr;
    uint8_t _activeTerrainId = 1U;
    int _hoverTile = -1;
    int _hoverZone = -1;
};

TerrainEditorDialog::TerrainEditorDialog(const State& state, QWidget* parent)
    : QDialog(parent)
    , _state(state)
    , _workingSets(state.terrainSets())
{
    setWindowTitle(tr("Edit Terrain Sets (Autotiling)"));
    resize(820, 560);

    auto* const main_layout = new QVBoxLayout(this);
    auto* const content_row = new QHBoxLayout();

    auto* const left_col = new QVBoxLayout();
    left_col->addWidget(new QLabel(tr("<b>Terrain Sets</b>"), this));
    _setList = new QListWidget(this);
    _setList->setMaximumWidth(230);
    left_col->addWidget(_setList, 1);

    auto* const set_btn_row = new QHBoxLayout();
    auto* const add_edge_btn = new QPushButton(tr("+ Edge 4-bit"), this);
    auto* const add_corner_btn = new QPushButton(tr("+ Corner 4-bit"), this);
    auto* const del_set_btn = new QPushButton(tr("Remove"), this);
    set_btn_row->addWidget(add_edge_btn);
    set_btn_row->addWidget(add_corner_btn);
    set_btn_row->addWidget(del_set_btn);
    left_col->addLayout(set_btn_row);

    auto* const empty_row = new QHBoxLayout();
    empty_row->addWidget(new QLabel(tr("Erase Tile:"), this));
    _emptyTileSpin = new QSpinBox(this);
    _emptyTileSpin->setRange(0, std::max(0, state.maxTiles() - 1));
    empty_row->addWidget(_emptyTileSpin);
    left_col->addLayout(empty_row);

    left_col->addWidget(new QLabel(tr("<b>Terrains in Set</b>"), this));
    _terrainList = new QListWidget(this);
    _terrainList->setMaximumWidth(230);
    left_col->addWidget(_terrainList, 1);

    auto* const terrain_btn_row = new QHBoxLayout();
    auto* const add_terrain_btn = new QPushButton(tr("+ Terrain"), this);
    auto* const color_terrain_btn = new QPushButton(tr("Color"), this);
    auto* const del_terrain_btn = new QPushButton(tr("Remove"), this);
    terrain_btn_row->addWidget(add_terrain_btn);
    terrain_btn_row->addWidget(color_terrain_btn);
    terrain_btn_row->addWidget(del_terrain_btn);
    left_col->addLayout(terrain_btn_row);

    content_row->addLayout(left_col);

    auto* const right_col = new QVBoxLayout();
    auto* const instructions = new QLabel(
        tr("<b>Tag Tiles:</b> Left-click a tile's N/E/S/W edges (or center for isolated tile) "
           "in Edge mode, or NW/NE/SW/SE quadrants in Corner mode. Right-click clears."),
        this);
    instructions->setWordWrap(true);
    right_col->addWidget(instructions);

    auto* const scroll_area = new QScrollArea(this);
    scroll_area->setWidgetResizable(false);
    _canvas = new TerrainTilesetCanvas(state, scroll_area);
    _canvas->onMasksChanged = [this]() { updateCoverageLabel(); };
    scroll_area->setWidget(_canvas);
    right_col->addWidget(scroll_area, 1);

    _coverageLabel = new QLabel(this);
    right_col->addWidget(_coverageLabel);
    content_row->addLayout(right_col, 1);

    main_layout->addLayout(content_row, 1);

    auto* const buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
        this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    main_layout->addWidget(buttons);

    const auto add_set = [this](vchar64::TerrainMatchType match_type) {
        if (_workingSets.size() >= static_cast<size_t>(vchar64::TerrainSet::kMaxTerrainSets)) {
            return;
        }
        vchar64::TerrainSet new_set;
        new_set.matchType = match_type;
        new_set.name = (match_type == vchar64::TerrainMatchType::kEdge4)
            ? tr("Edge Set %1").arg(_workingSets.size() + 1)
            : tr("Corner Set %1").arg(_workingSets.size() + 1);
        new_set.terrains.push_back(vchar64::TerrainEntry {
            tr("Terrain 1"),
            vchar64::TerrainSet::defaultTerrainColor(1),
        });
        _workingSets.push_back(std::move(new_set));
        rebuildSetList(static_cast<int>(_workingSets.size()) - 1);
    };

    connect(add_edge_btn, &QPushButton::clicked, this, [add_set]() {
        add_set(vchar64::TerrainMatchType::kEdge4);
    });
    connect(add_corner_btn, &QPushButton::clicked, this, [add_set]() {
        add_set(vchar64::TerrainMatchType::kCorner4);
    });
    connect(del_set_btn, &QPushButton::clicked, this, [this]() {
        const int row = _setList->currentRow();
        if (row < 0 || static_cast<size_t>(row) >= _workingSets.size()) {
            return;
        }
        _workingSets.erase(_workingSets.begin() + row);
        rebuildSetList(std::min(row, static_cast<int>(_workingSets.size()) - 1));
    });
    connect(_setList, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) {
        vchar64::TerrainSet* const set = currentSet();
        if (set == nullptr) {
            return;
        }
        bool ok = false;
        const QString renamed = QInputDialog::getText(
            this, tr("Rename Terrain Set"), tr("Name:"), QLineEdit::Normal, set->name, &ok);
        if (ok && !renamed.trimmed().isEmpty()) {
            set->name = vchar64::TerrainSet::sanitizeName(renamed);
            rebuildSetList(_setList->currentRow());
        }
    });
    connect(_setList, &QListWidget::currentRowChanged, this, [this](int) {
        rebuildTerrainList(0);
    });
    connect(_emptyTileSpin, &QSpinBox::valueChanged, this, [this](int val) {
        if (vchar64::TerrainSet* const set = currentSet()) {
            set->emptyTile = static_cast<uint16_t>(std::max(0, val));
        }
    });

    connect(add_terrain_btn, &QPushButton::clicked, this, [this]() {
        vchar64::TerrainSet* const set = currentSet();
        if (set == nullptr
            || set->terrains.size() >= static_cast<size_t>(vchar64::TerrainSet::kMaxTerrainsPerSet)) {
            return;
        }
        const int next_id = static_cast<int>(set->terrains.size()) + 1;
        set->terrains.push_back(vchar64::TerrainEntry {
            tr("Terrain %1").arg(next_id),
            vchar64::TerrainSet::defaultTerrainColor(next_id),
        });
        rebuildTerrainList(next_id - 1);
    });
    connect(color_terrain_btn, &QPushButton::clicked, this, [this]() {
        vchar64::TerrainSet* const set = currentSet();
        const int row = _terrainList->currentRow();
        if (set == nullptr || row < 0 || static_cast<size_t>(row) >= set->terrains.size()) {
            return;
        }
        const QColor picked = QColorDialog::getColor(
            set->terrains[static_cast<size_t>(row)].color,
            this,
            tr("Terrain Color"));
        if (picked.isValid()) {
            set->terrains[static_cast<size_t>(row)].color = picked;
            rebuildTerrainList(row);
        }
    });
    connect(del_terrain_btn, &QPushButton::clicked, this, [this]() {
        vchar64::TerrainSet* const set = currentSet();
        const int row = _terrainList->currentRow();
        if (set == nullptr || row < 0 || static_cast<size_t>(row) >= set->terrains.size()) {
            return;
        }
        const uint8_t removed_id = static_cast<uint8_t>(row + 1);
        set->terrains.erase(set->terrains.begin() + row);
        for (auto it = set->tileMasks.begin(); it != set->tileMasks.end();) {
            vchar64::TerrainTileMask& mask = it->second;
            if (mask.baseTerrain == removed_id) {
                mask.baseTerrain = 0U;
            } else if (mask.baseTerrain > removed_id) {
                --mask.baseTerrain;
            }
            for (uint8_t& side : mask.sides) {
                if (side == removed_id) {
                    side = 0U;
                } else if (side > removed_id) {
                    --side;
                }
            }
            if (mask.isEmpty()) {
                it = set->tileMasks.erase(it);
            } else {
                ++it;
            }
        }
        rebuildTerrainList(std::min(row, static_cast<int>(set->terrains.size()) - 1));
    });
    connect(_terrainList, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) {
        vchar64::TerrainSet* const set = currentSet();
        const int row = _terrainList->currentRow();
        if (set == nullptr || row < 0 || static_cast<size_t>(row) >= set->terrains.size()) {
            return;
        }
        bool ok = false;
        const QString renamed = QInputDialog::getText(
            this,
            tr("Rename Terrain"),
            tr("Name:"),
            QLineEdit::Normal,
            set->terrains[static_cast<size_t>(row)].name,
            &ok);
        if (ok && !renamed.trimmed().isEmpty()) {
            set->terrains[static_cast<size_t>(row)].name = vchar64::TerrainSet::sanitizeName(renamed);
            rebuildTerrainList(row);
        }
    });
    connect(_terrainList, &QListWidget::currentRowChanged, this, [this](int) {
        _canvas->setContext(currentSet(), static_cast<uint8_t>(std::max(0, currentTerrainId())));
        updateCoverageLabel();
    });

    rebuildSetList(_workingSets.empty() ? -1 : 0);
}

void TerrainEditorDialog::rebuildSetList(int select_index)
{
    const QSignalBlocker blocker(_setList);
    _setList->clear();
    for (const vchar64::TerrainSet& set : _workingSets) {
        const QString kind = (set.matchType == vchar64::TerrainMatchType::kEdge4)
            ? tr("Edge")
            : tr("Corner");
        _setList->addItem(QStringLiteral("%1 (%2)").arg(set.name, kind));
    }
    if (select_index >= 0 && select_index < _setList->count()) {
        _setList->setCurrentRow(select_index);
    }
    rebuildTerrainList(0);
}

void TerrainEditorDialog::rebuildTerrainList(int select_terrain_index)
{
    const QSignalBlocker blocker(_terrainList);
    _terrainList->clear();

    vchar64::TerrainSet* const set = currentSet();
    if (set == nullptr) {
        _emptyTileSpin->setEnabled(false);
        _canvas->setContext(nullptr, 0U);
        updateCoverageLabel();
        return;
    }

    _emptyTileSpin->setEnabled(true);
    {
        const QSignalBlocker spin_blocker(_emptyTileSpin);
        _emptyTileSpin->setValue(static_cast<int>(set->emptyTile));
    }

    for (size_t i = 0U; i < set->terrains.size(); ++i) {
        QPixmap swatch(12, 12);
        swatch.fill(set->terrains[i].color);
        auto* const item = new QListWidgetItem(
            QIcon(swatch),
            QStringLiteral("%1: %2").arg(i + 1U).arg(set->terrains[i].name));
        _terrainList->addItem(item);
    }
    if (select_terrain_index >= 0 && select_terrain_index < _terrainList->count()) {
        _terrainList->setCurrentRow(select_terrain_index);
    }

    _canvas->setContext(set, static_cast<uint8_t>(std::max(0, currentTerrainId())));
    updateCoverageLabel();
}

void TerrainEditorDialog::updateCoverageLabel()
{
    const vchar64::TerrainSet* const set = currentSet();
    const int tid = currentTerrainId();
    if (set == nullptr || tid <= 0) {
        _coverageLabel->setText(tr("Add a Terrain Set and Terrain to start tagging tiles."));
        return;
    }
    const int covered = set->coveredPatternCount(static_cast<uint8_t>(tid));
    _coverageLabel->setText(
        tr("Coverage for \"%1\": %2 / 16 patterns tagged (partial sets auto-match nearest neighbor).")
            .arg(set->terrains[static_cast<size_t>(tid - 1)].name)
            .arg(covered));
}

vchar64::TerrainSet* TerrainEditorDialog::currentSet() noexcept
{
    const int row = _setList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _workingSets.size()) {
        return nullptr;
    }
    return &_workingSets[static_cast<size_t>(row)];
}

int TerrainEditorDialog::currentTerrainId() const noexcept
{
    const int row = _terrainList->currentRow();
    return (row >= 0) ? (row + 1) : 0;
}
