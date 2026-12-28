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

#include "charsetbanksdialog.h"

#include <algorithm>

#include <QAbstractItemView>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QHBoxLayout>
#include <QIcon>
#include <QImage>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QListWidgetItem>
#include <QMessageBox>
#include <QPainter>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QRect>
#include <QSignalBlocker>
#include <QSize>
#include <QString>
#include <QVBoxLayout>

#include "core/documentimagerenderer.h"
#include "core/result.h"
#include "palette.h"
#include "state.h"
#include "stateimport.h"

namespace {

// Renders a compact 48x16 thumbnail showing up to three preview tiles from
// `bank_index` so users can distinguish charset banks visually in the manager.
[[nodiscard]] QIcon RenderBankPreviewIcon(const State& state, int bank_index)
{
    constexpr int kIconWidth = 48;
    constexpr int kIconHeight = 16;
    QImage strip(kIconWidth, kIconHeight, QImage::Format_ARGB32);
    strip.fill(Palette::getColor(state.getGlobalColorForPen(State::PEN_BACKGROUND)).rgba());

    const State::TileProperties props = state.getTileProperties();
    const int tile_width = std::clamp(props.size.width(), 1, State::MAX_TILE_WIDTH);
    const int tile_height = std::clamp(props.size.height(), 1, State::MAX_TILE_HEIGHT);
    const int max_tiles = std::max(1, state.maxTilesForBank(bank_index));

    QImage tile_buf(tile_width * 8, tile_height * 8, QImage::Format_ARGB32);
    QPainter painter(&strip);
    for (int slot = 0; slot < 3; ++slot) {
        const int tile_index = (max_tiles > 1)
            ? std::min(slot + 1, max_tiles - 1)
            : 0;
        if (tile_index >= max_tiles) {
            break;
        }
        DocumentImageRenderer::drawTileToImage(
            state,
            tile_buf,
            0,
            0,
            tile_index,
            tile_width,
            tile_height,
            /*transparentBackground=*/false,
            -1,
            -1,
            -1,
            bank_index);
        painter.drawImage(QRect(slot * 16, 0, 16, 16), tile_buf);
    }
    painter.end();
    return QIcon(QPixmap::fromImage(strip));
}

} // namespace

