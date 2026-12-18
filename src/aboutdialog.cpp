/****************************************************************************
Copyright 2015 Ricardo Quesada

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

#include "aboutdialog.h"
#include "ui_aboutdialog.h"

#include <QCoreApplication>
#include <QString>
#include <QtTranslation>

namespace {

constexpr const char* kHtmlTemplate = QT_TRANSLATE_NOOP(
    "AboutDialog",
    "\n"
    "<p align=\"center\"><img height=\"92\" width=\"92\" src=\":/res/logo512.png\"></p>\n"
    "<p align=\"center\"><font size=\"+2\"><b>VChar64</b></font><br><i>Version %1</i>%2<br><i>Built: %3</i></p>\n"
    "<p align=\"center\">Copyright 2015, 2024 <a href=\"http://retro.moe\">Ricardo Quesada</a><br>(see the <a href=\"https://github.com/ricardoquesada/vchar64/blob/master/AUTHORS\">AUTHORS</a> file for a full list of contributors)</p>\n"
    "<p align=\"center\">You may modify and redistribute this program under the terms of the <a href=\"http://www.apache.org/licenses/LICENSE-2.0\">Apache License v2.0.</a></p>\n"
    "<p align=\"center\"><a href=\"http://github.com/ricardoquesada/vchar64/\">http://github.com/ricardoquesada/vchar64</a></p>\n"
    "<p><strong>Thanks for the feedback:</strong>\n"
    "<ul>\n"
    " <li><a href=\"http://csdb.dk/\">CSDB</a></li>\n"
    " <li><a href=\"http://retroinvaders.com/commodoremania/foro/\">Commodore Manía</a></li>\n"
    " <li><a href=\"http://pungas.space\">Pungas de Villa Martelli</a></li>\n"
    "</ul>\n"
    "</p>\n");

} // namespace

AboutDialog::AboutDialog(QWidget* parent)
    : QDialog(parent)
    , ui(new Ui::AboutDialog)
{
    ui->setupUi(this);

    // VCHAR64_GIT_HASH is injected by CMake (`git rev-parse --short HEAD`) and may
    // be empty when building from a release tarball outside a Git worktree.
    const QString git_hash = QStringLiteral(VCHAR64_GIT_HASH);
    const QString git_line = git_hash.isEmpty()
        ? QString()
        : QStringLiteral("<br><i>Git: %1</i>").arg(git_hash);

    const QString rendered_html = QCoreApplication::translate("AboutDialog", kHtmlTemplate)
                                      .arg(QStringLiteral(VCHAR64_VERSION), git_line, QStringLiteral(__DATE__));

    ui->textBrowser->setHtml(rendered_html);
}

AboutDialog::~AboutDialog()
{
    delete ui;
}
