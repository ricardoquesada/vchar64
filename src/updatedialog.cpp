/****************************************************************************
Copyright 2016-2026 Ricardo Quesada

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

#include "updatedialog.h"
#include "ui_updatedialog.h"

#include <QDateTime>
#include <QDebug>
#include <QDesktopServices>
#include <QDialog>
#include <QLatin1Char>
#include <QLocale>
#include <QString>
#include <QUrl>

#include "autoupdater.h"

UpdateDialog::UpdateDialog(QWidget* parent)
    : QDialog(parent)
    , ui(new Ui::UpdateDialog)
{
    ui->setupUi(this);

    // Enforce plain-text rendering on all labels populated from remote release
    // metadata so untrusted GitHub JSON cannot inject HTML or rich-text links.
    ui->label->setTextFormat(Qt::PlainText);
    ui->labelNewVersion->setTextFormat(Qt::PlainText);
    ui->labelCurrentVersion->setTextFormat(Qt::PlainText);
    ui->labelPublishedDate->setTextFormat(Qt::PlainText);

    ui->labelCurrentVersion->setText(
        tr("Current version: v%1").arg(QStringLiteral(VCHAR64_VERSION)));
    ui->labelPublishedDate->setVisible(false);
    ui->textBrowserChanges->setOpenExternalLinks(false);
    ui->textBrowserChanges->setOpenLinks(false);
    ui->pushButtonDownload->setEnabled(false);
}

UpdateDialog::UpdateDialog(const UpdateInfo& info, QWidget* parent)
    : UpdateDialog(parent)
{
    setUpdateInfo(info);
}

UpdateDialog::~UpdateDialog()
{
    delete ui;
}

void UpdateDialog::setUpdateInfo(const UpdateInfo& info)
{
    setReleaseName(info.releaseName);
    setNewVersion(info.version);
    setPublishedAt(info.publishedAt);
    setChanges(info.plainTextChanges);
    setUpdateURL(info.httpsDownloadUrl);
}

void UpdateDialog::setChanges(const QString& plain_text_changes)
{
    // Render exclusively as plain text so untrusted release payloads cannot inject
    // HTML, external <img> fetches, or rich-text links into QTextBrowser.
    const QString trimmed = plain_text_changes.trimmed();
    ui->textBrowserChanges->setPlainText(
        trimmed.isEmpty() ? tr("No release notes provided.") : trimmed);
}

void UpdateDialog::setNewVersion(const QString& new_version)
{
    const QString trimmed = new_version.trimmed();
    const bool has_v_prefix = trimmed.startsWith(QLatin1Char('v')) || trimmed.startsWith(QLatin1Char('V'));
    const QString display_version = has_v_prefix ? trimmed : (QStringLiteral("v") + trimmed);
    ui->labelNewVersion->setText(tr("New version: %1").arg(display_version));
}

void UpdateDialog::setReleaseName(const QString& release_name)
{
    const QString trimmed = release_name.trimmed();
    ui->label->setText(
        trimmed.isEmpty()
            ? tr("A new version of VChar64 is available on GitHub")
            : tr("%1 is available on GitHub").arg(trimmed));
}

void UpdateDialog::setPublishedAt(const QString& iso_published_at)
{
    const QDateTime parsed = QDateTime::fromString(iso_published_at.trimmed(), Qt::ISODate);
    if (!parsed.isValid()) {
        ui->labelPublishedDate->clear();
        ui->labelPublishedDate->setVisible(false);
        return;
    }

    ui->labelPublishedDate->setText(
        tr("Published: %1")
            .arg(QLocale::system().toString(parsed.toLocalTime().date(), QLocale::ShortFormat)));
    ui->labelPublishedDate->setVisible(true);
}

void UpdateDialog::setUpdateURL(const QUrl& url)
{
    if (!AutoUpdater::isStrictHttpsUrl(url)) {
        _url.clear();
        ui->pushButtonDownload->setEnabled(false);
        ui->pushButtonDownload->setToolTip(QString());
        qWarning() << "Rejected unsafe update download URL:" << url;
        return;
    }

    _url = url;
    ui->pushButtonDownload->setEnabled(true);
    ui->pushButtonDownload->setToolTip(
        tr("Open %1 in your web browser").arg(url.toString(QUrl::FullyEncoded)));
}

void UpdateDialog::on_pushButtonDownload_clicked()
{
    // Defense-in-depth scheme check immediately before handing `_url` to the OS shell;
    // blocks `file://`, `javascript:`, `smb://`, and `http://` URIs unconditionally.
    if (!AutoUpdater::isStrictHttpsUrl(_url)) {
        qWarning() << "Blocked non-HTTPS download URL launch:" << _url;
        return;
    }
    QDesktopServices::openUrl(_url);
    accept();
}

void UpdateDialog::on_pushButtonLater_clicked()
{
    reject();
}
