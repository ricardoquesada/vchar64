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

// ServerConnectDialog implementation for configuring and persisting the TCP preview host IP.

#include "serverconnectdialog.h"
#include "ui_serverconnectdialog.h"

#include <QAbstractSocket>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHostAddress>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QString>

#include "preferences.h"

namespace {

// Returns true when `text` parses strictly as a dotted-quad IPv4 address.
[[nodiscard]] bool IsValidIPv4Address(const QString& text)
{
    QHostAddress address;
    return address.setAddress(text.trimmed())
        && address.protocol() == QAbstractSocket::IPv4Protocol;
}

} // namespace

ServerConnectDialog::ServerConnectDialog(QWidget* parent)
    : QDialog(parent)
    , ui(new Ui::ConnectDialog)
{
    ui->setupUi(this);

    const QRegularExpression ip_regex(
        QStringLiteral("^(?:25[0-5]|2[0-4][0-9]|1[0-9]{2}|[1-9]?[0-9])\\."
                       "(?:25[0-5]|2[0-4][0-9]|1[0-9]{2}|[1-9]?[0-9])\\."
                       "(?:25[0-5]|2[0-4][0-9]|1[0-9]{2}|[1-9]?[0-9])\\."
                       "(?:25[0-5]|2[0-4][0-9]|1[0-9]{2}|[1-9]?[0-9])$"));
    auto* const validator = new QRegularExpressionValidator(ip_regex, this);
    ui->lineEdit->setValidator(validator);

    connect(ui->lineEdit, &QLineEdit::textChanged, this, [this](const QString&) {
        updateAcceptButtonState();
    });

    const QString ip_address = Preferences::getInstance().getServerIPAddress();
    ui->lineEdit->setText(ip_address);
    updateAcceptButtonState();
}

ServerConnectDialog::~ServerConnectDialog()
{
    delete ui;
}

QString ServerConnectDialog::getIPAddress() const
{
    return ui->lineEdit->text().trimmed();
}

void ServerConnectDialog::accept()
{
    const QString ip_address = getIPAddress();
    if (!IsValidIPv4Address(ip_address)) {
        ui->lineEdit->setFocus();
        updateAcceptButtonState();
        return;
    }

    Preferences::getInstance().setServerIPAddress(ip_address);
    QDialog::accept();
}

void ServerConnectDialog::updateAcceptButtonState()
{
    if (QPushButton* const ok_button = ui->buttonBox->button(QDialogButtonBox::Ok)) {
        ok_button->setEnabled(IsValidIPv4Address(ui->lineEdit->text()));
    }
}