CharsetBanksDialog::CharsetBanksDialog(State* state, QWidget* parent)
    : QDialog(parent)
    , _state(state)
{
    setWindowTitle(tr("Manage Charset / Tileset Banks"));
    setMinimumSize(540, 360);

    auto* const root_layout = new QVBoxLayout(this);

    auto* const intro_label = new QLabel(
        tr("Charset/Tileset banks let different maps or Room Grid rooms share or switch "
           "charsets and tilesets (Room -> Map -> Bank 0)."),
        this);
    intro_label->setWordWrap(true);
    root_layout->addWidget(intro_label);

    auto* const body_layout = new QHBoxLayout();

    _bankList = new QListWidget(this);
    _bankList->setObjectName(QStringLiteral("bankListWidget"));
    _bankList->setIconSize(QSize(48, 16));
    _bankList->setSelectionMode(QAbstractItemView::SingleSelection);
    body_layout->addWidget(_bankList, 1);

    auto* const button_col = new QVBoxLayout();
    button_col->setSpacing(6);

    _btnInspect = new QPushButton(tr("Inspect / Edit"), this);
    _btnInspect->setObjectName(QStringLiteral("btnInspectBank"));
    _btnInspect->setToolTip(tr("Switch the Charset & Tileset docks to inspect this bank without changing map/room assignments"));
    button_col->addWidget(_btnInspect);

    _btnDuplicate = new QPushButton(tr("Duplicate"), this);
    _btnDuplicate->setObjectName(QStringLiteral("btnDuplicateBank"));
    button_col->addWidget(_btnDuplicate);

    _btnNewBlank = new QPushButton(tr("New Blank"), this);
    _btnNewBlank->setObjectName(QStringLiteral("btnNewBlankBank"));
    button_col->addWidget(_btnNewBlank);

    _btnImport = new QPushButton(tr("Import Charset..."), this);
    _btnImport->setObjectName(QStringLiteral("btnImportBank"));
    button_col->addWidget(_btnImport);

    button_col->addSpacing(8);

    _btnRename = new QPushButton(tr("Rename..."), this);
    _btnRename->setObjectName(QStringLiteral("btnRenameBank"));
    button_col->addWidget(_btnRename);

    _btnMoveUp = new QPushButton(tr("Move Up"), this);
    _btnMoveUp->setObjectName(QStringLiteral("btnMoveBankUp"));
    button_col->addWidget(_btnMoveUp);

    _btnMoveDown = new QPushButton(tr("Move Down"), this);
    _btnMoveDown->setObjectName(QStringLiteral("btnMoveBankDown"));
    button_col->addWidget(_btnMoveDown);

    button_col->addSpacing(8);

    _btnDelete = new QPushButton(tr("Delete"), this);
    _btnDelete->setObjectName(QStringLiteral("btnDeleteBank"));
    button_col->addWidget(_btnDelete);

    button_col->addStretch(1);
    body_layout->addLayout(button_col);
    root_layout->addLayout(body_layout, 1);

    _summaryLabel = new QLabel(this);
    _summaryLabel->setObjectName(QStringLiteral("bankSummaryLabel"));
    root_layout->addWidget(_summaryLabel);

    auto* const button_box = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(button_box, &QDialogButtonBox::rejected, this, &QDialog::accept);
    root_layout->addWidget(button_box);

    connect(_bankList, &QListWidget::currentRowChanged, this, [this](int) {
        updateButtonStates();
    });
    connect(_bankList, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) {
        onInspectSelected();
    });
    connect(_btnInspect, &QPushButton::clicked, this, &CharsetBanksDialog::onInspectSelected);
    connect(_btnDuplicate, &QPushButton::clicked, this, &CharsetBanksDialog::onDuplicateSelected);
    connect(_btnNewBlank, &QPushButton::clicked, this, &CharsetBanksDialog::onNewBlank);
    connect(_btnImport, &QPushButton::clicked, this, &CharsetBanksDialog::onImportCharset);
    connect(_btnRename, &QPushButton::clicked, this, &CharsetBanksDialog::onRenameSelected);
    connect(_btnMoveUp, &QPushButton::clicked, this, &CharsetBanksDialog::onMoveUp);
    connect(_btnMoveDown, &QPushButton::clicked, this, &CharsetBanksDialog::onMoveDown);
    connect(_btnDelete, &QPushButton::clicked, this, &CharsetBanksDialog::onDeleteSelected);

    rebuildBankList(_state != nullptr ? _state->activeBankIndex() : 0);
}

int CharsetBanksDialog::importCharsetAsBank(
    State* state,
    QWidget* parent,
    int assign_to_map,
    int assign_to_room)
{
    const QPointer<State> guarded_state(state);
    if (guarded_state.isNull() || !guarded_state->supportsCharsetBanks()) {
        return -1;
    }
    if (guarded_state->bankCount() >= State::kMaxCharsetBanks) {
        QMessageBox::warning(
            parent,
            tr("Import Charset as Bank"),
            tr("Maximum of %1 charset banks reached.").arg(State::kMaxCharsetBanks));
        return -1;
    }

    const QString filename = QFileDialog::getOpenFileName(
        parent,
        tr("Import Charset as New Bank"),
        QString(),
        tr("Charset Files (*.raw *.bin *.chr *.64c *.prg);;All Files (*)"));
    if (filename.isEmpty() || guarded_state.isNull()) {
        return -1;
    }

    State scratch_state;
    const QString suffix = QFileInfo(filename).suffix().toLower();
    vchar64::Result<vchar64::ImportReport> import_result = (suffix == QStringLiteral("64c") || suffix == QStringLiteral("prg"))
        ? StateImport::loadPRG(scratch_state, filename)
        : StateImport::loadRaw(scratch_state, filename);
    if (!import_result.isOk()) {
        QMessageBox::warning(
            parent,
            tr("Import Charset as Bank"),
            tr("Could not import \"%1\":\n%2")
                .arg(QFileInfo(filename).fileName(), import_result.errorMessage()));
        return -1;
    }

    if (guarded_state.isNull()
        || !guarded_state->supportsCharsetBanks()
        || guarded_state->bankCount() >= State::kMaxCharsetBanks) {
        return -1;
    }

    const QString bank_name = QFileInfo(filename).completeBaseName().left(State::kMaxBankNameLength);
    const State::CharsetBuffer& imported_charset = scratch_state.charset();
    return guarded_state->addCharsetBank(
        bank_name,
        /*duplicateFromBank=*/-1,
        &imported_charset,
        assign_to_map,
        assign_to_room);
}

