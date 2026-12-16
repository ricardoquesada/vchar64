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

#ifndef VCHAR64_PREFERENCES_H_
#define VCHAR64_PREFERENCES_H_

#include <QColor>
#include <QDateTime>
#include <QObject>
#include <QSettings>

// Process-wide QSettings persistence singleton storing UI layout, recent and
// session files, active C64 palette selection, update-check timestamps, and
// live-preview host configuration.
//
// Isolates all platform QSettings (RetroMoe / VChar64) I/O inside the
// top-level vchar64 GUI target so headless vchar64_core (Palette, State,
// importers, exporters) and vchar64_net (ServerPreview) never touch global
// disk settings during unit tests or CLI operations.
class Preferences : public QObject {
    Q_OBJECT

public:
    // File dialog category for independent last-visited folder persistence.
    enum class FileDialogKind {
        Project,
        Export,
        Image,
        Binary,
        Snapshot,
        Koala,
        Font,
    };

    static Preferences& getInstance();
    // Destroys the singleton instance before QCoreApplication teardown.
    static void deleteInstance();

    Preferences(const Preferences&) = delete;
    void operator=(const Preferences&) = delete;

    void setGridColor(const QColor& color);
    [[nodiscard]] QColor getGridColor() const;

    void setOpenLastFiles(bool enableIt);
    [[nodiscard]] bool getOpenLastFiles() const;

    void setCheckUpdates(bool enableIt);
    [[nodiscard]] bool getCheckUpdates() const;

    void setLastUpdateCheckDate(const QDateTime& date);
    [[nodiscard]] QDateTime getLastUpdateCheckDate() const;
    [[nodiscard]] int getLastTimeUpdateCheck() const;
    [[nodiscard]] bool hasCheckedForUpdates() const;

    void setMainWindowGeometry(const QByteArray& geometry);
    [[nodiscard]] QByteArray getMainWindowGeometry() const;
    void setMainWindowState(const QByteArray& state);
    [[nodiscard]] QByteArray getMainWindowState() const;

    void setPalette(int palette);
    [[nodiscard]] int getPalette() const;

    void setRecentFiles(const QStringList& filenames);
    [[nodiscard]] QStringList getRecentFiles() const;

    void setSessionFiles(const QStringList& filenames);
    [[nodiscard]] QStringList getSessionFiles() const;

    void setLastUsedDirectory(const QString& path);
    [[nodiscard]] QString getLastUsedDirectory() const;
    // Persists the last directory for kind and updates the general fallback
    // directory.
    void setLastDirectory(FileDialogKind kind, const QString& path);
    // Returns the last directory for kind, falling back to
    // getLastUsedDirectory().
    [[nodiscard]] QString getLastDirectory(FileDialogKind kind) const;

    void setLastUsedOpenFilter(const QString& filter);
    [[nodiscard]] QString getLastUsedOpenFilter() const;

    void setServerIPAddress(const QString& ipaddress);
    [[nodiscard]] QString getServerIPAddress() const;

    void setCharsetGridVisible(bool visible);
    [[nodiscard]] bool getCharsetGridVisible() const;
    void setTilesetGridVisible(bool visible);
    [[nodiscard]] bool getTilesetGridVisible() const;
    void setMapGridVisible(bool visible);
    [[nodiscard]] bool getMapGridVisible() const;
    void setMapScreenGridVisible(bool visible);
    [[nodiscard]] bool getMapScreenGridVisible() const;
    void setMapMinimapVisible(bool visible);
    [[nodiscard]] bool getMapMinimapVisible() const;

    // Charset dock magnification (logical px per C64 px); migrates legacy
    // UI/charsetZoom percentages.
    void setCharsetZoomFactor(double zoom);
    [[nodiscard]] double getCharsetZoomFactor() const;
    // Tileset dock magnification (logical px per C64 px); migrates legacy
    // UI/tilesetZoom percentages.
    void setTilesetZoomFactor(double zoom);
    [[nodiscard]] double getTilesetZoomFactor() const;
    // Map canvas magnification (logical px per C64 px); migrates legacy
    // UI/mapZoom percentages.
    void setMapZoomFactor(double zoom);
    [[nodiscard]] double getMapZoomFactor() const;

