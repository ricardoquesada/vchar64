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

#include "fontkerningdialog.h"
#include "ui_fontkerningdialog.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <numeric>
#include <utility>
#include <vector>

#include <QAbstractItemView>
#include <QChar>
#include <QCheckBox>
#include <QComboBox>
#include <QHeaderView>
#include <QItemSelection>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLatin1Char>
#include <QLineEdit>
#include <QList>
#include <QModelIndex>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSize>
#include <QSpinBox>
#include <QSplitter>
#include <QString>
#include <QStringList>
#include <QTableView>
#include <QVariant>
#include <Qt>
#include <QtGlobal>

#include "core/fontkerning.h"
#include "kerningpreviewwidget.h"
#include "state.h"

namespace {

constexpr int kCharPixelDimension = 8;
constexpr int kMaxDefaultCustomSampleChars = 12;
constexpr int kMinDeltaSpinMin = 1;
constexpr int kMinDeltaSpinMax = 16;
constexpr int kTileColumnWidthPx = 62;
constexpr int kCharColumnWidthPx = 68;
constexpr int kMarginColumnWidthPx = 116;
constexpr int kPairSideColumnWidthPx = 112;
constexpr int kSplitterLeftWidth = 380;
constexpr int kSplitterRightWidth = 480;
constexpr int kTileComboMinContentsLength = 10;

// Returns true when code_point is a valid non-zero Unicode scalar value.
[[nodiscard]] constexpr bool IsValidUnicodeScalar(char32_t code_point) noexcept
{
    return (code_point != 0U)
        && (code_point <= 0x10FFFFU)
        && !(code_point >= 0xD800U && code_point <= 0xDFFFU);
}

// Converts ASCII uppercase letters to lowercase for allocation-free matching.
[[nodiscard]] constexpr char32_t FoldAsciiLower(char32_t code_point) noexcept
{
    if (code_point >= U'A' && code_point <= U'Z') {
        return code_point + (U'a' - U'A');
    }
    return code_point;
}

// Splits text on Unicode whitespace into non-empty tokens without regex overhead.
[[nodiscard]] QStringList SplitWhitespaceTokens(const QString& text)
{
    QStringList tokens;
    qsizetype index = 0;
    const qsizetype length = text.size();
    while (index < length) {
        while (index < length && text.at(index).isSpace()) {
            ++index;
        }
        const qsizetype token_start = index;
        while (index < length && !text.at(index).isSpace()) {
            ++index;
        }
        if (index > token_start) {
            tokens.append(text.mid(token_start, index - token_start));
        }
    }
    return tokens;
}

// Formats an optional Unicode code point for table cells and tooltips.
[[nodiscard]] QString FormatGlyphCharDisplay(char32_t code_point)
{
    if (!IsValidUnicodeScalar(code_point)) {
        return QString();
    }
    if (code_point == U' ') {
        return GlyphMetricsTableModel::tr("Space");
    }
    if (code_point < 0x20U || (code_point >= 0x7FU && code_point <= 0x9FU)) {
        return QStringLiteral("U+%1")
            .arg(static_cast<uint>(code_point), 4, 16, QLatin1Char('0'))
            .toUpper();
    }
    return QString::fromUcs4(&code_point, 1);
}

// Formats a tile index and optional character label (for example, "#1 ('A')").
[[nodiscard]] QString FormatTileLabel(int tile_index, char32_t code_point)
{
    if (!IsValidUnicodeScalar(code_point)) {
        return QStringLiteral("#%1").arg(tile_index);
    }
    if (code_point == U' ') {
        return QStringLiteral("#%1 (%2)")
            .arg(tile_index)
            .arg(GlyphMetricsTableModel::tr("Space"));
    }
    if (code_point < 0x20U || (code_point >= 0x7FU && code_point <= 0x9FU)) {
        return QStringLiteral("#%1 (U+%2)")
            .arg(tile_index)
            .arg(static_cast<uint>(code_point), 4, 16, QLatin1Char('0'))
            .toUpper();
    }
    return QStringLiteral("#%1 ('%2')")
        .arg(tile_index)
        .arg(QString::fromUcs4(&code_point, 1));
}

// Returns true when tile_index or its formatted code_point matches token.
[[nodiscard]] bool TileMatchesFilterToken(int tile_index, char32_t code_point, const QString& token)
{
    const QString index_text = QStringLiteral("#%1").arg(tile_index);
    if (index_text.contains(token, Qt::CaseInsensitive)) {
        return true;
    }
    if (!IsValidUnicodeScalar(code_point)) {
        return false;
    }
    if (code_point == U' ') {
        // Avoid matching single letters like "a", "e", "s", "p", "c" inside "Space".
        if (token.size() < 2) {
            return false;
        }
        return QStringLiteral("Space").contains(token, Qt::CaseInsensitive)
            || GlyphMetricsTableModel::tr("Space").contains(token, Qt::CaseInsensitive);
    }
    const QString char_display = FormatGlyphCharDisplay(code_point);
    return char_display.contains(token, Qt::CaseInsensitive);
}

// Returns true when table labels ascii_upper or its ASCII lowercase equivalent.
[[nodiscard]] bool HasAsciiLetterCaseFolded(
    const vchar64::FontKerningTable& table,
    char32_t ascii_upper) noexcept
{
    if (table.findTileForCodePoint(ascii_upper) >= 0) {
        return true;
    }
    const char32_t lower = FoldAsciiLower(ascii_upper);
    return (lower != ascii_upper) && (table.findTileForCodePoint(lower) >= 0);
}

// Picks a default preview string guaranteed to contain glyphs present in state.
[[nodiscard]] QString BuildSmartDefaultSampleText(
    const State& state,
    const vchar64::FontKerningTable& table)
{
    bool has_any_labels = false;
    if (table.enabled) {
        for (const vchar64::GlyphSpacingMetric& glyph : table.glyphs) {
            if (IsValidUnicodeScalar(glyph.codePoint)) {
                has_any_labels = true;
                break;
            }
        }
    }

    if (has_any_labels) {
        if (HasAsciiLetterCaseFolded(table, U'A') || HasAsciiLetterCaseFolded(table, U'V')) {
            if (table.findTileForCodePoint(U'o') >= 0) {
                return QStringLiteral("AVATAR To WAVE!");
            }
            if (table.findTileForCodePoint(U'!') >= 0) {
                return QStringLiteral("AVATAR WAVE!");
            }
            return QStringLiteral("AVATAR WAVE");
        }

        QString fallback;
        int collected = 0;
        for (const vchar64::GlyphSpacingMetric& glyph : table.glyphs) {
            if (!IsValidUnicodeScalar(glyph.codePoint)) {
                continue;
            }
            fallback.append(QString::fromUcs4(&glyph.codePoint, 1));
            ++collected;
            if (collected >= kMaxDefaultCustomSampleChars) {
                break;
            }
        }
        return fallback;
    }

    if (state.maxTiles() > 33) {
        return QStringLiteral("AVATAR WAVE!");
    }
    return QStringLiteral("AVATAR WAVE");
}

// Selects an initial integer zoom factor (1x..4x) suited to tile_pixel_height.
[[nodiscard]] int ChooseInitialPreviewZoom(int tile_pixel_height) noexcept
{
    if (tile_pixel_height <= 16) {
        return 3;
    }
    if (tile_pixel_height <= 32) {
        return 2;
    }
    return 1;
}

// Maps the Grid combo box index onto vchar64::FontKerningGridAlignment.
[[nodiscard]] vchar64::FontKerningGridAlignment GridAlignmentForIndex(int index) noexcept
{
    switch (index) {
    case 1:
        return vchar64::FontKerningGridAlignment::kEightPxBitmap;
    case 2:
        return vchar64::FontKerningGridAlignment::kEightPxCharCell;
    default:
        return vchar64::FontKerningGridAlignment::kPixel;
    }
}

// Merges freshly computed optical kerning for `[0, active_tiles)` with
// preserved inactive-bank tail glyphs, tail labels, and tail pairs while
// budgeting optical pairs against `kMaxPairs` so `normalize()` never drops
// preserved tail pairs on overflow.
void MergeOpticalKerningWithTail(
    vchar64::FontKerningTable& target,
    int active_tiles,
    int total_tiles,
    int max_tile_width_px,
    const std::vector<vchar64::GlyphSpacingMetric>& tail_glyphs,
    const std::vector<char32_t>& preserved_labels,
    std::vector<vchar64::KerningPair> tail_pairs,
    bool& pair_count_truncated)
{
    if (target.enabled && total_tiles > active_tiles) {
        const uint16_t default_advance = static_cast<uint16_t>(
            std::clamp(max_tile_width_px, 0, vchar64::FontKerningTable::kMaxAdvancePx));
        if (target.glyphs.size() < static_cast<size_t>(total_tiles)) {
            target.glyphs.resize(
                static_cast<size_t>(total_tiles),
                vchar64::GlyphSpacingMetric { 0, default_advance, 0U });
        }

        const size_t active_limit = static_cast<size_t>(std::max(0, active_tiles));
        const size_t total_limit = static_cast<size_t>(std::max(0, total_tiles));
        if (!tail_glyphs.empty()) {
            const size_t copy_count = std::min(tail_glyphs.size(), total_limit - active_limit);
            for (size_t offset = 0U; offset < copy_count; ++offset) {
                target.glyphs[active_limit + offset] = tail_glyphs[offset];
            }
        } else if (preserved_labels.size() > active_limit) {
            const size_t label_end = std::min(preserved_labels.size(), total_limit);
            for (size_t tile_index = active_limit; tile_index < label_end; ++tile_index) {
                target.glyphs[tile_index].codePoint = preserved_labels[tile_index];
            }
        }

        constexpr size_t kMaxPairs = static_cast<size_t>(vchar64::FontKerningTable::kMaxPairs);
        if (tail_pairs.size() > kMaxPairs) {
            tail_pairs.resize(kMaxPairs);
            pair_count_truncated = true;
        }
        const size_t optical_budget = kMaxPairs - tail_pairs.size();
        if (target.pairs.size() > optical_budget) {
            std::sort(
                target.pairs.begin(),
                target.pairs.end(),
                [](const vchar64::KerningPair& lhs, const vchar64::KerningPair& rhs) noexcept {
                    const int abs_lhs = std::abs(static_cast<int>(lhs.deltaPx));
                    const int abs_rhs = std::abs(static_cast<int>(rhs.deltaPx));
                    if (abs_lhs != abs_rhs) {
                        return abs_lhs > abs_rhs;
                    }
                    if (lhs.leftTile != rhs.leftTile) {
                        return lhs.leftTile < rhs.leftTile;
                    }
                    return lhs.rightTile < rhs.rightTile;
                });
            target.pairs.resize(optical_budget);
            pair_count_truncated = true;
        }
        target.pairs.insert(target.pairs.end(), tail_pairs.begin(), tail_pairs.end());
    }

    target.normalize(total_tiles, max_tile_width_px);
}

} // namespace

