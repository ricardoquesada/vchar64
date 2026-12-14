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

/**
 * @file materialpalette.h
 * @brief Named and color-coded 16-entry C64 character material definitions (`vchar64_core`).
 *
 * Supplies human-readable names, Material Vision overlay colors, and ASM/C macro
 * identifiers for the 16 4-bit character material IDs (`0..15`) stored on `State`.
 */

#pragma once

#include <array>
#include <cstdint>

#include <QByteArray>
#include <QColor>
#include <QString>

namespace vchar64 {

/** @brief Name and Material Vision display color for one 4-bit character material ID (`0..15`). */
struct MaterialDefinition {
    QString name;
    QColor color;

    [[nodiscard]] bool operator==(const MaterialDefinition& other) const noexcept
    {
        return name == other.name && color == other.color;
    }

    [[nodiscard]] bool operator!=(const MaterialDefinition& other) const noexcept
    {
        return !(*this == other);
    }
};

/**
 * @brief Complete 16-entry palette (`0..15`) for character collision/material IDs.
 *
 * Material `0` defaults to transparent (`alpha == 0`) with an empty name so
 * unmarked characters remain uncluttered in Material Vision mode. Materials
 * `1..5` carry common game presets (`Solid`, `Platform`, `Hazard`, `Water`,
 * `Ladder`), and `6..15` carry distinct high-contrast overlay colors.
 */
struct MaterialPalette {
    static constexpr int kMaterialCount = 16;
    static constexpr int kMaxNameLength = 32;

    std::array<MaterialDefinition, kMaterialCount> entries;

    MaterialPalette();

    /** @brief Returns the canonical default 16-entry material palette. */
    [[nodiscard]] static MaterialPalette makeDefault();

    /** @brief Sanitizes a material name to printable ASCII (`0x20..0x7E`), trimmed, `<= 32` chars. */
    [[nodiscard]] static QString sanitizeName(const QString& rawName);

    /**
     * @brief Converts material `id`'s name into a valid uppercase ASM/C identifier
     *        prefixed with `MAT_` (e.g. `"One-Way"` -> `"MAT_ONE_WAY"`), or empty if unnamed.
     */
    [[nodiscard]] QString macroIdentifier(int id) const;

    /** @brief Returns the Material Vision overlay color for `id & 0x0F`. */
    [[nodiscard]] QColor colorForId(int id) const noexcept;

    /** @brief Returns the sanitized name for `id & 0x0F` (may be empty). */
    [[nodiscard]] QString nameForId(int id) const;

    /** @brief Returns true when every entry equals `makeDefault()`. */
    [[nodiscard]] bool isDefault() const noexcept;

    /** @brief Returns true when at least one material ID (`0..15`) has a non-empty name. */
    [[nodiscard]] bool hasAnyNamedMaterial() const noexcept;

    /** @brief Serializes the palette into a v6 `"MTNM"` metadata chunk payload. */
    [[nodiscard]] QByteArray serializeChunk() const;

    /** @brief Parses a v6 `"MTNM"` metadata chunk payload into `outPalette`. */
    [[nodiscard]] static bool deserializeChunk(const QByteArray& payload, MaterialPalette* outPalette);

    [[nodiscard]] bool operator==(const MaterialPalette& other) const noexcept
    {
        return entries == other.entries;
    }

    [[nodiscard]] bool operator!=(const MaterialPalette& other) const noexcept
    {
        return !(*this == other);
    }
};

} // namespace vchar64
