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

#include "welcomewidget.h"

#include <algorithm>

#include <QFileInfo>
#include <QFont>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QListWidgetItem>
#include <QPixmap>
#include <QPushButton>
#include <QString>
#include <QStringList>
#include <QVBoxLayout>
#include <QWidget>
#include <Qt>

namespace {

constexpr int kLogoSizePx = 64;
constexpr int kCardMaxWidthPx = 460;
constexpr int kMaxDisplayedRecentFiles = 8;

} // namespace

WelcomeWidget::WelcomeWidget(QWidget* parent)
    : QWidget(parent)
{
    auto* const outer_layout = new QVBoxLayout(this);
    outer_layout->addStretch(1);

    auto* const center_row = new QHBoxLayout();
    center_row->addStretch(1);

    auto* const card = new QWidget(this);
    card->setMaximumWidth(kCardMaxWidthPx);
    auto* const card_layout = new QVBoxLayout(card);
    card_layout->setSpacing(12);

    // Header: logo + title + subtitle.
    auto* const header_row = new QHBoxLayout();
    header_row->setSpacing(12);
    auto* const logo_label = new QLabel(card);
    const QPixmap logo(QStringLiteral(":/res/logo512.png"));
    if (!logo.isNull()) {
        logo_label->setPixmap(logo.scaled(kLogoSizePx, kLogoSizePx, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    }
    header_row->addWidget(logo_label, 0, Qt::AlignVCenter);

    auto* const title_column = new QVBoxLayout();
    title_column->setSpacing(2);
    auto* const title_label = new QLabel(QStringLiteral("VChar64"), card);
    QFont title_font = title_label->font();
    if (title_font.pointSize() > 0) {
        title_font.setPointSize(title_font.pointSize() + 8);
    } else if (title_font.pixelSize() > 0) {
        title_font.setPixelSize(std::max(title_font.pixelSize() + 8, (title_font.pixelSize() * 3) / 2));
    } else {
        title_font.setPointSize(20);
    }
    title_font.setBold(true);
    title_label->setFont(title_font);
    auto* const subtitle_label = new QLabel(tr("Commodore 64 Charset, Tileset & Map Editor"), card);
    title_column->addWidget(title_label);
    title_column->addWidget(subtitle_label);
    header_row->addLayout(title_column, 1);
    card_layout->addLayout(header_row);

    auto* const divider = new QFrame(card);
    divider->setFrameShape(QFrame::HLine);
    divider->setFrameShadow(QFrame::Sunken);
    card_layout->addWidget(divider);

    // Primary action buttons.
    auto* const actions_row_1 = new QHBoxLayout();
    auto* const open_button = new QPushButton(tr("Open Project..."), card);
    auto* const import_image_button = new QPushButton(tr("Import Image..."), card);
    auto* const import_font_button = new QPushButton(tr("Import Font..."), card);
    connect(open_button, &QPushButton::clicked, this, &WelcomeWidget::openFileRequested);
    connect(import_image_button, &QPushButton::clicked, this, &WelcomeWidget::importImageRequested);
    connect(import_font_button, &QPushButton::clicked, this, &WelcomeWidget::importFontRequested);
    actions_row_1->addWidget(open_button);
    actions_row_1->addWidget(import_image_button);
    actions_row_1->addWidget(import_font_button);
    card_layout->addLayout(actions_row_1);

    auto* const actions_row_2 = new QHBoxLayout();
    auto* const new_empty_button = new QPushButton(tr("New Empty"), card);
    auto* const new_uppercase_button = new QPushButton(tr("C64 Uppercase"), card);
    auto* const new_lowercase_button = new QPushButton(tr("C64 Lowercase"), card);
    connect(new_empty_button, &QPushButton::clicked, this, &WelcomeWidget::newEmptyProjectRequested);
    connect(new_uppercase_button, &QPushButton::clicked, this, &WelcomeWidget::newUppercaseProjectRequested);
    connect(new_lowercase_button, &QPushButton::clicked, this, &WelcomeWidget::newLowercaseProjectRequested);
    actions_row_2->addWidget(new_empty_button);
    actions_row_2->addWidget(new_uppercase_button);
    actions_row_2->addWidget(new_lowercase_button);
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
    int added_count = 0;
    for (const QString& file_path : file_paths) {
        if (added_count >= kMaxDisplayedRecentFiles) {
            break;
        }
        const QFileInfo file_info(file_path);
        auto* const item = new QListWidgetItem(file_info.fileName(), _recentList);
        item->setToolTip(file_path);
        item->setData(Qt::UserRole, file_path);
        if (!file_info.exists() || !file_info.isFile()) {
            item->setFlags(item->flags() & ~Qt::ItemIsEnabled);
        }
        ++added_count;
    }

    const bool has_recent = (added_count > 0);
    _recentHeader->setVisible(has_recent);
    _recentList->setVisible(has_recent);
}

void WelcomeWidget::onRecentItemActivated(QListWidgetItem* item)
{
    if (item == nullptr) {
        return;
    }
    const QString file_path = item->data(Qt::UserRole).toString();
    if (!file_path.isEmpty()) {
        emit recentFileSelected(file_path);
    }
}