void CharsetBanksDialog::rebuildBankList(int select_row)
{
    if (_bankList == nullptr) {
        return;
    }
    const QSignalBlocker blocker(_bankList);
    _bankList->clear();

    if (_state.isNull()) {
        updateButtonStates();
        return;
    }

    const int total_banks = _state->bankCount();
    const int active_bank = _state->activeBankIndex();
    for (int bank_index = 0; bank_index < total_banks; ++bank_index) {
        const QString custom_name = _state->rawBankName(bank_index);
        const QString title = custom_name.isEmpty()
            ? tr("Bank %1").arg(bank_index)
            : tr("Bank %1: %2").arg(bank_index).arg(custom_name);
        const int tiles = _state->maxTilesForBank(bank_index);
        const int refs = _state->bankReferenceCount(bank_index);
        const QString active_tag = (bank_index == active_bank) ? tr(" [Active]") : QString();
        const QString label = tr("%1%2 — %3 tiles · %4 ref(s)")
                                  .arg(title, active_tag)
                                  .arg(tiles)
                                  .arg(refs);
        auto* const item = new QListWidgetItem(RenderBankPreviewIcon(*_state, bank_index), label);
        item->setData(Qt::UserRole, bank_index);
        if (bank_index == active_bank) {
            QFont bold_font = item->font();
            bold_font.setBold(true);
            item->setFont(bold_font);
        }
        _bankList->addItem(item);
    }

    const int clamped_row = (select_row >= 0)
        ? std::clamp(select_row, 0, std::max(0, total_banks - 1))
        : std::clamp(active_bank, 0, std::max(0, total_banks - 1));
    if (total_banks > 0) {
        _bankList->setCurrentRow(clamped_row);
    }
    if (_summaryLabel != nullptr) {
        _summaryLabel->setText(
            tr("%1 / %2 bank(s) used. All changes are undoable (Ctrl+Z).")
                .arg(total_banks)
                .arg(State::kMaxCharsetBanks));
    }
    updateButtonStates();
}

void CharsetBanksDialog::updateButtonStates()
{
    const bool has_state = !_state.isNull() && _state->supportsCharsetBanks();
    const int total_banks = has_state ? _state->bankCount() : 0;
    const int row = (_bankList != nullptr) ? _bankList->currentRow() : -1;
    const bool valid_row = has_state && row >= 0 && row < total_banks;
    const bool can_add = has_state && total_banks < State::kMaxCharsetBanks;

    _btnInspect->setEnabled(valid_row && row != _state->activeBankIndex());
    _btnDuplicate->setEnabled(valid_row && can_add);
    _btnNewBlank->setEnabled(can_add);
    _btnImport->setEnabled(can_add);
    _btnRename->setEnabled(valid_row);
    _btnMoveUp->setEnabled(valid_row && row > 0);
    _btnMoveDown->setEnabled(valid_row && row + 1 < total_banks);
    _btnDelete->setEnabled(valid_row && total_banks > 1);
}