    // Controls whether zoom snaps to whole device pixels after a gesture ends
    // (default true).
    void setSnapZoomToPixels(bool enabled);
    [[nodiscard]] bool getSnapZoomToPixels() const;

    // Returns sorted names of user-saved dock layouts stored in QSettings.
    [[nodiscard]] QStringList getSavedLayoutNames() const;
    // Saves a QMainWindow::saveState() blob under name.
    void saveNamedLayout(const QString& name, const QByteArray& state);
    // Loads the QMainWindow::saveState() blob saved under name, or empty if
    // absent.
    [[nodiscard]] QByteArray getNamedLayout(const QString& name) const;
    // Deletes the saved layout name from QSettings.
    void deleteNamedLayout(const QString& name);

    void setPaletteLuminanceOrder(bool enabled);
    [[nodiscard]] bool getPaletteLuminanceOrder() const;

    void setCrtPreviewEnabled(bool enabled);
    [[nodiscard]] bool getCrtPreviewEnabled() const;

    void setCustomVplPath(const QString& path);
    [[nodiscard]] QString getCustomVplPath() const;

    void setViceMonitorHost(const QString& host);
    [[nodiscard]] QString getViceMonitorHost() const;
    void setViceMonitorPort(int port);
    [[nodiscard]] int getViceMonitorPort() const;

    void setExternalCommandName(const QString& name);
    [[nodiscard]] QString getExternalCommandName() const;
    void setExternalCommandLine(const QString& commandLine);
    [[nodiscard]] QString getExternalCommandLine() const;
    void setExternalCommandWorkDir(const QString& dir);
    [[nodiscard]] QString getExternalCommandWorkDir() const;
    void setExternalCommandSaveBefore(bool enabled);
    [[nodiscard]] bool getExternalCommandSaveBefore() const;
    void setExternalCommandExportBefore(bool enabled);
    [[nodiscard]] bool getExternalCommandExportBefore() const;

    // Returns sorted names of user-saved VICE snapshot rip presets.
    [[nodiscard]] QStringList getViceRipPresetNames() const;
    // Persists a JSON-encoded VICE rip preset under name.
    void saveViceRipPreset(const QString& name, const QByteArray& jsonPayload);
    // Loads a JSON-encoded VICE rip preset saved under name, or empty if
    // absent.
    [[nodiscard]] QByteArray getViceRipPreset(const QString& name) const;
    // Removes a saved VICE rip preset by name.
    void deleteViceRipPreset(const QString& name);

    // Persists the last opened VICE .vsf snapshot file path for quick
    // re-import.
    void setLastViceSnapshotPath(const QString& path);
    // Returns the last opened VICE .vsf snapshot file path, or empty if unset.
    [[nodiscard]] QString getLastViceSnapshotPath() const;

    // Persists the VICE Snapshot Studio dialog geometry
    // (QWidget::saveGeometry()).
    void setViceDialogGeometry(const QByteArray& geometry);
    // Returns the persisted VICE Snapshot Studio dialog geometry, or empty if
    // unset.
    [[nodiscard]] QByteArray getViceDialogGeometry() const;

    // Persists whether the VICE Snapshot Studio Smart Discovery sidebar is
    // visible (default true).
    void setViceSidebarVisible(bool visible);
    // Returns whether the VICE Snapshot Studio Smart Discovery sidebar is
    // visible (default true).
    [[nodiscard]] bool getViceSidebarVisible() const;

signals:
    void gridColorChanged(const QColor& color);
    // Emitted by setSnapZoomToPixels() when the value actually changes.
    void snapZoomToPixelsChanged(bool enabled);

private:
    Preferences();
    ~Preferences() override;

    static Preferences* _instance;

    mutable QSettings _settings;
};

#endif // VCHAR64_PREFERENCES_H_
