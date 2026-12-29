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

#include "shortcutsdialog.h"

#include <QAbstractItemView>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFont>
#include <QHeaderView>
#include <QKeySequence>
#include <QLatin1Char>
#include <QLineEdit>
#include <QString>
#include <QStringList>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

namespace {

// Formats a Qt portable shortcut string (e.g. "Ctrl+Shift+V") using native platform symbols.
[[nodiscard]] QString NativeShortcut(const QString& portable_sequence)
{
    return QKeySequence::fromString(portable_sequence, QKeySequence::PortableText)
        .toString(QKeySequence::NativeText);
}

// Formats a standard key sequence using native platform symbols.
[[nodiscard]] QString NativeStandardShortcut(QKeySequence::StandardKey standard_key)
{
    return QKeySequence(standard_key).toString(QKeySequence::NativeText);
}

// Returns the platform primary modifier label (e.g. "⌘" on macOS, "Ctrl" elsewhere).
[[nodiscard]] QString PrimaryModifierLabel()
{
    QString label = QKeySequence(Qt::CTRL).toString(QKeySequence::NativeText);
    if (label.endsWith(QLatin1Char('+'))) {
        label.chop(1);
    }
    return label.isEmpty() ? ShortcutsDialog::tr("Ctrl") : label;
}

// Appends a bold top-level category header to `tree`.
QTreeWidgetItem* AddCategoryItem(QTreeWidget* tree, const QString& title)
{
    auto* const category = new QTreeWidgetItem(tree);
    category->setText(0, title);
    category->setFirstColumnSpanned(true);
    category->setFlags(Qt::ItemIsEnabled);

    QFont bold_font = category->font(0);
    bold_font.setBold(true);
    category->setFont(0, bold_font);
    return category;
}

// Appends a single action/shortcut row beneath `category`.
void AddShortcutRow(QTreeWidgetItem* category, const QString& action, const QString& binding)
{
    auto* const row = new QTreeWidgetItem(category);
    row->setText(0, action);
    row->setText(1, binding);
    row->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
}

} // namespace