// ============================================================================
// GlyphMetricsTableModel
// ============================================================================

GlyphMetricsTableModel::GlyphMetricsTableModel(vchar64::FontKerningTable* table, QObject* parent)
    : QAbstractTableModel(parent)
    , _table(table)
{
}

int GlyphMetricsTableModel::rowCount(const QModelIndex& parent) const
{
    if (parent.isValid() || _table == nullptr || !_table->enabled) {
        return 0;
    }
    return static_cast<int>(_table->glyphs.size());
}

int GlyphMetricsTableModel::columnCount(const QModelIndex& parent) const
{
    if (parent.isValid()) {
        return 0;
    }
    return kColumnCount;
}

QVariant GlyphMetricsTableModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || _table == nullptr || !_table->enabled) {
        return QVariant();
    }

    const int row = index.row();
    if (row < 0 || static_cast<size_t>(row) >= _table->glyphs.size()) {
        return QVariant();
    }

    const vchar64::GlyphSpacingMetric& glyph = _table->glyphs[static_cast<size_t>(row)];

    if (role == Qt::DisplayRole) {
        switch (index.column()) {
        case kColTile:
            return row;
        case kColChar:
            return FormatGlyphCharDisplay(glyph.codePoint);
        case kColLeftMargin:
            return static_cast<int>(glyph.leftMargin);
        case kColAdvance:
            return static_cast<int>(glyph.advanceWidth);
        default:
            return QVariant();
        }
    }

    if (role == Qt::EditRole) {
        switch (index.column()) {
        case kColChar:
            return IsValidUnicodeScalar(glyph.codePoint)
                ? QString::fromUcs4(&glyph.codePoint, 1)
                : QString();
        case kColLeftMargin:
            return static_cast<int>(glyph.leftMargin);
        case kColAdvance:
            return static_cast<int>(glyph.advanceWidth);
        default:
            return QVariant();
        }
    }

    if (role == Qt::TextAlignmentRole) {
        if (index.column() == kColChar) {
            return static_cast<int>(Qt::AlignCenter);
        }
        return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
    }

    if (role == Qt::ToolTipRole && index.column() == kColChar && IsValidUnicodeScalar(glyph.codePoint)) {
        return QStringLiteral("U+%1")
            .arg(static_cast<uint>(glyph.codePoint), 4, 16, QLatin1Char('0'))
            .toUpper();
    }

    return QVariant();
}

QVariant GlyphMetricsTableModel::headerData(
    int section,
    Qt::Orientation orientation,
    int role) const
{
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole) {
        return QVariant();
    }

    switch (section) {
    case kColTile:
        return tr("Tile #");
    case kColChar:
        return tr("Char");
    case kColLeftMargin:
        return tr("Left Margin (px)");
    case kColAdvance:
        return tr("Advance (px)");
    default:
        return QVariant();
    }
}

Qt::ItemFlags GlyphMetricsTableModel::flags(const QModelIndex& index) const
{
    if (!index.isValid()) {
        return Qt::NoItemFlags;
    }
    Qt::ItemFlags item_flags = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
    if (index.column() != kColTile) {
        item_flags |= Qt::ItemIsEditable;
    }
    return item_flags;
}

