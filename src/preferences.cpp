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

#include "preferences.h"

#include <algorithm>
#include <cmath>

#include <QByteArray>
#include <QColor>
#include <QCoreApplication>
#include <QDate>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QLatin1Char>
#include <QLatin1String>
#include <QLatin1StringView>
#include <QSettings>
#include <QString>
#include <QStringList>
#include <QTime>
#include <QVariant>
#include <Qt>
#include <QtGlobal>

#include "core/viewportcamera.h"
#include "palette.h"

namespace {

// Zoom factors are logical screen px per C64 px (1.0 == "100%"). The legacy
// int keys stored percentages where 100 meant a 2.0 scale.
constexpr double kDefaultZoomFactor = 2.0;
constexpr double kLegacyPercentToFactor = 2.0 / 100.0;

constexpr QLatin1StringView kCharsetZoomFactorKey("UI/charsetZoomFactor");
constexpr QLatin1StringView kTilesetZoomFactorKey("UI/tilesetZoomFactor");
constexpr QLatin1StringView kMapZoomFactorKey("UI/mapZoomFactor");
constexpr QLatin1StringView kLegacyCharsetZoomKey("UI/charsetZoom");
constexpr QLatin1StringView kLegacyTilesetZoomKey("UI/tilesetZoom");
constexpr QLatin1StringView kLegacyMapZoomKey("UI/mapZoom");
constexpr QLatin1StringView kSnapZoomToPixelsKey("UI/snapZoomToPixels");
constexpr QLatin1StringView kSavedLayoutsGroup("UI/layouts");
constexpr QLatin1StringView kViceRipPresetsGroup("ViceRipPresets");

// Returns true when `name` is a non-empty flat QSettings key without path
// separators (`/` or `\`).
[[nodiscard]] bool IsValidNamedGroupKey(const QString& name)
{
    return !name.isEmpty()
        && !name.contains(QLatin1Char('/'))
        && !name.contains(QLatin1Char('\\'));
}

// Lists sorted child keys inside `group` in `settings`.
[[nodiscard]] QStringList ListNamedGroupKeys(QSettings& settings, QLatin1StringView group)
{
    settings.beginGroup(group);
    QStringList names = settings.childKeys();
    settings.endGroup();
    names.sort(Qt::CaseInsensitive);
    return names;
}

// Stores `payload` under trimmed `name` inside `group` when the key is valid.
void SaveNamedGroupBlob(
    QSettings& settings,
    QLatin1StringView group,
    const QString& name,
    const QByteArray& payload)
{
    const QString trimmed_name = name.trimmed();
    if (!IsValidNamedGroupKey(trimmed_name)) {
        return;
    }
    settings.beginGroup(group);
    settings.setValue(trimmed_name, payload);
    settings.endGroup();
}

// Loads a stored QByteArray blob under trimmed `name` inside `group`, or empty
// if invalid/absent.
[[nodiscard]] QByteArray GetNamedGroupBlob(
    QSettings& settings,
    QLatin1StringView group,
    const QString& name)
{
    const QString trimmed_name = name.trimmed();
    if (!IsValidNamedGroupKey(trimmed_name)) {
        return { };
    }
    settings.beginGroup(group);
    const QByteArray payload = settings.value(trimmed_name).toByteArray();
    settings.endGroup();
    return payload;
}

// Removes trimmed `name` from `group` when the key is valid.
void DeleteNamedGroupBlob(
    QSettings& settings,
    QLatin1StringView group,
    const QString& name)
{
    const QString trimmed_name = name.trimmed();
    if (!IsValidNamedGroupKey(trimmed_name)) {
        return;
    }
    settings.beginGroup(group);
    settings.remove(trimmed_name);
    settings.endGroup();
}

// Returns the QSettings key storing the last-used folder for `kind`.
[[nodiscard]] QString DirectoryKeyForKind(Preferences::FileDialogKind kind)
{
    switch (kind) {
    case Preferences::FileDialogKind::Project:
        return QStringLiteral("dir/project");
    case Preferences::FileDialogKind::Export:
        return QStringLiteral("dir/export");
    case Preferences::FileDialogKind::Image:
        return QStringLiteral("dir/image");
    case Preferences::FileDialogKind::Binary:
        return QStringLiteral("dir/binary");
    case Preferences::FileDialogKind::Snapshot:
        return QStringLiteral("dir/snapshot");
    case Preferences::FileDialogKind::Koala:
        return QStringLiteral("dir/koala");
    case Preferences::FileDialogKind::Font:
        return QStringLiteral("dir/font");
    }
    return QStringLiteral("dir/lastdir");
}

// Clamps `zoom` to the camera range, mapping non-finite values to the default.
[[nodiscard]] double SanitizeZoomFactor(double zoom)
{
    if (!std::isfinite(zoom)) {
        return kDefaultZoomFactor;
    }
    return std::clamp(zoom, ViewportCamera::kMinZoom, ViewportCamera::kMaxZoom);
}

// Reads a zoom factor, migrating a legacy percentage key (e.g. `UI/mapZoom = 100`
// becomes `2.0`) when the factor key has never been written.
[[nodiscard]] double ReadZoomFactor(const QSettings& settings, QLatin1StringView factor_key, QLatin1StringView legacy_key)
{
    if (settings.contains(factor_key)) {
        return SanitizeZoomFactor(settings.value(factor_key).toDouble());
    }
    if (settings.contains(legacy_key)) {
        return SanitizeZoomFactor(settings.value(legacy_key).toDouble() * kLegacyPercentToFactor);
    }
    return kDefaultZoomFactor;
}

// Persists a sanitized zoom factor under `factor_key`.
void WriteZoomFactor(QSettings& settings, QLatin1StringView factor_key, double zoom)
{
    settings.setValue(factor_key, SanitizeZoomFactor(zoom));
}

} // namespace

