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

#ifndef VCHAR64_SERVERCONNECTDIALOG_H_
#define VCHAR64_SERVERCONNECTDIALOG_H_

#include <QDialog>
#include <QString>

namespace Ui {
class ConnectDialog;
} // namespace Ui

// Modal dialog prompting for the Commodore 64 live-preview server IP address.
class ServerConnectDialog : public QDialog {
    Q_OBJECT

public:
    explicit ServerConnectDialog(QWidget* parent = nullptr);
    ~ServerConnectDialog() override;

    [[nodiscard]] QString getIPAddress() const;
    void accept() override;

private:
    void updateAcceptButtonState();

    Ui::ConnectDialog* ui = nullptr;
};

#endif // VCHAR64_SERVERCONNECTDIALOG_H_