bool GlyphMetricsTableModel::setData(const QModelIndex& index, const QVariant& value, int role)
{
    if (role != Qt::EditRole || !index.isValid() || _table == nullptr || !_table->enabled) {
        return false;
    }

    const int row = index.row();
    if (row < 0 || static_cast<size_t>(row) >= _table->glyphs.size()) {
        return false;
    }

    vchar64::GlyphSpacingMetric& glyph = _table->glyphs[static_cast<size_t>(row)];

    if (index.column() == kColChar) {
        const QString raw_text = value.toString();
        char32_t next_code_point = 0U;
        if (!raw_text.isEmpty()) {
            const QList<uint> scalars = raw_text.toUcs4();
            if (scalars.isEmpty()) {
                return false;
            }
            const char32_t candidate = static_cast<char32_t>(scalars.first());
            if (!IsValidUnicodeScalar(candidate)) {
                return false;
            }
            next_code_point = candidate;
        }
        if (glyph.codePoint == next_code_point) {
            return false;
        }
        glyph.codePoint = next_code_point;
        emit dataChanged(index, index, { Qt::DisplayRole, Qt::EditRole, Qt::ToolTipRole });
        emit glyphLabelChanged(row);
        emit metricsEdited();
        return true;
    }

    if (index.column() == kColLeftMargin) {
        bool ok = false;
        const int parsed = value.toInt(&ok);
        if (!ok) {
            return false;
        }
        const int16_t clamped = static_cast<int16_t>(
            std::clamp(parsed, -vchar64::FontKerningTable::kMaxDeltaPx, vchar64::FontKerningTable::kMaxDeltaPx));
        if (glyph.leftMargin == clamped) {
            return false;
        }
        glyph.leftMargin = clamped;
        emit dataChanged(index, index, { Qt::DisplayRole, Qt::EditRole });
        emit metricsEdited();
        return true;
    }

    if (index.column() == kColAdvance) {
        bool ok = false;
        const int parsed = value.toInt(&ok);
        if (!ok) {
            return false;
        }
        const uint16_t clamped = static_cast<uint16_t>(
            std::clamp(parsed, 0, vchar64::FontKerningTable::kMaxAdvancePx));
        if (glyph.advanceWidth == clamped) {
            return false;
        }
        glyph.advanceWidth = clamped;
        emit dataChanged(index, index, { Qt::DisplayRole, Qt::EditRole });
        emit metricsEdited();
        return true;
    }

    return false;
}

void GlyphMetricsTableModel::reload()
{
    beginResetModel();
    endResetModel();
}

void GlyphMetricsTableModel::detachTable()
{
    beginResetModel();
    _table = nullptr;
    endResetModel();
}

// ============================================================================
// KerningPairsTableModel
// ============================================================================

KerningPairsTableModel::KerningPairsTableModel(vchar64::FontKerningTable* table, QObject* parent)
    : QAbstractTableModel(parent)
    , _table(table)
{
    rebuildVisibleIndices();
}

int KerningPairsTableModel::rowCount(const QModelIndex& parent) const
{
    if (parent.isValid() || _table == nullptr || !_table->enabled) {
        return 0;
    }
    return static_cast<int>(_visiblePairIndices.size());
}

int KerningPairsTableModel::columnCount(const QModelIndex& parent) const
{
    if (parent.isValid()) {
        return 0;
    }
    return kColumnCount;
}

QVariant KerningPairsTableModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || _table == nullptr || !_table->enabled) {
        return QVariant();
    }

    const int row = index.row();
    if (row < 0 || static_cast<size_t>(row) >= _visiblePairIndices.size()) {
        return QVariant();
    }

    const size_t pair_index = _visiblePairIndices[static_cast<size_t>(row)];
    if (pair_index >= _table->pairs.size()) {
        return QVariant();
    }

    const vchar64::KerningPair& pair = _table->pairs[pair_index];
    const auto glyph_code_point = [this](uint16_t tile_index) noexcept -> char32_t {
        if (static_cast<size_t>(tile_index) < _table->glyphs.size()) {
            return _table->glyphs[static_cast<size_t>(tile_index)].codePoint;
        }
        return 0U;
    };

    if (role == Qt::DisplayRole) {
        switch (index.column()) {
        case kColLeft:
            return FormatTileLabel(static_cast<int>(pair.leftTile), glyph_code_point(pair.leftTile));
        case kColRight:
            return FormatTileLabel(static_cast<int>(pair.rightTile), glyph_code_point(pair.rightTile));
        case kColDelta:
            return static_cast<int>(pair.deltaPx);
        default:
            return QVariant();
        }
    }

    if (role == Qt::EditRole && index.column() == kColDelta) {
        return static_cast<int>(pair.deltaPx);
    }

    if (role == Qt::TextAlignmentRole) {
        if (index.column() == kColDelta) {
            return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
        }
        return static_cast<int>(Qt::AlignLeft | Qt::AlignVCenter);
    }

    return QVariant();
}

QVariant KerningPairsTableModel::headerData(
    int section,
    Qt::Orientation orientation,
    int role) const
{
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole) {
        return QVariant();
    }

    switch (section) {
    case kColLeft:
        return tr("Left");
    case kColRight:
        return tr("Right");
    case kColDelta:
        return tr("Delta (px)");
    default:
        return QVariant();
    }
}

Qt::ItemFlags KerningPairsTableModel::flags(const QModelIndex& index) const
{
    if (!index.isValid()) {
        return Qt::NoItemFlags;
    }
    Qt::ItemFlags item_flags = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
    if (index.column() == kColDelta) {
        item_flags |= Qt::ItemIsEditable;
    }
    return item_flags;
}

bool KerningPairsTableModel::setData(const QModelIndex& index, const QVariant& value, int role)
{
    if (role != Qt::EditRole
        || !index.isValid()
        || index.column() != kColDelta
        || _table == nullptr
        || !_table->enabled) {
        return false;
    }

    const int row = index.row();
    if (row < 0 || static_cast<size_t>(row) >= _visiblePairIndices.size()) {
        return false;
    }

    const size_t pair_index = _visiblePairIndices[static_cast<size_t>(row)];
    if (pair_index >= _table->pairs.size()) {
        return false;
    }

    bool ok = false;
    const int parsed = value.toInt(&ok);
    if (!ok) {
        return false;
    }

    const int16_t clamped = static_cast<int16_t>(
        std::clamp(parsed, -vchar64::FontKerningTable::kMaxDeltaPx, vchar64::FontKerningTable::kMaxDeltaPx));
    const uint16_t left_tile = _table->pairs[pair_index].leftTile;
    const uint16_t right_tile = _table->pairs[pair_index].rightTile;

    if (clamped == 0) {
        // Setting delta to 0 deletes the pair from the sparse vector. Reset the model
        // so QTableView never accesses a stale row index after deletion.
        beginResetModel();
        _table->setPairDelta(left_tile, right_tile, 0);
        rebuildVisibleIndices();
        endResetModel();
        emit pairEdited(left_tile, right_tile, 0);
        return true;
    }

    if (_table->pairs[pair_index].deltaPx == clamped) {
        return false;
    }

    _table->pairs[pair_index].deltaPx = clamped;
    emit dataChanged(index, index, { Qt::DisplayRole, Qt::EditRole });
    emit pairEdited(left_tile, right_tile, static_cast<int>(clamped));
    return true;
}

void KerningPairsTableModel::setFilterText(const QString& filter_text)
{
    if (_filterText == filter_text) {
        return;
    }
    beginResetModel();
    _filterText = filter_text;
    rebuildVisibleIndices();
    endResetModel();
}

void KerningPairsTableModel::reload()
{
    beginResetModel();
    rebuildVisibleIndices();
    endResetModel();
}

void KerningPairsTableModel::notifyPairDeltaUpdated(uint16_t left_tile, uint16_t right_tile)
{
    const int row = findRowForPair(left_tile, right_tile);
    if (row < 0) {
        return;
    }
    const QModelIndex delta_index = index(row, kColDelta);
    emit dataChanged(delta_index, delta_index, { Qt::DisplayRole, Qt::EditRole });
}

void KerningPairsTableModel::notifyLabelsChanged()
{
    if (!_filterText.trimmed().isEmpty()) {
        reload();
        return;
    }
    if (!_visiblePairIndices.empty()) {
        emit dataChanged(
            index(0, kColLeft),
            index(static_cast<int>(_visiblePairIndices.size()) - 1, kColRight),
            { Qt::DisplayRole });
    }
}

