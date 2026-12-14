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

// WelcomeWidget implementation: empty-state start surface for creating,
// opening, or importing projects and jumping into recent files.

#include "welcomewidget.h"

#include <QFileInfo>
#include <QFont>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QListWidgetItem>
#include <QPixmap>
#include <QPushButton>
#include <QVBoxLayout>

namespace {

constexpr int kLogoSizePx = 64;
constexpr int kCardMaxWidthPx = 460;
constexpr int kMaxDisplayedRecentFiles = 8;

} // namespace

WelcomeWidget::WelcomeWidget(QWidget* parent)
    : QWidget(parent)
{
    auto* outer_layout = new QVBoxLayout(this);
    outer_layout->addStretch(1);

    auto* center_row = new QHBoxLayout();
    center_row->addStretch(1);

    auto* card = new QWidget(this);
    card->setMaximumWidth(kCardMaxWidthPx);
    auto* card_layout = new QVBoxLayout(card);
    card_layout->setSpacing(12);

    // Header: logo + title + subtitle.
    auto* header_row = new QHBoxLayout();
    header_row->setSpacing(12);
    auto* logo_label = new QLabel(card);
    const QPixmap logo(QStringLiteral(":/res/logo512.png"));
    if (!logo.isNull()) {
        logo_label->setPixmap(logo.scaled(kLogoSizePx, kLogoSizePx, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    }
    header_row->addWidget(logo_label, 0, Qt::AlignVCenter);

    auto* title_col = new QVBoxLayout();
    title_col->setSpacing(2);
    auto* title_label = new QLabel(QStringLiteral("VChar64"), card);
    QFont title_font = title_label->font();
    title_font.setPointSize(title_font.pointSize() + 8);
    title_font.setBold(true);
    title_label->setFont(title_font);
    auto* subtitle_label = new QLabel(tr("Commodore 64 Charset, Tileset & Map Editor"), card);
    title_col->addWidget(title_label);
    title_col->addWidget(subtitle_label);
    header_row->addLayout(title_col, 1);
    card_layout->addLayout(header_row);

    auto* divider = new QFrame(card);
    divider->setFrameShape(QFrame::HLine);
    divider->setFrameShadow(QFrame::Sunken);
    card_layout->addWidget(divider);

    // Primary action buttons.
    auto* actions_row_1 = new QHBoxLayout();
    auto* btn_open = new QPushButton(tr("Open Project..."), card);
    auto* btn_import_img = new QPushButton(tr("Import Image..."), card);
    auto* btn_import_font = new QPushButton(tr("Import Font..."), card);
    connect(btn_open, &QPushButton::clicked, this, &WelcomeWidget::openFileRequested);
    connect(btn_import_img, &QPushButton::clicked, this, &WelcomeWidget::importImageRequested);
    connect(btn_import_font, &QPushButton::clicked, this, &WelcomeWidget::importFontRequested);
    actions_row_1->addWidget(btn_open);
    actions_row_1->addWidget(btn_import_img);
    actions_row_1->addWidget(btn_import_font);
    card_layout->addLayout(actions_row_1);

    auto* actions_row_2 = new QHBoxLayout();
    auto* btn_new_empty = new QPushButton(tr("New Empty"), card);
    auto* btn_new_upper = new QPushButton(tr("C64 Uppercase"), card);
    auto* btn_new_lower = new QPushButton(tr("C64 Lowercase"), card);
    connect(btn_new_empty, &QPushButton::clicked, this, &WelcomeWidget::newEmptyProjectRequested);
    connect(btn_new_upper, &QPushButton::clicked, this, &WelcomeWidget::newUppercaseProjectRequested);
    connect(btn_new_lower, &QPushButton::clicked, this, &WelcomeWidget::newLowercaseProjectRequested);
    actions_row_2->addWidget(btn_new_empty);
    actions_row_2->addWidget(btn_new_upper);
    actions_row_2->addWidget(btn_new_lower);
    card_layout->addLayout(actions_row_2);

    // Recent files list (hidden when empty).
    _recentHeader = new QLabel(tr("Recent Files"), card);
    QFont header_font = _recentHeader->font();
    header_font.setBold(true);
    _recentHeader->setFont(header_font);
    card_layout->addWidget(_recentHeader);

    _recentList = new QListWidget(card);
    _recentList->setMaximumHeight(200);
    _recentList->setAlternatingRowColors(true);
    connect(_recentList, &QListWidget::itemActivated, this, &WelcomeWidget::onRecentItemActivated);
    card_layout->addWidget(_recentList);

    _recentHeader->setVisible(false);
    _recentList->setVisible(false);

    center_row->addWidget(card);
    center_row->addStretch(1);
    outer_layout->addLayout(center_row);
    outer_layout->addStretch(1);
}

void WelcomeWidget::setRecentFiles(const QStringList& file_paths)
{
    _recentList->clear();
    int added = 0;
    for (const QString& path : file_paths) {
        if (added >= kMaxDisplayedRecentFiles) {
            break;
        }
        const QFileInfo info(path);
        auto* item = new QListWidgetItem(info.fileName(), _recentList);
        item->setToolTip(path);
        item->setData(Qt::UserRole, path);
        if (!info.exists() || !info.isFile()) {
            item->setFlags(item->flags() & ~Qt::ItemIsEnabled);
        }
        ++added;
    }

    const bool has_recent = (added > 0);
    _recentHeader->setVisible(has_recent);
    _recentList->setVisible(has_recent);
}

void WelcomeWidget::onRecentItemActivated(QListWidgetItem* item)
{
    if (item == nullptr) {
        return;
    }
    const QString path = item->data(Qt::UserRole).toString();
    if (!path.isEmpty()) {
        emit recentFileSelected(path);
    }
}