void CharsetBanksDialog::onInspectSelected()
{
    if (_state.isNull() || _bankList == nullptr) {
        return;
    }
    const int row = _bankList->currentRow();
    if (row < 0 || row >= _state->bankCount()) {
        return;
    }
    _state->setActiveBankIndex(row);
    rebuildBankList(row);
}

void CharsetBanksDialog::onDuplicateSelected()
{
    if (_state.isNull() || _bankList == nullptr) {
        return;
    }
    const int row = _bankList->currentRow();
    if (row < 0 || row >= _state->bankCount() || _state->bankCount() >= State::kMaxCharsetBanks) {
        return;
    }
    const QString source_name = _state->rawBankName(row);
    const QString default_name = source_name.isEmpty()
        ? QString()
        : tr("%1 Copy").arg(source_name).left(State::kMaxBankNameLength);
    const int created = _state->addCharsetBank(default_name, row);
    if (created >= 0) {
        rebuildBankList(created);
    }
}

void CharsetBanksDialog::onNewBlank()
{
    if (_state.isNull() || _state->bankCount() >= State::kMaxCharsetBanks) {
        return;
    }
    const int created = _state->addCharsetBank();
    if (created >= 0) {
        rebuildBankList(created);
    }
}

void CharsetBanksDialog::onImportCharset()
{
    if (_state.isNull()) {
        return;
    }
    const int created = importCharsetAsBank(_state.data(), this);
    if (created >= 0) {
        rebuildBankList(created);
    }
}

void CharsetBanksDialog::onRenameSelected()
{
    if (_state.isNull() || _bankList == nullptr) {
        return;
    }
    const int row = _bankList->currentRow();
    if (row < 0 || row >= _state->bankCount()) {
        return;
    }
    bool accepted = false;
    const QString next_name = QInputDialog::getText(
        this,
        tr("Rename Charset Bank"),
        tr("Bank %1 name (leave blank for default):").arg(row),
        QLineEdit::Normal,
        _state->rawBankName(row),
        &accepted);
    if (!accepted || _state.isNull() || row < 0 || row >= _state->bankCount()) {
        return;
    }
    _state->renameCharsetBank(row, next_name.trimmed().left(State::kMaxBankNameLength));
    rebuildBankList(row);
}

void CharsetBanksDialog::onMoveUp()
{
    if (_state.isNull() || _bankList == nullptr) {
        return;
    }
    const int row = _bankList->currentRow();
    if (row <= 0 || row >= _state->bankCount()) {
        return;
    }
    _state->moveCharsetBank(row, row - 1);
    rebuildBankList(row - 1);
}

void CharsetBanksDialog::onMoveDown()
{
    if (_state.isNull() || _bankList == nullptr) {
        return;
    }
    const int row = _bankList->currentRow();
    if (row < 0 || row + 1 >= _state->bankCount()) {
        return;
    }
    _state->moveCharsetBank(row, row + 1);
    rebuildBankList(row + 1);
}

void CharsetBanksDialog::onDeleteSelected()
{
    if (_state.isNull() || _bankList == nullptr) {
        return;
    }
    const int row = _bankList->currentRow();
    if (row < 0 || row >= _state->bankCount() || _state->bankCount() <= 1) {
        return;
    }
    const int refs = _state->bankReferenceCount(row);
    if (refs > 0) {
        const QMessageBox::StandardButton choice = QMessageBox::question(
            this,
            tr("Delete Charset Bank"),
            tr("Delete \"%1\"?\n\n%2 map/room assignment(s) currently reference this bank and will be "
               "reassigned to Bank 0 (undoable with Ctrl+Z).")
                .arg(_state->bankName(row))
                .arg(refs),
            QMessageBox::Yes | QMessageBox::Cancel,
            QMessageBox::Cancel);
        if (choice != QMessageBox::Yes || _state.isNull() || row < 0 || row >= _state->bankCount()
            || _state->bankCount() <= 1) {
            return;
        }
    }
    _state->deleteCharsetBank(row);
    rebuildBankList(std::min(row, _state->bankCount() - 1));
}