void KerningPairsTableModel::detachTable()
{
    beginResetModel();
    _table = nullptr;
    _visiblePairIndices.clear();
    endResetModel();
}

bool KerningPairsTableModel::pairAtRow(
    int row,
    uint16_t& left_tile,
    uint16_t& right_tile,
    int16_t& delta_px) const noexcept
{
    if (_table == nullptr
        || !_table->enabled
        || row < 0
        || static_cast<size_t>(row) >= _visiblePairIndices.size()) {
        return false;
    }

    const size_t pair_index = _visiblePairIndices[static_cast<size_t>(row)];
    if (pair_index >= _table->pairs.size()) {
        return false;
    }

    const vchar64::KerningPair& pair = _table->pairs[pair_index];
    left_tile = pair.leftTile;
    right_tile = pair.rightTile;
    delta_px = pair.deltaPx;
    return true;
}

int KerningPairsTableModel::findRowForPair(uint16_t left_tile, uint16_t right_tile) const noexcept
{
    if (_table == nullptr || !_table->enabled || _visiblePairIndices.empty()) {
        return -1;
    }

    // _visiblePairIndices keeps the canonical (leftTile, rightTile) order of
    // _table->pairs, enabling O(log P) lookup on large tables.
    const auto it = std::lower_bound(
        _visiblePairIndices.begin(),
        _visiblePairIndices.end(),
        std::pair<uint16_t, uint16_t>(left_tile, right_tile),
        [this](size_t pair_index, const std::pair<uint16_t, uint16_t>& target) noexcept {
            const vchar64::KerningPair& pair = _table->pairs[pair_index];
            if (pair.leftTile != target.first) {
                return pair.leftTile < target.first;
            }
            return pair.rightTile < target.second;
        });

    if (it == _visiblePairIndices.end()) {
        return -1;
    }

    const vchar64::KerningPair& found = _table->pairs[*it];
    if (found.leftTile != left_tile || found.rightTile != right_tile) {
        return -1;
    }
    return static_cast<int>(it - _visiblePairIndices.begin());
}

void KerningPairsTableModel::rebuildVisibleIndices()
{
    _visiblePairIndices.clear();
    if (_table == nullptr || !_table->enabled || _table->pairs.empty()) {
        return;
    }

    const QString trimmed = _filterText.trimmed();
    if (trimmed.isEmpty()) {
        _visiblePairIndices.resize(_table->pairs.size());
        std::iota(_visiblePairIndices.begin(), _visiblePairIndices.end(), static_cast<size_t>(0U));
        return;
    }

    const size_t glyph_count = _table->glyphs.size();
    const QStringList tokens = SplitWhitespaceTokens(trimmed);
    _visiblePairIndices.reserve(_table->pairs.size());

    if (tokens.size() == 2) {
        std::vector<bool> left_matches(glyph_count, false);
        std::vector<bool> right_matches(glyph_count, false);
        for (size_t tile_index = 0U; tile_index < glyph_count; ++tile_index) {
            const char32_t code_point = _table->glyphs[tile_index].codePoint;
            left_matches[tile_index] = TileMatchesFilterToken(static_cast<int>(tile_index), code_point, tokens[0]);
            right_matches[tile_index] = TileMatchesFilterToken(static_cast<int>(tile_index), code_point, tokens[1]);
        }

        for (size_t pair_index = 0U; pair_index < _table->pairs.size(); ++pair_index) {
            const vchar64::KerningPair& pair = _table->pairs[pair_index];
            if (static_cast<size_t>(pair.leftTile) < glyph_count
                && static_cast<size_t>(pair.rightTile) < glyph_count
                && left_matches[static_cast<size_t>(pair.leftTile)]
                && right_matches[static_cast<size_t>(pair.rightTile)]) {
                _visiblePairIndices.push_back(pair_index);
            }
        }
        return;
    }

    std::vector<bool> tile_matches(glyph_count, false);
    for (size_t tile_index = 0U; tile_index < glyph_count; ++tile_index) {
        tile_matches[tile_index] = TileMatchesFilterToken(
            static_cast<int>(tile_index),
            _table->glyphs[tile_index].codePoint,
            trimmed);
    }

    // Match direct two-character digrams (such as "AV" or "To") without per-pair
    // string allocations.
    const QList<uint> filter_scalars = trimmed.toUcs4();
    const bool has_digram = (filter_scalars.size() == 2);
    const char32_t digram_left = has_digram ? FoldAsciiLower(static_cast<char32_t>(filter_scalars[0])) : 0U;
    const char32_t digram_right = has_digram ? FoldAsciiLower(static_cast<char32_t>(filter_scalars[1])) : 0U;

    for (size_t pair_index = 0U; pair_index < _table->pairs.size(); ++pair_index) {
        const vchar64::KerningPair& pair = _table->pairs[pair_index];
        const bool left_in_range = (static_cast<size_t>(pair.leftTile) < glyph_count);
        const bool right_in_range = (static_cast<size_t>(pair.rightTile) < glyph_count);

        bool matched = (left_in_range && tile_matches[static_cast<size_t>(pair.leftTile)])
            || (right_in_range && tile_matches[static_cast<size_t>(pair.rightTile)]);

        if (!matched && has_digram && left_in_range && right_in_range) {
            const char32_t left_code_point = FoldAsciiLower(_table->glyphs[static_cast<size_t>(pair.leftTile)].codePoint);
            const char32_t right_code_point = FoldAsciiLower(_table->glyphs[static_cast<size_t>(pair.rightTile)].codePoint);
            if (left_code_point == digram_left && right_code_point == digram_right) {
                matched = true;
            }
        }

        if (matched) {
            _visiblePairIndices.push_back(pair_index);
        }
    }
}

// ============================================================================
// FontKerningDialog
// ============================================================================

