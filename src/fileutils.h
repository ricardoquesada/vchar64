/****************************************************************************
Copyright 2015-2026 Ricardo Quesada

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

#ifndef VCHAR64_FILEUTILS_H_
#define VCHAR64_FILEUTILS_H_

#include <QList>
#include <QString>
#include <QStringList>
#include <QUrl>

// Cross-platform path display and extension-manipulation utilities.
class FileUtils {
public:
    // Action that `MainWindow` should take for a dropped file.
    enum class DropAction {
        Open, // Load directly via `MainWindow::openFile()`.
        ImportKoala, // Open the Koala import dialog pre-loaded with the file.
        ImportViceSnapshot, // Open the VICE snapshot import dialog pre-loaded with the file.
        ImportImage, // Open the image import dialog pre-loaded with the file.
        ImportFont, // Open the TTF/OTF font import dialog pre-loaded with the file.
    };

    // A dropped local file paired with the action chosen for it.
    struct DroppedFile {
        QString path;
        DropAction action = DropAction::Open;

        bool operator==(const DroppedFile&) const = default;
    };

    // Shortens `filename` inside the user's home directory (`~` or `~/...`) on
    // Unix while enforcing directory-component boundaries so sibling prefixes
    // (for example, `/Users/alice_smith` when `HOME=/Users/alice`) are never
    // corrupted. Returns a native-separator path shortened with `~` when inside
    // `QDir::homePath()`.
    [[nodiscard]] static QString getShortNativePath(const QString& filename);

    // Replaces or appends `newExtension` (with or without a leading `.`) on
    // `filename` while preserving multi-dot stems (`QFileInfo::completeBaseName()`)
    // and bare filenames (for example, `"untitled"` -> `"untitled.bin"` without
    // prepending `"./"`). An empty `newExtension` strips the final extension.
    [[nodiscard]] static QString replaceExtension(
        const QString& filename,
        const QString& newExtension);

    // Inserts `suffix` immediately before the final file extension of `path`
    // (preserving multi-dot stems and root `/` paths), or appends it when
    // `path` has no extension.
    [[nodiscard]] static QString appendSuffixBeforeExtension(
        const QString& path,
        const QString& suffix);

    // Classifies dropped `urls` (from `QMimeData::urls()`) by case-insensitive
    // extension into open or import actions:
    //
    // - Open: `.vchar64proj`, `.raw`, `.bin`, `.fnt`, `.prg`, `.64c`, `.ctm`.
    // - ImportKoala: `.koa`, `.kla`.
    // - ImportViceSnapshot: `.vsf`.
    // - ImportImage: `.png`, `.bmp`, `.jpg`, `.jpeg`, `.gif`, `.webp`.
    // - ImportFont: `.ttf`, `.otf`.
    //
    // Any other extension is rejected because `State::openFile()` would
    // silently load it as raw bytes. Non-local URLs, directories, missing
    // files, and duplicates are dropped too.
    //
    // Returns files to process with their actions, or an empty list if nothing
    // in the drop is supported. Entries are ordered with all `Open` items
    // first, followed by imports, preserving drop order within each group.
    // Opening is non-interactive, while each import shows a modal dialog.
    //
    // Example: `{pic.koa, https://x/b.prg, level.ctm, notes.txt}` ->
    // `{{level.ctm, Open}, {pic.koa, ImportKoala}}`.
    [[nodiscard]] static QList<DroppedFile> classifyDroppedFiles(const QList<QUrl>& urls);

    // Returns `true` when `path` has a directly openable project/binary suffix
    // (`.vchar64proj`, `.raw`, `.bin`, `.fnt`, `.prg`, `.64c`, `.ctm`) and is
    // not an untitled placeholder or Qt resource (`:/...`).
    //
    // Used by session persistence and startup restore so raster images
    // (`.png`/`.jpg`), Koala dumps (`.koa`/`.kla`), VICE snapshots (`.vsf`),
    // and fonts (`.ttf`/`.otf`) are never fed to `State::openFile()` as raw
    // charset bytes on next launch.
    [[nodiscard]] static bool isDirectlyOpenablePath(const QString& path);

    // Filters and deduplicates `paths` (preserving order) to only directly
    // openable project/charset paths accepted by `isDirectlyOpenablePath()`.
    [[nodiscard]] static QStringList filterSessionRestorePaths(const QStringList& paths);
};

#endif // VCHAR64_FILEUTILS_H_
