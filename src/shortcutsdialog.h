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

/**
 * @file shortcutsdialog.h
 * @brief Filterable keyboard shortcut and trackpad gesture cheat-sheet dialog.
 */

#pragma once

#include <QDialog>

QT_BEGIN_NAMESPACE
class QLineEdit;
class QString;
class QTreeWidget;
QT_END_NAMESPACE

/**
 * @brief Modal reference dialog listing VChar64 keyboard shortcuts and trackpad/mouse gestures.
 *
 * Groups entries by workflow (Navigation, Map Editing, Tile Inspector, Colors, Project)
 * and renders keyboard shortcuts in the platform's native notation (`QKeySequence::NativeText`).
 */
class ShortcutsDialog : public QDialog {
    Q_OBJECT

public:
    explicit ShortcutsDialog(QWidget* parent = nullptr);

private slots:
    void applyFilter(const QString& filterText);

private:
    void populateShortcuts();

    QLineEdit* _filterEdit = nullptr;
    QTreeWidget* _treeWidget = nullptr;
};