FontKerningDialog::FontKerningDialog(State* state, QWidget* parent)
    : QDialog(parent)
    , ui(new Ui::FontKerningDialog)
    , _state(state)
{
    ui->setupUi(this);

    const int default_min_delta = (!_state.isNull() && _state->isAnyMulticolorMode()) ? 2 : 1;
    ui->spinBoxTracking->setRange(0, vchar64::FontKerningTable::kMaxTrackingPx);
    ui->spinBoxMinDelta->setRange(kMinDeltaSpinMin, kMinDeltaSpinMax);
    ui->spinBoxMinDelta->setValue(default_min_delta);
    ui->spinBoxPairDelta->setRange(
        -vchar64::FontKerningTable::kMaxDeltaPx,
        vchar64::FontKerningTable::kMaxDeltaPx);
    ui->lineEditSampleText->setMaxLength(KerningPreviewWidget::kMaxSampleLength);
    ui->comboGridAlignment->setToolTip(
        tr("Horizontal quantization grid used by Auto-Calculate (Optical) and pair nudging. "
           "8 px (Bitmap) uses pixel-row clearance for byte-aligned ORA blits; "
           "8 px (Char-Cell) additionally prevents 8x8 Screen RAM cell collisions."));

    for (int zoom_level = KerningPreviewWidget::kMinZoom;
        zoom_level <= KerningPreviewWidget::kMaxZoom;
        ++zoom_level) {
        ui->comboZoom->addItem(QStringLiteral("%1x").arg(zoom_level), QVariant(zoom_level));
    }

    if (!_state.isNull()) {
        const int total_tiles = _state->maxTilesAcrossBanks();
        const int max_tile_width_px = std::max(1, _state->maxTileWidthAcrossBanks()) * kCharPixelDimension;
        if (_state->hasFontKerning()) {
            _workingKerning = _state->fontKerning();
            _workingKerning.normalize(total_tiles, max_tile_width_px);
        } else {
            // Auto-initialize unlabeled or hand-drawn projects optically on the local
            // working copy. Canceling the dialog leaves State untouched.
            vchar64::OpticalKerningOptions options;
            options.trackingPx = static_cast<int>(_workingKerning.defaultTrackingPx);
            options.minAbsDeltaPx = default_min_delta;
            const vchar64::OpticalKerningResult optical = vchar64::computeOpticalFontKerning(*_state, options);
            _workingKerning = optical.table;
            _workingKerning.normalize(total_tiles, max_tile_width_px);
            _lastPairSearchTruncated = optical.pairSearchTruncated;
            _lastPairCountTruncated = optical.pairCountTruncated;
        }
    }

    capturePreservedLabels();

    {
        const QSignalBlocker tracking_blocker(ui->spinBoxTracking);
        ui->spinBoxTracking->setValue(static_cast<int>(_workingKerning.defaultTrackingPx));
    }

    _glyphsModel = new GlyphMetricsTableModel(&_workingKerning, this);
    _pairsModel = new KerningPairsTableModel(&_workingKerning, this);

    ui->tableViewGlyphs->setModel(_glyphsModel);
    ui->tableViewGlyphs->verticalHeader()->setVisible(false);
    ui->tableViewGlyphs->horizontalHeader()->setStretchLastSection(true);
    ui->tableViewGlyphs->setColumnWidth(GlyphMetricsTableModel::kColTile, kTileColumnWidthPx);
    ui->tableViewGlyphs->setColumnWidth(GlyphMetricsTableModel::kColChar, kCharColumnWidthPx);
    ui->tableViewGlyphs->setColumnWidth(GlyphMetricsTableModel::kColLeftMargin, kMarginColumnWidthPx);

    ui->tableViewPairs->setModel(_pairsModel);
    ui->tableViewPairs->verticalHeader()->setVisible(false);
    ui->tableViewPairs->horizontalHeader()->setStretchLastSection(true);
    ui->tableViewPairs->setColumnWidth(KerningPairsTableModel::kColLeft, kPairSideColumnWidthPx);
    ui->tableViewPairs->setColumnWidth(KerningPairsTableModel::kColRight, kPairSideColumnWidthPx);

    ui->splitterTables->setSizes({ kSplitterLeftWidth, kSplitterRightWidth });

    // Skip measuring all 4,096 tile labels on first show because the expanding
    // layout controls both combo box widths.
    ui->comboLeftTile->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    ui->comboLeftTile->setMinimumContentsLength(kTileComboMinContentsLength);
    ui->comboRightTile->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    ui->comboRightTile->setMinimumContentsLength(kTileComboMinContentsLength);
    populateTileCombos();

    int initial_zoom = 2;
    QString initial_sample = QStringLiteral("AVATAR WAVE");
    if (!_state.isNull()) {
        const State::TileProperties tile_properties = _state->getTileProperties();
        const int tile_pixel_height = std::max(1, tile_properties.size.height()) * kCharPixelDimension;
        initial_zoom = ChooseInitialPreviewZoom(tile_pixel_height);
        initial_sample = BuildSmartDefaultSampleText(*_state, _workingKerning);
    }

    {
        const QSignalBlocker zoom_blocker(ui->comboZoom);
        const int zoom_index = ui->comboZoom->findData(QVariant(initial_zoom));
        if (zoom_index >= 0) {
            ui->comboZoom->setCurrentIndex(zoom_index);
        }
    }
    {
        const QSignalBlocker sample_blocker(ui->lineEditSampleText);
        ui->lineEditSampleText->setText(initial_sample);
    }

    ui->widgetPreview->setInteractive(true);
    ui->widgetPreview->setAutoFit(false);
    ui->widgetPreview->setZoom(initial_zoom);
    ui->widgetPreview->setShowCharGrid(false);
    ui->widgetPreview->setShowGuides(false);
    ui->widgetPreview->setScrolling(false);
    ui->widgetPreview->setState(_state);
    ui->widgetPreview->setKerningTable(&_workingKerning);
    ui->widgetPreview->setSampleText(initial_sample);

    if (_workingKerning.enabled && !_workingKerning.pairs.empty()) {
        const vchar64::KerningPair& first_pair = _workingKerning.pairs.front();
        syncPairEditorFromSelection(first_pair.leftTile, first_pair.rightTile, true);
        ui->widgetPreview->setSelectedPair(
            static_cast<int>(first_pair.leftTile),
            static_cast<int>(first_pair.rightTile));
    } else {
        ui->widgetPreview->clearSelectedPair();
    }

    updateEditingControlsEnabled();
    updateStatusLabel();

    connect(ui->lineEditSampleText, &QLineEdit::textChanged, this, &FontKerningDialog::onSampleTextChanged);
    connect(ui->comboZoom, &QComboBox::currentIndexChanged, this, &FontKerningDialog::onZoomChanged);
    connect(ui->checkBoxShowCharGrid, &QCheckBox::toggled, this, &FontKerningDialog::onShowCharGridToggled);
    connect(ui->checkBoxShowGuides, &QCheckBox::toggled, this, &FontKerningDialog::onShowGuidesToggled);
    connect(ui->checkBoxScroll, &QCheckBox::toggled, this, &FontKerningDialog::onScrollToggled);
    connect(ui->spinBoxTracking, &QSpinBox::valueChanged, this, &FontKerningDialog::onTrackingValueChanged);
    connect(ui->comboGridAlignment, &QComboBox::currentIndexChanged, this, &FontKerningDialog::onGridAlignmentChanged);
    connect(ui->pushButtonAutoCalculate, &QPushButton::clicked, this, &FontKerningDialog::onAutoCalculateClicked);
    connect(ui->pushButtonClearPairs, &QPushButton::clicked, this, &FontKerningDialog::onClearPairsClicked);
    connect(ui->pushButtonDisableKerning, &QPushButton::clicked, this, &FontKerningDialog::onDisableKerningClicked);
    connect(ui->lineEditPairFilter, &QLineEdit::textChanged, this, &FontKerningDialog::onPairFilterChanged);
    connect(_glyphsModel, &GlyphMetricsTableModel::glyphLabelChanged, this, &FontKerningDialog::onGlyphLabelChanged);
    connect(_glyphsModel, &GlyphMetricsTableModel::metricsEdited, this, &FontKerningDialog::onGlyphMetricsEdited);
    connect(_pairsModel, &KerningPairsTableModel::pairEdited, this, &FontKerningDialog::onPairTableEdited);
    connect(
        ui->tableViewPairs->selectionModel(),
        &QItemSelectionModel::selectionChanged,
        this,
        &FontKerningDialog::onPairTableSelectionChanged);
    connect(ui->comboLeftTile, &QComboBox::currentIndexChanged, this, &FontKerningDialog::onPairComboChanged);
    connect(ui->comboRightTile, &QComboBox::currentIndexChanged, this, &FontKerningDialog::onPairComboChanged);
    connect(ui->spinBoxPairDelta, &QSpinBox::valueChanged, this, &FontKerningDialog::onPairDeltaSpinBoxChanged);
    connect(ui->pushButtonDeletePair, &QPushButton::clicked, this, &FontKerningDialog::onDeletePairClicked);
    connect(ui->widgetPreview, &KerningPreviewWidget::pairSelected, this, &FontKerningDialog::onPreviewPairSelected);
    connect(
        ui->widgetPreview,
        &KerningPreviewWidget::pairDeltaNudged,
        this,
        &FontKerningDialog::onPreviewPairDeltaNudged);
}