Preferences* Preferences::_instance = nullptr;

Preferences& Preferences::getInstance()
{
    if (_instance == nullptr) {
        _instance = new Preferences();
        static bool post_routine_registered = false;
        if (!post_routine_registered) {
            qAddPostRoutine(&Preferences::deleteInstance);
            post_routine_registered = true;
        }
    }
    return *_instance;
}

void Preferences::deleteInstance()
{
    delete _instance;
    _instance = nullptr;
}

void Preferences::setGridColor(const QColor& color)
{
    if (!color.isValid() || _gridColor == color) {
        return;
    }
    _gridColor = color;
    const QVariant variant_color = color;
    _settings.setValue(QLatin1String("UI/gridColor"), variant_color);
    emit gridColorChanged(color);
}

QColor Preferences::getGridColor() const
{
    return _gridColor;
}

void Preferences::setOpenLastFiles(bool enabled)
{
    _settings.setValue(QLatin1String("Startup/OpenLastFiles"), enabled);
}

bool Preferences::getOpenLastFiles() const
{
    return _settings.value(QLatin1String("Startup/OpenLastFiles"), true).toBool();
}

void Preferences::setCheckUpdates(bool enabled)
{
    _settings.setValue(QLatin1String("Install/CheckForUpdates"), enabled);
}

bool Preferences::getCheckUpdates() const
{
    return _settings.value(QLatin1String("Install/CheckForUpdates"), true).toBool();
}

void Preferences::setLastUpdateCheckDate(const QDateTime& date)
{
    const QLatin1String key("Install/LastUpdateCheckDate");
    if (!date.isValid()) {
        _settings.remove(key);
        return;
    }
    _settings.setValue(key, date);
}

QDateTime Preferences::getLastUpdateCheckDate() const
{
    const QDateTime fallback(QDate(2015, 1, 1), QTime(0, 0));
    const QDateTime stored = _settings.value(
                                          QLatin1String("Install/LastUpdateCheckDate"),
                                          fallback)
                                 .toDateTime();
    return stored.isValid() ? stored : fallback;
}

int Preferences::getLastTimeUpdateCheck() const
{
    const QDateTime now = QDateTime::currentDateTime();
    const QDateTime last_check_time = getLastUpdateCheckDate();
    const qint64 days_elapsed = last_check_time.daysTo(now);
    return static_cast<int>(std::clamp<qint64>(days_elapsed, 0, 36500));
}

bool Preferences::hasCheckedForUpdates() const
{
    const QLatin1String key("Install/LastUpdateCheckDate");
    return _settings.contains(key) && _settings.value(key).toDateTime().isValid();
}

void Preferences::setMainWindowGeometry(const QByteArray& geometry)
{
    _settings.setValue(QLatin1String("MainWindow/geometry"), geometry);
}

QByteArray Preferences::getMainWindowGeometry() const
{
    return _settings.value(QLatin1String("MainWindow/geometry")).toByteArray();
}

void Preferences::setMainWindowState(const QByteArray& state)
{
    _settings.setValue(QLatin1String("MainWindow/windowState"), state);
}

QByteArray Preferences::getMainWindowState() const
{
    return _settings.value(QLatin1String("MainWindow/windowState")).toByteArray();
}

void Preferences::setPalette(int palette)
{
    const int clamped_palette = std::clamp(palette, 0, Palette::kPaletteCount - 1);
    _settings.setValue(QLatin1String("palette"), clamped_palette);
}

int Preferences::getPalette() const
{
    const int raw_palette = _settings.value(QLatin1String("palette"), 0).toInt();
    return std::clamp(raw_palette, 0, Palette::kPaletteCount - 1);
}

