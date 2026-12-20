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

#include "vice_ui/vicerecipeio.h"

#include <optional>

#include <QByteArray>
#include <QCoreApplication>
#include <QFile>
#include <QFileDevice>
#include <QFileInfo>
#include <QIODevice>
#include <QSaveFile>
#include <QString>
#include <QtGlobal>

#include "core/result.h"
#include "vice/viceripper.h"

namespace vchar64::vice::ui {

namespace {

    constexpr qint64 kMaxRecipeFileBytes = 1024 * 1024;

} // namespace

bool WriteViceRipRecipeFile(const QString& filepath, const ViceRipRecipe& recipe)
{
    if (filepath.isEmpty()) {
        return false;
    }
    const bool compact_json = false;
    const QByteArray payload = SerializeViceRipRecipeJson(recipe, compact_json);
    QSaveFile file(filepath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        return false;
    }
    const qint64 written = file.write(payload);
    if (written != payload.size() || file.error() != QFileDevice::NoError) {
        file.cancelWriting();
        return false;
    }
    return file.commit();
}

std::optional<ViceRipRecipe> ReadViceRipRecipeFile(const QString& filepath, QString* error_message)
{
    if (filepath.isEmpty()) {
        if (error_message != nullptr) {
            *error_message = QCoreApplication::translate("ImportVICEDialog", "Recipe file path is empty.");
        }
        return std::nullopt;
    }
    const QFileInfo file_info(filepath);
    if (!file_info.exists() || !file_info.isFile()) {
        if (error_message != nullptr) {
            *error_message = QCoreApplication::translate("ImportVICEDialog", "Recipe file path is not a regular file.");
        }
        return std::nullopt;
    }
    if (file_info.size() > kMaxRecipeFileBytes) {
        if (error_message != nullptr) {
            *error_message = QCoreApplication::translate(
                "ImportVICEDialog",
                "Recipe file exceeds the maximum supported size of 1 MiB (%1 bytes).")
                                 .arg(file_info.size());
        }
        return std::nullopt;
    }

    QFile file(filepath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error_message != nullptr) {
            *error_message = QCoreApplication::translate("ImportVICEDialog", "Could not open recipe file: %1")
                                 .arg(file.errorString());
        }
        return std::nullopt;
    }
    const QByteArray payload = file.read(kMaxRecipeFileBytes + 1);
    const bool read_failed = (file.error() != QFileDevice::NoError);
    const QString read_error = file.errorString();
    file.close();
    if (read_failed) {
        if (error_message != nullptr) {
            *error_message = QCoreApplication::translate("ImportVICEDialog", "Could not read recipe file: %1")
                                 .arg(read_error);
        }
        return std::nullopt;
    }
    if (payload.size() > kMaxRecipeFileBytes) {
        if (error_message != nullptr) {
            *error_message = QCoreApplication::translate(
                "ImportVICEDialog",
                "Recipe file exceeds the maximum supported size of 1 MiB (%1 bytes).")
                                 .arg(payload.size());
        }
        return std::nullopt;
    }

    const Result<ViceRipRecipe> parsed = DeserializeViceRipRecipeJson(payload);
    if (!parsed.isOk()) {
        if (error_message != nullptr) {
            *error_message = parsed.error().detail;
        }
        return std::nullopt;
    }
    return parsed.value();
}

} // namespace vchar64::vice::ui