FontKerningDialog::~FontKerningDialog()
{
    // Detach all non-owning pointers to _workingKerning and _state before deleting
    // child widgets and destroying _workingKerning so teardown never dereferences
    // dangling model or preview pointers.
    ui->widgetPreview->setState(nullptr);
    ui->widgetPreview->setKerningTable(nullptr);
    ui->tableViewGlyphs->setModel(nullptr);
    ui->tableViewPairs->setModel(nullptr);
    if (_glyphsModel != nullptr) {
        _glyphsModel->detachTable();
    }
    if (_pairsModel != nullptr) {
        _pairsModel->detachTable();
    }
    delete ui;
}

void FontKerningDialog::onSampleTextChanged(const QString& text)
{
    ui->widgetPreview->setSampleText(text);
}

void FontKerningDialog::onZoomChanged(int index)
{
    if (index < 0) {
        return;
    }
    const int zoom = ui->comboZoom->itemData(index).toInt();
    ui->widgetPreview->setZoom(zoom);
}

void FontKerningDialog::onShowCharGridToggled(bool checked)
{
    ui->widgetPreview->setShowCharGrid(checked);
}

void FontKerningDialog::onShowGuidesToggled(bool checked)
{
    ui->widgetPreview->setShowGuides(checked);
}

void FontKerningDialog::onScrollToggled(bool checked)
{
    ui->widgetPreview->setScrolling(checked);
}

void FontKerningDialog::onTrackingValueChanged(int value)
{
    // Update stored defaultTrackingPx only. Never trigger optical recalculation
    // here because doing so would overwrite manual glyph and pair edits.
    if (_workingKerning.enabled) {
        _workingKerning.defaultTrackingPx = static_cast<uint8_t>(
            std::clamp(value, 0, vchar64::FontKerningTable::kMaxTrackingPx));
    }
    updateStatusLabel();
}

void FontKerningDialog::onGridAlignmentChanged(int index)
{
    const bool is_eight_px = (GridAlignmentForIndex(index) != vchar64::FontKerningGridAlignment::kPixel);
    if (is_eight_px) {
        ui->spinBoxPairDelta->setSingleStep(kCharPixelDimension);
        ui->widgetPreview->setNudgeStep(kCharPixelDimension, kCharPixelDimension * 2);
        ui->widgetPreview->setToolTip(
            tr("Click between two glyphs to select a pair; press Left/Right (+/-8 px, Shift for +/-16 px) to nudge."));
    } else {
        ui->spinBoxPairDelta->setSingleStep(1);
        ui->widgetPreview->setNudgeStep(1, 4);
        ui->widgetPreview->setToolTip(
            tr("Click between two glyphs to select a pair; press Left/Right (Shift for +/-4 px) to nudge."));
    }
}

void FontKerningDialog::onAutoCalculateClicked()
{
    if (_state.isNull()) {
        return;
    }

    const int active_tiles = _state->maxTiles();
    const int total_tiles = _state->maxTilesAcrossBanks();
    const int max_tile_width_px = std::max(1, _state->maxTileWidthAcrossBanks()) * kCharPixelDimension;

    capturePreservedLabels();

    std::vector<vchar64::GlyphSpacingMetric> preserved_tail_glyphs;
    std::vector<vchar64::KerningPair> preserved_tail_pairs;
    if (_workingKerning.enabled && total_tiles > active_tiles) {
        const size_t active_limit = static_cast<size_t>(std::max(0, active_tiles));
        const size_t tail_end = std::min(_workingKerning.glyphs.size(), static_cast<size_t>(total_tiles));
        if (tail_end > active_limit) {
            preserved_tail_glyphs.assign(
                _workingKerning.glyphs.begin() + static_cast<std::ptrdiff_t>(active_limit),
                _workingKerning.glyphs.begin() + static_cast<std::ptrdiff_t>(tail_end));
        }
        for (const vchar64::KerningPair& pair : _workingKerning.pairs) {
            const int left = static_cast<int>(pair.leftTile);
            const int right = static_cast<int>(pair.rightTile);
            if ((left >= active_tiles || right >= active_tiles)
                && left < total_tiles && right < total_tiles) {
                preserved_tail_pairs.push_back(pair);
            }
        }
    }

    vchar64::OpticalKerningOptions options;
    options.trackingPx = ui->spinBoxTracking->value();
    options.minAbsDeltaPx = ui->spinBoxMinDelta->value();
    options.gridAlignment = GridAlignmentForIndex(ui->comboGridAlignment->currentIndex());

    const std::vector<char32_t>* const preserved_labels = _preservedLabels.empty() ? nullptr : &_preservedLabels;
    const vchar64::OpticalKerningResult optical = vchar64::computeOpticalFontKerning(*_state, options, preserved_labels);
    vchar64::FontKerningTable merged = optical.table;
    bool pair_count_truncated = optical.pairCountTruncated;
    MergeOpticalKerningWithTail(
        merged,
        active_tiles,
        total_tiles,
        max_tile_width_px,
        preserved_tail_glyphs,
        _preservedLabels,
        std::move(preserved_tail_pairs),
        pair_count_truncated);

    _workingKerning = std::move(merged);
    _lastPairSearchTruncated = optical.pairSearchTruncated;
    _lastPairCountTruncated = pair_count_truncated;
    capturePreservedLabels();

    _glyphsModel->reload();
    _pairsModel->reload();
    populateTileCombos();

    if (_workingKerning.enabled && !_workingKerning.pairs.empty()) {
        const vchar64::KerningPair& first_pair = _workingKerning.pairs.front();
        syncPairEditorFromSelection(first_pair.leftTile, first_pair.rightTile, true);
        ui->widgetPreview->setSelectedPair(
            static_cast<int>(first_pair.leftTile),
            static_cast<int>(first_pair.rightTile));
    } else {
        {
            const QSignalBlocker delta_blocker(ui->spinBoxPairDelta);
            ui->spinBoxPairDelta->setValue(0);
        }
        ui->widgetPreview->clearSelectedPair();
    }

    updateEditingControlsEnabled();
    updateStatusLabel();
    refreshPreview();
}

void FontKerningDialog::onClearPairsClicked()
{
    if (!_workingKerning.enabled) {
        return;
    }

    _workingKerning.pairs.clear();
    _lastPairSearchTruncated = false;
    _lastPairCountTruncated = false;
    _pairsModel->reload();

    {
        const QSignalBlocker delta_blocker(ui->spinBoxPairDelta);
        ui->spinBoxPairDelta->setValue(0);
    }

    updateEditingControlsEnabled();
    updateStatusLabel();
    refreshPreview();
}

void FontKerningDialog::onDisableKerningClicked()
{
    capturePreservedLabels();
    _workingKerning = vchar64::FontKerningTable { };
    _lastPairSearchTruncated = false;
    _lastPairCountTruncated = false;

    _glyphsModel->reload();
    _pairsModel->reload();
    populateTileCombos();

    {
        const QSignalBlocker delta_blocker(ui->spinBoxPairDelta);
        ui->spinBoxPairDelta->setValue(0);
    }
    ui->widgetPreview->clearSelectedPair();

    updateEditingControlsEnabled();
    updateStatusLabel();
    refreshPreview();
}

void FontKerningDialog::onPairFilterChanged(const QString& text)
{
    _pairsModel->setFilterText(text);
    const int left_index = ui->comboLeftTile->currentIndex();
    const int right_index = ui->comboRightTile->currentIndex();
    if (_workingKerning.enabled && left_index >= 0 && right_index >= 0) {
        selectPairRowInTable(static_cast<uint16_t>(left_index), static_cast<uint16_t>(right_index));
    }
}