void Preferences::setRecentFiles(const QStringList& filenames)
{
    _settings.setValue(QLatin1String("recentFiles/fileNames"), filenames);
}

QStringList Preferences::getRecentFiles() const
{
    return _settings.value(QLatin1String("recentFiles/fileNames")).toStringList();
}

void Preferences::setSessionFiles(const QStringList& filenames)
{
    _settings.setValue(QLatin1String("sessionFiles/fileNames"), filenames);
}

QStringList Preferences::getSessionFiles() const
{
    return _settings.value(QLatin1String("sessionFiles/fileNames")).toStringList();
}

void Preferences::setLastUsedDirectory(const QString& path)
{
    _settings.setValue(QLatin1String("dir/lastdir"), path);
}

QString Preferences::getLastUsedDirectory() const
{
    return _settings.value(QLatin1String("dir/lastdir"), QDir::homePath()).toString();
}

void Preferences::setLastDirectory(FileDialogKind kind, const QString& path)
{
    if (path.isEmpty()) {
        return;
    }
    _settings.setValue(DirectoryKeyForKind(kind), path);
    setLastUsedDirectory(path);
}

QString Preferences::getLastDirectory(FileDialogKind kind) const
{
    const QString category_directory = _settings.value(DirectoryKeyForKind(kind)).toString();
    return category_directory.isEmpty() ? getLastUsedDirectory() : category_directory;
}

void Preferences::setLastUsedOpenFilter(const QString& filter)
{
    _settings.setValue(QLatin1String("dir/lastUsedOpenFilter"), filter);
}

QString Preferences::getLastUsedOpenFilter() const
{
    return _settings.value(QLatin1String("dir/lastUsedOpenFilter")).toString();
}

void Preferences::setServerIPAddress(const QString& ip_address)
{
    _settings.setValue(QLatin1String("server/ipaddress"), ip_address);
}

QString Preferences::getServerIPAddress() const
{
    return _settings.value(QLatin1String("server/ipaddress"), QStringLiteral("10.0.1.64")).toString();
}

void Preferences::setCharsetGridVisible(bool visible)
{
    _settings.setValue(QLatin1String("UI/charsetGrid"), visible);
}

bool Preferences::getCharsetGridVisible() const
{
    return _settings.value(QLatin1String("UI/charsetGrid"), false).toBool();
}

void Preferences::setTilesetGridVisible(bool visible)
{
    _settings.setValue(QLatin1String("UI/tilesetGrid"), visible);
}

bool Preferences::getTilesetGridVisible() const
{
    return _settings.value(QLatin1String("UI/tilesetGrid"), false).toBool();
}

void Preferences::setMapGridVisible(bool visible)
{
    _settings.setValue(QLatin1String("UI/mapGrid"), visible);
}

bool Preferences::getMapGridVisible() const
{
    return _settings.value(QLatin1String("UI/mapGrid"), false).toBool();
}

void Preferences::setMapScreenGridVisible(bool visible)
{
    _settings.setValue(QLatin1String("UI/mapScreenGrid"), visible);
}

bool Preferences::getMapScreenGridVisible() const
{
    return _settings.value(QLatin1String("UI/mapScreenGrid"), false).toBool();
}

void Preferences::setMapMinimapVisible(bool visible)
{
    _settings.setValue(QLatin1String("UI/mapMinimap"), visible);
}

bool Preferences::getMapMinimapVisible() const
{
    return _settings.value(QLatin1String("UI/mapMinimap"), true).toBool();
}

void Preferences::setCharsetZoomFactor(double zoom)
{
    WriteZoomFactor(_settings, kCharsetZoomFactorKey, zoom);
}

double Preferences::getCharsetZoomFactor() const
{
    return ReadZoomFactor(_settings, kCharsetZoomFactorKey, kLegacyCharsetZoomKey);
}

void Preferences::setTilesetZoomFactor(double zoom)
{
    WriteZoomFactor(_settings, kTilesetZoomFactorKey, zoom);
}

double Preferences::getTilesetZoomFactor() const
{
    return ReadZoomFactor(_settings, kTilesetZoomFactorKey, kLegacyTilesetZoomKey);
}

void Preferences::setMapZoomFactor(double zoom)
{
    WriteZoomFactor(_settings, kMapZoomFactorKey, zoom);
}

double Preferences::getMapZoomFactor() const
{
    return ReadZoomFactor(_settings, kMapZoomFactorKey, kLegacyMapZoomKey);
}

void Preferences::setSnapZoomToPixels(bool enabled)
{
    if (_snapZoomToPixels == enabled) {
        return;
    }
    _snapZoomToPixels = enabled;
    _settings.setValue(kSnapZoomToPixelsKey, enabled);
    emit snapZoomToPixelsChanged(enabled);
}