ShortcutsDialog::ShortcutsDialog(QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Keyboard Shortcuts & Gestures"));
    resize(560, 560);

    auto* const layout = new QVBoxLayout(this);

    _filterEdit = new QLineEdit(this);
    _filterEdit->setPlaceholderText(tr("Filter shortcuts or gestures..."));
    _filterEdit->setClearButtonEnabled(true);
    layout->addWidget(_filterEdit);

    _treeWidget = new QTreeWidget(this);
    _treeWidget->setColumnCount(2);
    _treeWidget->setHeaderLabels({ tr("Action"), tr("Shortcut / Gesture") });
    _treeWidget->setAlternatingRowColors(true);
    _treeWidget->setRootIsDecorated(false);
    _treeWidget->setUniformRowHeights(true);
    _treeWidget->setEditTriggers(QAbstractItemView::NoEditTriggers);
    _treeWidget->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    _treeWidget->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    layout->addWidget(_treeWidget, 1);

    auto* const button_box = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(button_box, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(button_box);

    connect(_filterEdit, &QLineEdit::textChanged, this, &ShortcutsDialog::applyFilter);

    populateShortcuts();
    _treeWidget->expandAll();
}

void ShortcutsDialog::applyFilter(const QString& filter_text)
{
    const QString needle = filter_text.trimmed();
    const int category_count = _treeWidget->topLevelItemCount();
    for (int category_index = 0; category_index < category_count; ++category_index) {
        QTreeWidgetItem* const category = _treeWidget->topLevelItem(category_index);
        const bool category_matches = !needle.isEmpty()
            && category->text(0).contains(needle, Qt::CaseInsensitive);
        bool any_visible = false;

        const int child_count = category->childCount();
        for (int row_index = 0; row_index < child_count; ++row_index) {
            QTreeWidgetItem* const row = category->child(row_index);
            const bool matches = needle.isEmpty() || category_matches
                || row->text(0).contains(needle, Qt::CaseInsensitive)
                || row->text(1).contains(needle, Qt::CaseInsensitive);
            row->setHidden(!matches);
            if (matches) {
                any_visible = true;
            }
        }
        category->setHidden(!any_visible);
    }
}

void ShortcutsDialog::populateShortcuts()
{
    // Navigation & Zoom.
    QTreeWidgetItem* const navigation = AddCategoryItem(_treeWidget, tr("Navigation & Zoom"));
    AddShortcutRow(navigation, tr("Pan Canvas"), tr("Two-finger drag / Middle-button drag"));
    AddShortcutRow(navigation, tr("Zoom at Cursor"), tr("Pinch gesture / %1 + Scroll").arg(PrimaryModifierLabel()));
    AddShortcutRow(navigation, tr("Zoom In"), NativeStandardShortcut(QKeySequence::ZoomIn));
    AddShortcutRow(navigation, tr("Zoom Out"), NativeStandardShortcut(QKeySequence::ZoomOut));
    AddShortcutRow(navigation, tr("Zoom to Fit"), NativeShortcut(QStringLiteral("Ctrl+0")));
    AddShortcutRow(navigation, tr("Actual Size (100%)"), NativeShortcut(QStringLiteral("Ctrl+Alt+0")));

    // Map Editing.
    QTreeWidgetItem* const map_editing = AddCategoryItem(_treeWidget, tr("Map Editing"));
    AddShortcutRow(
        map_editing,
        tr("Select Mode"),
        tr("V / %1").arg(NativeShortcut(QStringLiteral("Ctrl+R"))));
    AddShortcutRow(
        map_editing,
        tr("Paint Mode (Single or Multi-Tile Stamp)"),
        tr("B / %1").arg(NativeShortcut(QStringLiteral("Ctrl+B"))));
    AddShortcutRow(map_editing, tr("Rectangle Shape Mode (Shift = Outline)"), tr("R"));
    AddShortcutRow(
        map_editing,
        tr("Fill Mode (Supports Multi-Tile & Random Stamps)"),
        tr("G / %1").arg(NativeShortcut(QStringLiteral("Ctrl+F"))));
    AddShortcutRow(map_editing, tr("Terrain / Autotile Brush (RMB = Erase)"), tr("A"));
    AddShortcutRow(map_editing, tr("Entity & Trigger Zone Mode (Shift+Drag = Zone, RMB = Delete)"), tr("N"));
    AddShortcutRow(map_editing, tr("Play / Pause Live Tile & Charset Animations"), tr("P"));
    AddShortcutRow(
        map_editing,
        tr("Text Mode"),
        tr("T / %1").arg(NativeShortcut(QStringLiteral("Ctrl+Shift+T"))));
    AddShortcutRow(map_editing, tr("Toggle Material Vision Overlay"), tr("M"));
    AddShortcutRow(map_editing, tr("Select Same Tile Across Map"), tr("S"));
    AddShortcutRow(map_editing, tr("Clear Cell or Selection"), tr("Backspace / Delete"));
    AddShortcutRow(map_editing, tr("Exit Text Mode / Clear Selection or Highlights"), tr("Esc"));
    AddShortcutRow(map_editing, tr("Select Word (Text Mode)"), tr("Double-click"));
    AddShortcutRow(map_editing, tr("Eyedropper / Capture Multi-Tile Stamp"), tr("Right-click / Alt + Click (drag for stamp)"));
    AddShortcutRow(map_editing, tr("Draw Straight Tile Line (Paint Mode)"), tr("Shift + Click"));
    AddShortcutRow(map_editing, tr("Store Stamp Memory (Slots 1–9)"), tr("%1 + Alt + 1..9").arg(PrimaryModifierLabel()));
    AddShortcutRow(map_editing, tr("Recall Stamp Memory (Slots 1–9)"), tr("1..9"));
    AddShortcutRow(map_editing, tr("Extend Selection (Select / Text Mode)"), tr("Shift + Click / Shift + Arrow keys"));
    AddShortcutRow(map_editing, tr("Stamp Active Tile (Select / Paint Mode)"), tr("Space"));
    AddShortcutRow(map_editing, tr("Enter Tile Index (Select / Text Mode)"), tr("Alt + Digits"));
    AddShortcutRow(map_editing, tr("Select Room Palette & Bank (Room Grid)"), tr("Click R{N} Badge"));
    AddShortcutRow(map_editing, tr("Edit Room Properties (Room Grid)"), tr("Double-click R{N} Badge"));
    AddShortcutRow(map_editing, tr("Next Map"), NativeShortcut(QStringLiteral("Ctrl+Shift+PgDown")));
    AddShortcutRow(map_editing, tr("Previous Map"), NativeShortcut(QStringLiteral("Ctrl+Shift+PgUp")));

    // Tile Inspector & Transforms.
    QTreeWidgetItem* const tile_inspector = AddCategoryItem(_treeWidget, tr("Tile Inspector & Transforms"));
    AddShortcutRow(tile_inspector, tr("Paint / Erase Pixel"), tr("Left-click / Right-click"));
    AddShortcutRow(tile_inspector, tr("Fill Cursor Pixel with Pen 1–5"), tr("1..5"));
    AddShortcutRow(tile_inspector, tr("Reference-Corrected Swap Char / Tile"), tr("%1 + Click (Charset / Tileset)").arg(PrimaryModifierLabel()));
    AddShortcutRow(tile_inspector, tr("Move Cursor / Cycle Pixel Pen"), tr("Arrow keys / Space"));
    AddShortcutRow(tile_inspector, tr("Assign Active Char (Tile Compose Mode)"), tr("Space / Enter"));
    AddShortcutRow(tile_inspector, tr("Next Tile"), NativeShortcut(QStringLiteral("Ctrl+Right")));
    AddShortcutRow(tile_inspector, tr("Previous Tile"), NativeShortcut(QStringLiteral("Ctrl+Left")));
    AddShortcutRow(tile_inspector, tr("Tile Properties"), NativeShortcut(QStringLiteral("Ctrl+T")));
    AddShortcutRow(tile_inspector, tr("Invert"), NativeShortcut(QStringLiteral("Ctrl+Shift+I")));
    AddShortcutRow(tile_inspector, tr("Flip Horizontally"), NativeShortcut(QStringLiteral("Ctrl+Shift+X")));
    AddShortcutRow(tile_inspector, tr("Flip Vertically"), NativeShortcut(QStringLiteral("Ctrl+Shift+Y")));
    AddShortcutRow(tile_inspector, tr("Rotate 90\u00B0"), NativeShortcut(QStringLiteral("Ctrl+Shift+R")));
    AddShortcutRow(tile_inspector, tr("Clear Tile"), NativeShortcut(QStringLiteral("Ctrl+Shift+C")));
    AddShortcutRow(tile_inspector, tr("Shift Pixels (Left / Right / Up / Down)"),
        tr("%1 / %2 / %3 / %4")
            .arg(NativeShortcut(QStringLiteral("Ctrl+Shift+Left")),
                NativeShortcut(QStringLiteral("Ctrl+Shift+Right")),
                NativeShortcut(QStringLiteral("Ctrl+Shift+Up")),
                NativeShortcut(QStringLiteral("Ctrl+Shift+Down"))));

    // Colors & Video Modes.
    QTreeWidgetItem* const colors_modes = AddCategoryItem(_treeWidget, tr("Colors & Video Modes"));
    AddShortcutRow(colors_modes, tr("Background Pen"), NativeShortcut(QStringLiteral("Ctrl+1")));
    AddShortcutRow(colors_modes, tr("Foreground Pen"), NativeShortcut(QStringLiteral("Ctrl+2")));
    AddShortcutRow(colors_modes, tr("Multicolor #1 Pen"), NativeShortcut(QStringLiteral("Ctrl+3")));
    AddShortcutRow(colors_modes, tr("Multicolor #2 Pen"), NativeShortcut(QStringLiteral("Ctrl+4")));
    AddShortcutRow(colors_modes, tr("Background #3 Pen"), NativeShortcut(QStringLiteral("Ctrl+5")));
    AddShortcutRow(colors_modes, tr("Hi-Res Mode"), NativeShortcut(QStringLiteral("Ctrl+Shift+H")));
    AddShortcutRow(colors_modes, tr("Multicolor Mode"), NativeShortcut(QStringLiteral("Ctrl+M")));
    AddShortcutRow(colors_modes, tr("Extended Color Mode"), NativeShortcut(QStringLiteral("Ctrl+Shift+M")));

    // VICE Snapshot Studio.
    QTreeWidgetItem* const vice_studio = AddCategoryItem(_treeWidget, tr("VICE Snapshot Studio"));
    AddShortcutRow(vice_studio, tr("Scrub Active RAM Address"), tr("Alt + Scroll (Shift = half step)"));
    AddShortcutRow(vice_studio, tr("Fine-Step Address Spinbox / Buttons"), tr("Shift + Up/Down / Shift + Click"));
    AddShortcutRow(vice_studio, tr("Cross-Link Screen Cell to Charset"), tr("Click Screen RAM Cell"));
    AddShortcutRow(vice_studio, tr("Draw / Clear Non-Destructive Map Crop"), tr("Drag (Crop Mode) / Right-click"));

    // Project & Clipboard.
    QTreeWidgetItem* const project_edit = AddCategoryItem(_treeWidget, tr("Project & Clipboard"));
    AddShortcutRow(project_edit, tr("New Empty Project"), NativeShortcut(QStringLiteral("Ctrl+N")));
    AddShortcutRow(project_edit, tr("New C64 Uppercase Project"), NativeShortcut(QStringLiteral("Ctrl+Shift+N")));
    AddShortcutRow(project_edit, tr("New C64 Lowercase Project"), NativeShortcut(QStringLiteral("Meta+Ctrl+N")));
    AddShortcutRow(project_edit, tr("Open File or Project"), NativeShortcut(QStringLiteral("Ctrl+O")));
    AddShortcutRow(project_edit, tr("Save Project"), NativeShortcut(QStringLiteral("Ctrl+S")));
    AddShortcutRow(project_edit, tr("Save Project As"), NativeShortcut(QStringLiteral("Ctrl+Shift+S")));
    AddShortcutRow(project_edit, tr("Export / Export As"),
        tr("%1 / %2").arg(NativeShortcut(QStringLiteral("Ctrl+E")), NativeShortcut(QStringLiteral("Ctrl+Shift+E"))));
    AddShortcutRow(project_edit, tr("Run External Build / Run Command"), NativeShortcut(QStringLiteral("F5")));
    AddShortcutRow(project_edit, tr("Undo / Redo"),
        tr("%1 / %2").arg(NativeShortcut(QStringLiteral("Ctrl+Z")), NativeShortcut(QStringLiteral("Ctrl+Shift+Z"))));
    AddShortcutRow(project_edit, tr("Cut / Copy / Paste"),
        tr("%1 / %2 / %3")
            .arg(NativeShortcut(QStringLiteral("Ctrl+X")),
                NativeShortcut(QStringLiteral("Ctrl+C")),
                NativeShortcut(QStringLiteral("Ctrl+V"))));
    AddShortcutRow(project_edit, tr("Paste Tile References Only"), NativeShortcut(QStringLiteral("Ctrl+Shift+V")));
    AddShortcutRow(project_edit, tr("Close / Close All"),
        tr("%1 / %2").arg(NativeShortcut(QStringLiteral("Ctrl+W")), NativeShortcut(QStringLiteral("Ctrl+Shift+W"))));
    AddShortcutRow(project_edit, tr("Preferences"), NativeStandardShortcut(QKeySequence::Preferences));
    AddShortcutRow(project_edit, tr("Quit / Exit"), NativeShortcut(QStringLiteral("Ctrl+Q")));
}