void FontKerningDialog::onGlyphLabelChanged(int tile_index)
{
    if (!_workingKerning.enabled
        || tile_index < 0
        || static_cast<size_t>(tile_index) >= _workingKerning.glyphs.size()) {
        return;
    }

    const char32_t code_point = _workingKerning.glyphs[static_cast<size_t>(tile_index)].codePoint;
    if (static_cast<size_t>(tile_index) < _preservedLabels.size()) {
        _preservedLabels[static_cast<size_t>(tile_index)] = code_point;
    }

    const QString label = FormatTileLabel(tile_index, code_point);
    if (tile_index < ui->comboLeftTile->count()) {
        const QSignalBlocker left_blocker(ui->comboLeftTile);
        ui->comboLeftTile->setItemText(tile_index, label);
    }
    if (tile_index < ui->comboRightTile->count()) {
        const QSignalBlocker right_blocker(ui->comboRightTile);
        ui->comboRightTile->setItemText(tile_index, label);
    }

    _pairsModel->notifyLabelsChanged();
    const int left_index = ui->comboLeftTile->currentIndex();
    const int right_index = ui->comboRightTile->currentIndex();
    if (left_index >= 0 && right_index >= 0) {
        selectPairRowInTable(static_cast<uint16_t>(left_index), static_cast<uint16_t>(right_index));
    }
}

void FontKerningDialog::onGlyphMetricsEdited()
{
    refreshPreview();
    updateStatusLabel();
}

void FontKerningDialog::onPairTableEdited(uint16_t left_tile, uint16_t right_tile, int new_delta_px)
{
    Q_UNUSED(new_delta_px);
    if (_workingKerning.pairs.size() < static_cast<size_t>(vchar64::FontKerningTable::kMaxPairs)) {
        _lastPairCountTruncated = false;
    }
    syncPairEditorFromSelection(left_tile, right_tile, false);
    ui->widgetPreview->setSelectedPair(static_cast<int>(left_tile), static_cast<int>(right_tile));
    updateStatusLabel();
    refreshPreview();
}

void FontKerningDialog::onPairTableSelectionChanged(
    const QItemSelection& selected,
    const QItemSelection& deselected)
{
    Q_UNUSED(deselected);
    if (!_workingKerning.enabled || selected.indexes().isEmpty()) {
        return;
    }

    const int row = selected.indexes().first().row();
    uint16_t left_tile = 0U;
    uint16_t right_tile = 0U;
    int16_t delta_px = 0;
    if (!_pairsModel->pairAtRow(row, left_tile, right_tile, delta_px)) {
        return;
    }

    syncPairEditorFromSelection(left_tile, right_tile, false);
    ui->widgetPreview->setSelectedPair(static_cast<int>(left_tile), static_cast<int>(right_tile));
}

void FontKerningDialog::onPairComboChanged()
{
    if (!_workingKerning.enabled) {
        return;
    }

    const int left_index = ui->comboLeftTile->currentIndex();
    const int right_index = ui->comboRightTile->currentIndex();
    if (left_index < 0
        || right_index < 0
        || static_cast<size_t>(left_index) >= _workingKerning.glyphs.size()
        || static_cast<size_t>(right_index) >= _workingKerning.glyphs.size()) {
        return;
    }

    const uint16_t left_tile = static_cast<uint16_t>(left_index);
    const uint16_t right_tile = static_cast<uint16_t>(right_index);
    const int current_delta = static_cast<int>(_workingKerning.pairDelta(left_tile, right_tile));
    {
        const QSignalBlocker delta_blocker(ui->spinBoxPairDelta);
        ui->spinBoxPairDelta->setValue(current_delta);
    }

    selectPairRowInTable(left_tile, right_tile);
    ui->widgetPreview->setSelectedPair(static_cast<int>(left_tile), static_cast<int>(right_tile));
    updateEditingControlsEnabled();
}

void FontKerningDialog::onPairDeltaSpinBoxChanged(int value)
{
    if (!_workingKerning.enabled) {
        return;
    }

    const int left_index = ui->comboLeftTile->currentIndex();
    const int right_index = ui->comboRightTile->currentIndex();
    if (left_index < 0
        || right_index < 0
        || static_cast<size_t>(left_index) >= _workingKerning.glyphs.size()
        || static_cast<size_t>(right_index) >= _workingKerning.glyphs.size()) {
        return;
    }

    applyPairDelta(static_cast<uint16_t>(left_index), static_cast<uint16_t>(right_index), value);
}

void FontKerningDialog::onDeletePairClicked()
{
    if (!_workingKerning.enabled) {
        return;
    }

    const int left_index = ui->comboLeftTile->currentIndex();
    const int right_index = ui->comboRightTile->currentIndex();
    if (left_index < 0
        || right_index < 0
        || static_cast<size_t>(left_index) >= _workingKerning.glyphs.size()
        || static_cast<size_t>(right_index) >= _workingKerning.glyphs.size()) {
        return;
    }

    applyPairDelta(static_cast<uint16_t>(left_index), static_cast<uint16_t>(right_index), 0);
}

void FontKerningDialog::onPreviewPairSelected(uint16_t left_tile, uint16_t right_tile)
{
    if (!_workingKerning.enabled
        || static_cast<size_t>(left_tile) >= _workingKerning.glyphs.size()
        || static_cast<size_t>(right_tile) >= _workingKerning.glyphs.size()) {
        return;
    }

    syncPairEditorFromSelection(left_tile, right_tile, true);
}

void FontKerningDialog::onPreviewPairDeltaNudged(uint16_t left_tile, uint16_t right_tile, int step_px)
{
    if (!_workingKerning.enabled
        || static_cast<size_t>(left_tile) >= _workingKerning.glyphs.size()
        || static_cast<size_t>(right_tile) >= _workingKerning.glyphs.size()) {
        return;
    }

    const int current_delta = static_cast<int>(_workingKerning.pairDelta(left_tile, right_tile));
    const int clamped_next = std::clamp(
        current_delta + step_px,
        -vchar64::FontKerningTable::kMaxDeltaPx,
        vchar64::FontKerningTable::kMaxDeltaPx);
    applyPairDelta(left_tile, right_tile, clamped_next);
}

void FontKerningDialog::accept()
{
    if (!_state.isNull()) {
        _state->setFontKerning(_workingKerning);
    }
    QDialog::accept();
}

void FontKerningDialog::capturePreservedLabels()
{
    if (!_workingKerning.enabled || _workingKerning.glyphs.empty()) {
        return;
    }

    _preservedLabels.resize(_workingKerning.glyphs.size());
    for (size_t index = 0U; index < _workingKerning.glyphs.size(); ++index) {
        _preservedLabels[index] = _workingKerning.glyphs[index].codePoint;
    }
}

void FontKerningDialog::populateTileCombos()
{
    const QSignalBlocker left_blocker(ui->comboLeftTile);
    const QSignalBlocker right_blocker(ui->comboRightTile);

    const int previous_left = ui->comboLeftTile->currentIndex();
    const int previous_right = ui->comboRightTile->currentIndex();

    ui->comboLeftTile->clear();
    ui->comboRightTile->clear();

    if (!_workingKerning.enabled || _workingKerning.glyphs.empty()) {
        return;
    }

    QStringList labels;
    labels.reserve(static_cast<qsizetype>(_workingKerning.glyphs.size()));
    for (size_t index = 0U; index < _workingKerning.glyphs.size(); ++index) {
        labels.append(FormatTileLabel(static_cast<int>(index), _workingKerning.glyphs[index].codePoint));
    }

    ui->comboLeftTile->addItems(labels);
    ui->comboRightTile->addItems(labels);

    const int max_index = static_cast<int>(_workingKerning.glyphs.size()) - 1;
    if (previous_left >= 0 && previous_left <= max_index) {
        ui->comboLeftTile->setCurrentIndex(previous_left);
    }
    if (previous_right >= 0 && previous_right <= max_index) {
        ui->comboRightTile->setCurrentIndex(previous_right);
    }
}