bool Preferences::getSnapZoomToPixels() const
{
    return _snapZoomToPixels;
}

QStringList Preferences::getSavedLayoutNames() const
{
    return ListNamedGroupKeys(_settings, kSavedLayoutsGroup);
}

void Preferences::saveNamedLayout(const QString& name, const QByteArray& state)
{
    SaveNamedGroupBlob(_settings, kSavedLayoutsGroup, name, state);
}

QByteArray Preferences::getNamedLayout(const QString& name) const
{
    return GetNamedGroupBlob(_settings, kSavedLayoutsGroup, name);
}

void Preferences::deleteNamedLayout(const QString& name)
{
    DeleteNamedGroupBlob(_settings, kSavedLayoutsGroup, name);
}

void Preferences::setPaletteLuminanceOrder(bool enabled)
{
    _settings.setValue(QLatin1String("UI/paletteLuminanceOrder"), enabled);
}

bool Preferences::getPaletteLuminanceOrder() const
{
    return _settings.value(QLatin1String("UI/paletteLuminanceOrder"), false).toBool();
}

void Preferences::setCrtPreviewEnabled(bool enabled)
{
    _settings.setValue(QLatin1String("UI/crtPreview"), enabled);
}

bool Preferences::getCrtPreviewEnabled() const
{
    return _settings.value(QLatin1String("UI/crtPreview"), false).toBool();
}

void Preferences::setCustomVplPath(const QString& path)
{
    _settings.setValue(QLatin1String("palette/customVplPath"), path);
}

QString Preferences::getCustomVplPath() const
{
    return _settings.value(QLatin1String("palette/customVplPath")).toString();
}

void Preferences::setExternalCommandName(const QString& name)
{
    _settings.setValue(QLatin1String("externalCommand/name"), name);
}

QString Preferences::getExternalCommandName() const
{
    return _settings.value(QLatin1String("externalCommand/name"), QStringLiteral("Build & Run")).toString();
}

void Preferences::setExternalCommandLine(const QString& command_line)
{
    _settings.setValue(QLatin1String("externalCommand/commandLine"), command_line);
}

QString Preferences::getExternalCommandLine() const
{
    return _settings.value(QLatin1String("externalCommand/commandLine")).toString();
}

void Preferences::setExternalCommandWorkDir(const QString& working_directory)
{
    _settings.setValue(QLatin1String("externalCommand/workDir"), working_directory);
}

QString Preferences::getExternalCommandWorkDir() const
{
    return _settings.value(QLatin1String("externalCommand/workDir"), QStringLiteral("%projectdir")).toString();
}

void Preferences::setExternalCommandSaveBefore(bool enabled)
{
    _settings.setValue(QLatin1String("externalCommand/saveBefore"), enabled);
}

bool Preferences::getExternalCommandSaveBefore() const
{
    return _settings.value(QLatin1String("externalCommand/saveBefore"), true).toBool();
}

void Preferences::setExternalCommandExportBefore(bool enabled)
{
    _settings.setValue(QLatin1String("externalCommand/exportBefore"), enabled);
}

bool Preferences::getExternalCommandExportBefore() const
{
    return _settings.value(QLatin1String("externalCommand/exportBefore"), true).toBool();
}

QStringList Preferences::getViceRipPresetNames() const
{
    return ListNamedGroupKeys(_settings, kViceRipPresetsGroup);
}

void Preferences::saveViceRipPreset(const QString& name, const QByteArray& json_payload)
{
    SaveNamedGroupBlob(_settings, kViceRipPresetsGroup, name, json_payload);
}

QByteArray Preferences::getViceRipPreset(const QString& name) const
{
    return GetNamedGroupBlob(_settings, kViceRipPresetsGroup, name);
}

void Preferences::deleteViceRipPreset(const QString& name)
{
    DeleteNamedGroupBlob(_settings, kViceRipPresetsGroup, name);
}

void Preferences::setViceDialogGeometry(const QByteArray& geometry)
{
    _settings.setValue(QLatin1String("vice/dialogGeometry"), geometry);
}

QByteArray Preferences::getViceDialogGeometry() const
{
    return _settings.value(QLatin1String("vice/dialogGeometry")).toByteArray();
}

Preferences::Preferences()
    : _settings(QStringLiteral("RetroMoe"), QStringLiteral("VChar64"))
{
    const QColor stored_grid_color = _settings.value(QLatin1String("UI/gridColor"), QColor(0, 128, 0)).value<QColor>();
    _gridColor = stored_grid_color.isValid() ? stored_grid_color : QColor(0, 128, 0);
    _snapZoomToPixels = _settings.value(kSnapZoomToPixelsKey, true).toBool();
    qDebug() << _settings.fileName();
}

Preferences::~Preferences()
{
    if (_instance == this) {
        _instance = nullptr;
    }
}
