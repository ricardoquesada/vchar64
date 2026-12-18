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

#include "terraineditordialog.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

#include <QColor>
#include <QColorDialog>
#include <QDialog>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFont>
#include <QHBoxLayout>
#include <QHash>
#include <QIcon>
#include <QImage>
#include <QInputDialog>
#include <QLabel>
#include <QLatin1String>
#include <QLineEdit>
#include <QListWidget>
#include <QListWidgetItem>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPalette>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QRect>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSize>
#include <QSpinBox>
#include <QString>
#include <QVBoxLayout>
#include <QWidget>

#include "core/documentimagerenderer.h"
#include "state.h"

// Interactive tileset grid widget that displays tile previews with overlaid
// Edge (NESW) or Corner (Wang) terrain masks and handles click-to-tag edits.
class TerrainTilesetCanvas final : public QWidget {
public:
    explicit TerrainTilesetCanvas(const State& state, QWidget* parent = nullptr)
        : QWidget(parent)
        , _state(&state)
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
        return computeCanvasSize();
    }

    void paintEvent(QPaintEvent* event) override
    {
        const QRect exposed = event->rect();
        QPainter painter(this);
        painter.fillRect(exposed, palette().color(QPalette::Base));

        QFont index_font = painter.font();
        index_font.setPixelSize(9);
        index_font.setBold(true);
        painter.setFont(index_font);

        const int total_rows = std::max(1, (_maxTiles + kColumns - 1) / kColumns);
        const int exposed_bottom = exposed.top() + exposed.height();
        const int first_row = (exposed.top() > 4)
            ? std::clamp((exposed.top() - 4) / _cellPixels, 0, total_rows)
            : 0;
        const int end_row = (exposed_bottom > 4)
            ? std::clamp((exposed_bottom - 4 + _cellPixels - 1) / _cellPixels, 0, total_rows)
            : 0;
        const int first_tile = first_row * kColumns;
        const int last_tile = std::min(_maxTiles, end_row * kColumns);

        for (int tile_index = first_tile; tile_index < last_tile; ++tile_index) {
            const int col = tile_index % kColumns;
            const int row = tile_index / kColumns;
            const QRect cell_rect(4 + col * _cellPixels, 4 + row * _cellPixels, _cellPixels - 2, _cellPixels - 2);

            const QImage& thumbnail = thumbnailForTile(tile_index);
            if (!thumbnail.isNull()) {
                painter.drawImage(cell_rect, thumbnail);
            }
            painter.setPen(QColor(110, 110, 110, 160));
            painter.setBrush(Qt::NoBrush);
            painter.drawRect(cell_rect);

            if (_terrainSet != nullptr) {
                const auto it = _terrainSet->tileMasks.find(static_cast<uint16_t>(tile_index));
                if (it != _terrainSet->tileMasks.end()) {
                    const vchar64::TerrainTileMask& mask = it->second;
                    const int cell_width = cell_rect.width();
                    const int cell_height = cell_rect.height();
                    const int band_width = std::max(5, std::min(cell_width, cell_height) / 4);

                    if (_terrainSet->matchType == vchar64::TerrainMatchType::kEdge4) {
                        if (mask.baseTerrain > 0U && static_cast<size_t>(mask.baseTerrain) <= _terrainSet->terrains.size()) {
                            QColor fill_color = _terrainSet->terrains[static_cast<size_t>(mask.baseTerrain - 1U)].color;
                            fill_color.setAlpha(110);
                            const QRect center_dot(
                                cell_rect.center().x() - band_width / 2,
                                cell_rect.center().y() - band_width / 2,
                                band_width,
                                band_width);
                            painter.fillRect(center_dot, fill_color);

                            fill_color.setAlpha(200);
                            if (mask.sides[0] != 0U) { // North edge.
                                painter.fillRect(
                                    QRect(cell_rect.left() + band_width, cell_rect.top(), cell_width - 2 * band_width, band_width),
                                    fill_color);
                            }
                            if (mask.sides[1] != 0U) { // East edge.
                                painter.fillRect(
                                    QRect(cell_rect.right() - band_width + 1, cell_rect.top() + band_width, band_width, cell_height - 2 * band_width),
                                    fill_color);
                            }
                            if (mask.sides[2] != 0U) { // South edge.
                                painter.fillRect(
                                    QRect(cell_rect.left() + band_width, cell_rect.bottom() - band_width + 1, cell_width - 2 * band_width, band_width),
                                    fill_color);
                            }
                            if (mask.sides[3] != 0U) { // West edge.
                                painter.fillRect(
                                    QRect(cell_rect.left(), cell_rect.top() + band_width, band_width, cell_height - 2 * band_width),
                                    fill_color);
                            }
                        }
                    } else {
                        const int half_width = cell_width / 2;
                        const int half_height = cell_height / 2;
                        const std::array<QRect, 4> corner_rects { {
                            QRect(cell_rect.left(), cell_rect.top(), half_width, half_height),
                            QRect(cell_rect.left() + half_width, cell_rect.top(), cell_width - half_width, half_height),
                            QRect(cell_rect.left(), cell_rect.top() + half_height, half_width, cell_height - half_height),
                            QRect(cell_rect.left() + half_width, cell_rect.top() + half_height, cell_width - half_width, cell_height - half_height),
                        } };
                        for (size_t i = 0U; i < 4U; ++i) {
                            const uint8_t terrain_id = mask.sides[i];
                            if (terrain_id > 0U && static_cast<size_t>(terrain_id) <= _terrainSet->terrains.size()) {
                                QColor fill_color = _terrainSet->terrains[static_cast<size_t>(terrain_id - 1U)].color;
                                fill_color.setAlpha(155);
                                painter.fillRect(corner_rects[i], fill_color);
                            }
                        }
                    }
                }

                // Live hover zone highlight so edge/corner targets are obvious before clicking.
                if (tile_index == _hoverTile && _hoverZone >= 0) {
                    const int cell_width = cell_rect.width();
                    const int cell_height = cell_rect.height();
                    const int band_width = std::max(5, std::min(cell_width, cell_height) / 4);
                    QRect zone_rect;
                    if (_terrainSet->matchType == vchar64::TerrainMatchType::kEdge4) {
                        if (_hoverZone == 0) {
                            zone_rect = QRect(cell_rect.left() + band_width, cell_rect.top(), cell_width - 2 * band_width, band_width);
                        } else if (_hoverZone == 1) {
                            zone_rect = QRect(cell_rect.right() - band_width + 1, cell_rect.top() + band_width, band_width, cell_height - 2 * band_width);
                        } else if (_hoverZone == 2) {
                            zone_rect = QRect(cell_rect.left() + band_width, cell_rect.bottom() - band_width + 1, cell_width - 2 * band_width, band_width);
                        } else if (_hoverZone == 3) {
                            zone_rect = QRect(cell_rect.left(), cell_rect.top() + band_width, band_width, cell_height - 2 * band_width);
                        } else {
                            zone_rect = QRect(cell_rect.center().x() - band_width / 2, cell_rect.center().y() - band_width / 2, band_width, band_width);
                        }
                    } else {
                        const int half_width = cell_width / 2;
                        const int half_height = cell_height / 2;
                        const bool is_right_half = (_hoverZone & 1) != 0;
                        const bool is_bottom_half = ((_hoverZone >> 1) & 1) != 0;
                        zone_rect = QRect(
                            cell_rect.left() + (is_right_half ? half_width : 0),
                            cell_rect.top() + (is_bottom_half ? half_height : 0),
                            is_right_half ? (cell_width - half_width) : half_width,
                            is_bottom_half ? (cell_height - half_height) : half_height);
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
            painter.drawText(badge_rect, Qt::AlignCenter, QString::number(tile_index));
        }
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        const int col = (event->pos().x() - 4) / _cellPixels;
        const int row = (event->pos().y() - 4) / _cellPixels;
        int next_tile = -1;
        int next_zone = -1;
        if (col >= 0 && col < kColumns && row >= 0) {
            const int candidate = row * kColumns + col;
            const QRect cell_rect(4 + col * _cellPixels, 4 + row * _cellPixels, _cellPixels - 2, _cellPixels - 2);
            if (candidate >= 0 && candidate < _maxTiles && cell_rect.contains(event->pos())) {
                next_tile = candidate;
                const qreal relative_x = static_cast<qreal>(event->pos().x() - cell_rect.left())
                    / static_cast<qreal>(cell_rect.width());
                const qreal relative_y = static_cast<qreal>(event->pos().y() - cell_rect.top())
                    / static_cast<qreal>(cell_rect.height());
                if (_terrainSet != nullptr && _terrainSet->matchType == vchar64::TerrainMatchType::kEdge4) {
                    if (relative_y < 0.28) {
                        next_zone = 0; // North edge.
                    } else if (relative_x > 0.72) {
                        next_zone = 1; // East edge.
                    } else if (relative_y > 0.72) {
                        next_zone = 2; // South edge.
                    } else if (relative_x < 0.28) {
                        next_zone = 3; // West edge.
                    } else {
                        next_zone = 4; // Center (isolated).
                    }
                } else {
                    next_zone = (relative_y < 0.5 ? 0 : 2) + (relative_x < 0.5 ? 0 : 1);
                }
            }
        }

        if (next_tile != _hoverTile || next_zone != _hoverZone) {
            _hoverTile = next_tile;
            _hoverZone = next_zone;
            if (_hoverTile >= 0) {
                static constexpr std::array<const char*, 5> kEdgeZoneNames = {
                    "North edge",
                    "East edge",
                    "South edge",
                    "West edge",
                    "Center (isolated)",
                };
                static constexpr std::array<const char*, 4> kCornerZoneNames = {
                    "NW corner",
                    "NE corner",
                    "SW corner",
                    "SE corner",
                };
                const char* zone_name = (_terrainSet != nullptr && _terrainSet->matchType == vchar64::TerrainMatchType::kEdge4)
                    ? kEdgeZoneNames[static_cast<size_t>(std::clamp(_hoverZone, 0, 4))]
                    : kCornerZoneNames[static_cast<size_t>(std::clamp(_hoverZone, 0, 3))];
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
        const int col = (event->pos().x() - 4) / _cellPixels;
        const int row = (event->pos().y() - 4) / _cellPixels;
        if (col < 0 || col >= kColumns || row < 0) {
            return;
        }
        const int tile_index = row * kColumns + col;
        if (tile_index < 0 || tile_index >= _maxTiles) {
            return;
        }

        const QRect cell_rect(4 + col * _cellPixels, 4 + row * _cellPixels, _cellPixels - 2, _cellPixels - 2);
        if (!cell_rect.contains(event->pos())) {
            return;
        }

        const qreal relative_x = static_cast<qreal>(event->pos().x() - cell_rect.left())
            / static_cast<qreal>(cell_rect.width());
        const qreal relative_y = static_cast<qreal>(event->pos().y() - cell_rect.top())
            / static_cast<qreal>(cell_rect.height());
        const uint16_t tile_key = static_cast<uint16_t>(tile_index);

        if (event->button() == Qt::RightButton) {
            if (_terrainSet->matchType == vchar64::TerrainMatchType::kEdge4) {
                _terrainSet->tileMasks.erase(tile_key);
            } else {
                const auto it = _terrainSet->tileMasks.find(tile_key);
                if (it != _terrainSet->tileMasks.end()) {
                    const size_t corner = (relative_y < 0.5 ? 0U : 2U) + (relative_x < 0.5 ? 0U : 1U);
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

        vchar64::TerrainTileMask& mask = _terrainSet->tileMasks[tile_key];
        if (_terrainSet->matchType == vchar64::TerrainMatchType::kEdge4) {
            if (mask.baseTerrain != _activeTerrainId) {
                mask.baseTerrain = _activeTerrainId;
                mask.sides = { 0U, 0U, 0U, 0U };
            }
            // Clicking near an edge toggles that NESW side; clicking the center keeps/sets the isolated (0000) tile.
            if (relative_y < 0.28) {
                mask.sides[0] = (mask.sides[0] == 0U) ? _activeTerrainId : 0U;
            } else if (relative_x > 0.72) {
                mask.sides[1] = (mask.sides[1] == 0U) ? _activeTerrainId : 0U;
            } else if (relative_y > 0.72) {
                mask.sides[2] = (mask.sides[2] == 0U) ? _activeTerrainId : 0U;
            } else if (relative_x < 0.28) {
                mask.sides[3] = (mask.sides[3] == 0U) ? _activeTerrainId : 0U;
            }
        } else {
            const size_t corner = (relative_y < 0.5 ? 0U : 2U) + (relative_x < 0.5 ? 0U : 1U);
            mask.sides[corner] = (mask.sides[corner] == _activeTerrainId) ? 0U : _activeTerrainId;
            if (mask.isEmpty()) {
                _terrainSet->tileMasks.erase(tile_key);
            }
        }

        if (onMasksChanged) {
            onMasksChanged();
        }
        update();
    }

private:
    static constexpr int kColumns = 8;
    static constexpr int kMaxCachedThumbnails = 256;

    [[nodiscard]] QSize computeCanvasSize() const noexcept
    {
        const int rows = std::max(1, (_maxTiles + kColumns - 1) / kColumns);
        return QSize(kColumns * _cellPixels + 8, rows * _cellPixels + 8);
    }

    void rebuildTileImages()
    {
        if (_state.isNull()) {
            return;
        }
        _maxTiles = std::max(1, _state->maxTiles());
        const State::TileProperties tile_properties = _state->getTileProperties();
        _tileWidth = std::max(1, tile_properties.size.width());
        _tileHeight = std::max(1, tile_properties.size.height());
        _cellPixels = std::clamp(std::max(_tileWidth, _tileHeight) * 16 + 16, 40, 72);

        _tileThumbnailCache.clear();
        _tileScratchBuffer = QImage { };
        setMinimumSize(computeCanvasSize());
    }

    // Lazily rasterizes `tile_index` into a bounded thumbnail cache sized to the
    // canvas cell so large tilesets (for example, 4096 x 32x32) never allocate
    // gigabytes of eager full-resolution tile images.
    [[nodiscard]] const QImage& thumbnailForTile(int tile_index)
    {
        const auto cached = _tileThumbnailCache.constFind(tile_index);
        if (cached != _tileThumbnailCache.constEnd()) {
            return cached.value();
        }

        if (_tileThumbnailCache.size() >= kMaxCachedThumbnails) {
            _tileThumbnailCache.clear();
        }

        const int tile_pixel_width = _tileWidth * 8;
        const int tile_pixel_height = _tileHeight * 8;
        if (_tileScratchBuffer.width() != tile_pixel_width
            || _tileScratchBuffer.height() != tile_pixel_height
            || _tileScratchBuffer.format() != QImage::Format_ARGB32) {
            _tileScratchBuffer = QImage(tile_pixel_width, tile_pixel_height, QImage::Format_ARGB32);
        }

        QImage thumbnail;
        if (!_state.isNull() && !_tileScratchBuffer.isNull()) {
            _tileScratchBuffer.fill(Qt::black);
            DocumentImageRenderer::drawTileToImage(
                *_state,
                _tileScratchBuffer,
                0,
                0,
                tile_index,
                _tileWidth,
                _tileHeight,
                false,
                -1,
                -1);
            const int thumb_side = std::max(1, _cellPixels - 2);
            thumbnail = _tileScratchBuffer.scaled(
                thumb_side,
                thumb_side,
                Qt::IgnoreAspectRatio,
                Qt::FastTransformation);
        }
        return _tileThumbnailCache.insert(tile_index, std::move(thumbnail)).value();
    }

    QPointer<const State> _state;
    QHash<int, QImage> _tileThumbnailCache;
    QImage _tileScratchBuffer;
    int _maxTiles = 1;
    int _tileWidth = 1;
    int _tileHeight = 1;
    int _cellPixels = 48;
    vchar64::TerrainSet* _terrainSet = nullptr;
    uint8_t _activeTerrainId = 1U;
    int _hoverTile = -1;
    int _hoverZone = -1;
};

TerrainEditorDialog::TerrainEditorDialog(const State& state, QWidget* parent)
    : QDialog(parent)
    , _workingSets(state.terrainSets())
{
    setWindowTitle(tr("Edit Terrain Sets (Autotiling)"));
    resize(820, 560);

    auto* const main_layout = new QVBoxLayout(this);
    auto* const content_row = new QHBoxLayout();

    auto* const left_column = new QVBoxLayout();
    left_column->addWidget(new QLabel(tr("<b>Terrain Sets</b>"), this));
    _setList = new QListWidget(this);
    _setList->setMaximumWidth(230);
    left_column->addWidget(_setList, 1);

    auto* const set_button_row = new QHBoxLayout();
    auto* const add_edge_button = new QPushButton(tr("+ Edge 4-bit"), this);
    auto* const add_corner_button = new QPushButton(tr("+ Corner 4-bit"), this);
    auto* const remove_set_button = new QPushButton(tr("Remove"), this);
    set_button_row->addWidget(add_edge_button);
    set_button_row->addWidget(add_corner_button);
    set_button_row->addWidget(remove_set_button);
    left_column->addLayout(set_button_row);

    auto* const empty_row = new QHBoxLayout();
    empty_row->addWidget(new QLabel(tr("Erase Tile:"), this));
    _emptyTileSpin = new QSpinBox(this);
    _emptyTileSpin->setRange(0, std::max(0, state.maxTiles() - 1));
    empty_row->addWidget(_emptyTileSpin);
    left_column->addLayout(empty_row);

    left_column->addWidget(new QLabel(tr("<b>Terrains in Set</b>"), this));
    _terrainList = new QListWidget(this);
    _terrainList->setMaximumWidth(230);
    left_column->addWidget(_terrainList, 1);

    auto* const terrain_button_row = new QHBoxLayout();
    auto* const add_terrain_button = new QPushButton(tr("+ Terrain"), this);
    auto* const color_terrain_button = new QPushButton(tr("Color"), this);
    auto* const remove_terrain_button = new QPushButton(tr("Remove"), this);
    terrain_button_row->addWidget(add_terrain_button);
    terrain_button_row->addWidget(color_terrain_button);
    terrain_button_row->addWidget(remove_terrain_button);
    left_column->addLayout(terrain_button_row);

    content_row->addLayout(left_column);

    auto* const right_column = new QVBoxLayout();
    auto* const instructions = new QLabel(
        tr("<b>Tag Tiles:</b> Left-click a tile's N/E/S/W edges (or center for isolated tile) "
           "in Edge mode, or NW/NE/SW/SE quadrants in Corner mode. Right-click clears."),
        this);
    instructions->setWordWrap(true);
    right_column->addWidget(instructions);

    auto* const scroll_area = new QScrollArea(this);
    scroll_area->setWidgetResizable(false);
    _canvas = new TerrainTilesetCanvas(state, scroll_area);
    _canvas->onMasksChanged = [this]() { updateCoverageLabel(); };
    scroll_area->setWidget(_canvas);
    right_column->addWidget(scroll_area, 1);

    _coverageLabel = new QLabel(this);
    right_column->addWidget(_coverageLabel);
    content_row->addLayout(right_column, 1);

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

    connect(add_edge_button, &QPushButton::clicked, this, [add_set]() {
        add_set(vchar64::TerrainMatchType::kEdge4);
    });
    connect(add_corner_button, &QPushButton::clicked, this, [add_set]() {
        add_set(vchar64::TerrainMatchType::kCorner4);
    });
    connect(remove_set_button, &QPushButton::clicked, this, [this]() {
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
        bool accepted = false;
        const QString renamed = QInputDialog::getText(
            this, tr("Rename Terrain Set"), tr("Name:"), QLineEdit::Normal, set->name, &accepted);
        if (accepted && !renamed.trimmed().isEmpty()) {
            set->name = vchar64::TerrainSet::sanitizeName(renamed);
            rebuildSetList(_setList->currentRow());
        }
    });
    connect(_setList, &QListWidget::currentRowChanged, this, [this](int) {
        rebuildTerrainList(0);
    });
    connect(_emptyTileSpin, &QSpinBox::valueChanged, this, [this](int empty_tile_index) {
        if (vchar64::TerrainSet* const set = currentSet()) {
            set->emptyTile = static_cast<uint16_t>(std::max(0, empty_tile_index));
        }
    });

    connect(add_terrain_button, &QPushButton::clicked, this, [this]() {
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
    connect(color_terrain_button, &QPushButton::clicked, this, [this]() {
        vchar64::TerrainSet* const set = currentSet();
        const int row = _terrainList->currentRow();
        if (set == nullptr || row < 0 || static_cast<size_t>(row) >= set->terrains.size()) {
            return;
        }
        const QColor picked_color = QColorDialog::getColor(
            set->terrains[static_cast<size_t>(row)].color,
            this,
            tr("Terrain Color"));
        if (picked_color.isValid()) {
            set->terrains[static_cast<size_t>(row)].color = picked_color;
            rebuildTerrainList(row);
        }
    });
    connect(remove_terrain_button, &QPushButton::clicked, this, [this]() {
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
        bool accepted = false;
        const QString renamed = QInputDialog::getText(
            this,
            tr("Rename Terrain"),
            tr("Name:"),
            QLineEdit::Normal,
            set->terrains[static_cast<size_t>(row)].name,
            &accepted);
        if (accepted && !renamed.trimmed().isEmpty()) {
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
    const int terrain_id = currentTerrainId();
    if (set == nullptr || terrain_id <= 0) {
        _coverageLabel->setText(tr("Add a Terrain Set and Terrain to start tagging tiles."));
        return;
    }
    const int covered_patterns = set->coveredPatternCount(static_cast<uint8_t>(terrain_id));
    _coverageLabel->setText(
        tr("Coverage for \"%1\": %2 / 16 patterns tagged (partial sets auto-match nearest neighbor).")
            .arg(set->terrains[static_cast<size_t>(terrain_id - 1)].name)
            .arg(covered_patterns));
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