void FontKerningDialog::applyPairDelta(uint16_t left_tile, uint16_t right_tile, int delta_px)
{
    if (!_workingKerning.enabled
        || static_cast<size_t>(left_tile) >= _workingKerning.glyphs.size()
        || static_cast<size_t>(right_tile) >= _workingKerning.glyphs.size()) {
        return;
    }

    const int16_t clamped = static_cast<int16_t>(
        std::clamp(delta_px, -vchar64::FontKerningTable::kMaxDeltaPx, vchar64::FontKerningTable::kMaxDeltaPx));
    const int16_t previous_delta = _workingKerning.pairDelta(left_tile, right_tile);
    if (previous_delta == clamped) {
        return;
    }
    const bool updated_in_place = (previous_delta != 0) && (clamped != 0);
    _workingKerning.setPairDelta(left_tile, right_tile, clamped);
    if (_workingKerning.pairs.size() < static_cast<size_t>(vchar64::FontKerningTable::kMaxPairs)) {
        _lastPairCountTruncated = false;
    }

    // Emit a single-cell update on in-place delta edits to avoid resetting up to
    // 65,535 rows and losing scroll position.
    if (updated_in_place) {
        _pairsModel->notifyPairDeltaUpdated(left_tile, right_tile);
    } else {
        _pairsModel->reload();
    }
    // Re-sync controls from the committed table in case kMaxPairs blocked a new insertion.
    syncPairEditorFromSelection(left_tile, right_tile, !updated_in_place);
    ui->widgetPreview->setSelectedPair(static_cast<int>(left_tile), static_cast<int>(right_tile));

    updateStatusLabel();
    refreshPreview();
}

void FontKerningDialog::syncPairEditorFromSelection(
    uint16_t left_tile,
    uint16_t right_tile,
    bool select_table_row)
{
    if (!_workingKerning.enabled
        || static_cast<size_t>(left_tile) >= _workingKerning.glyphs.size()
        || static_cast<size_t>(right_tile) >= _workingKerning.glyphs.size()) {
        return;
    }

    {
        const QSignalBlocker left_blocker(ui->comboLeftTile);
        const QSignalBlocker right_blocker(ui->comboRightTile);
        const QSignalBlocker delta_blocker(ui->spinBoxPairDelta);

        if (static_cast<int>(left_tile) < ui->comboLeftTile->count()) {
            ui->comboLeftTile->setCurrentIndex(static_cast<int>(left_tile));
        }
        if (static_cast<int>(right_tile) < ui->comboRightTile->count()) {
            ui->comboRightTile->setCurrentIndex(static_cast<int>(right_tile));
        }
        const int actual_delta = static_cast<int>(_workingKerning.pairDelta(left_tile, right_tile));
        if (ui->spinBoxPairDelta->value() != actual_delta) {
            ui->spinBoxPairDelta->setValue(actual_delta);
        }
    }

    if (select_table_row) {
        selectPairRowInTable(left_tile, right_tile);
    }

    updateEditingControlsEnabled();
}

void FontKerningDialog::selectPairRowInTable(uint16_t left_tile, uint16_t right_tile)
{
    QItemSelectionModel* const selection_model = ui->tableViewPairs->selectionModel();
    if (selection_model == nullptr) {
        return;
    }

    const QSignalBlocker selection_blocker(selection_model);
    const int row = _pairsModel->findRowForPair(left_tile, right_tile);
    if (row < 0) {
        selection_model->clearSelection();
        return;
    }

    const QModelIndex row_index = _pairsModel->index(row, KerningPairsTableModel::kColLeft);
    selection_model->setCurrentIndex(
        row_index,
        QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    ui->tableViewPairs->scrollTo(row_index, QAbstractItemView::EnsureVisible);
}

void FontKerningDialog::updateEditingControlsEnabled()
{
    const bool has_state = !_state.isNull();
    const bool enabled = has_state && _workingKerning.enabled && !_workingKerning.glyphs.empty();

    ui->spinBoxTracking->setEnabled(has_state);
    ui->spinBoxMinDelta->setEnabled(has_state);
    ui->comboGridAlignment->setEnabled(has_state);
    ui->pushButtonAutoCalculate->setEnabled(has_state);
    ui->widgetPreview->setInteractive(enabled);
    if (!enabled) {
        ui->widgetPreview->clearSelectedPair();
    }
    ui->tableViewGlyphs->setEnabled(enabled);
    ui->tableViewPairs->setEnabled(enabled);
    ui->lineEditPairFilter->setEnabled(enabled);
    ui->comboLeftTile->setEnabled(enabled);
    ui->comboRightTile->setEnabled(enabled);
    ui->spinBoxPairDelta->setEnabled(enabled);
    ui->pushButtonClearPairs->setEnabled(enabled && !_workingKerning.pairs.empty());
    ui->pushButtonDisableKerning->setEnabled(enabled);

    bool has_active_pair = false;
    if (enabled) {
        const int left_index = ui->comboLeftTile->currentIndex();
        const int right_index = ui->comboRightTile->currentIndex();
        if (left_index >= 0
            && right_index >= 0
            && static_cast<size_t>(left_index) < _workingKerning.glyphs.size()
            && static_cast<size_t>(right_index) < _workingKerning.glyphs.size()) {
            has_active_pair = (_workingKerning.pairDelta(
                                   static_cast<uint16_t>(left_index),
                                   static_cast<uint16_t>(right_index))
                != 0);
        }
    }
    ui->pushButtonDeletePair->setEnabled(has_active_pair);
}

void FontKerningDialog::updateStatusLabel()
{
    if (!_workingKerning.enabled || _workingKerning.glyphs.empty()) {
        ui->labelStatus->setText(
            tr("Kerning disabled — clicking OK will remove kerning metadata (0 KERN bytes saved). Click Auto-Calculate (Optical) to re-enable."));
        return;
    }

    QString status = tr("%1 glyphs, %2 kerning pairs (tracking: %3 px)")
                         .arg(_workingKerning.glyphs.size())
                         .arg(_workingKerning.pairs.size())
                         .arg(static_cast<int>(_workingKerning.defaultTrackingPx));

    const bool at_pair_capacity = _workingKerning.pairs.size()
        >= static_cast<size_t>(vchar64::FontKerningTable::kMaxPairs);
    const bool show_pair_count_truncation = _lastPairCountTruncated && at_pair_capacity;

    if (_lastPairSearchTruncated && show_pair_count_truncation) {
        status += tr(" — pair search capped at first %1 non-blank tiles and %2 pairs")
                      .arg(vchar64::FontKerningTable::kMaxOpticalPairGlyphs)
                      .arg(vchar64::FontKerningTable::kMaxPairs);
    } else if (_lastPairSearchTruncated) {
        status += tr(" — pair search capped at first %1 non-blank tiles")
                      .arg(vchar64::FontKerningTable::kMaxOpticalPairGlyphs);
    } else if (at_pair_capacity) {
        status += tr(" — pair list at maximum capacity (%1 pairs)")
                      .arg(vchar64::FontKerningTable::kMaxPairs);
    }

    ui->labelStatus->setText(status);
}

void FontKerningDialog::refreshPreview()
{
    ui->widgetPreview->setKerningTable(&_workingKerning);
}
