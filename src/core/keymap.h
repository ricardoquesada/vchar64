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

#ifndef VCHAR64_CORE_KEYMAP_H_
#define VCHAR64_CORE_KEYMAP_H_

// Expanded Text Mode key maps (C64 Upper/Lower, PETSCII, Atari, ASCII, and
// user-defined tables).

#include <array>
#include <cstdint>

#include <QByteArray>
#include <QString>

namespace vchar64 {

// Built-in and user-defined ASCII-to-screen-code key maps for Map Text Mode.
enum class KeyMapPreset : uint8_t {
    // C64 Uppercase/Graphics screen codes (default).
    kC64UpperScreen = 0,
    // C64 Lowercase/Uppercase screen codes (`a-z` -> 1..26, `A-Z` -> 65..90).
    kC64LowerScreen = 1,
    // Raw PETSCII unshifted byte values.
    kPetsciiUnshifted = 2,
    // Raw PETSCII shifted byte values (`A-Z` in `$C1..$DA`).
    kPetsciiShifted = 3,
    // Atari 8-bit ANTIC internal screen codes.
    kAtari8BitInternal = 4,
    // 1:1 ASCII (useful for custom ASCII-ordered game fonts, ZX, or VDC).
    kAsciiIdentity = 5,
    // User-defined 128-entry ASCII-to-tile/screen-code table.
    kUserCustom = 6,
};

// Project Text Mode keymap configuration persisted in the v6 "KMAP" chunk.
struct KeyMapConfig {
    KeyMapPreset preset = KeyMapPreset::kC64UpperScreen;
    std::array<uint8_t, 128> customTable { };
    QString customName;

    KeyMapConfig() noexcept;

    [[nodiscard]] bool isDefault() const noexcept
    {
        return preset == KeyMapPreset::kC64UpperScreen && customName.isEmpty();
    }

    [[nodiscard]] bool operator==(const KeyMapConfig& other) const noexcept
    {
        return preset == other.preset
            && customName == other.customName
            && (preset != KeyMapPreset::kUserCustom || customTable == other.customTable);
    }

    [[nodiscard]] bool operator!=(const KeyMapConfig& other) const noexcept
    {
        return !(*this == other);
    }
};

// Returns the human-readable display name for `preset`.
[[nodiscard]] const char* KeyMapPresetDisplayName(KeyMapPreset preset) noexcept;

// Returns the full 128-entry ASCII-to-code lookup table for `preset`.
[[nodiscard]] std::array<uint8_t, 128> BuildKeyMapPresetTable(KeyMapPreset preset) noexcept;

// Maps an ASCII byte (0..255) using `config`.
[[nodiscard]] uint8_t MapAsciiWithKeyMap(const KeyMapConfig& config, uint8_t ascii) noexcept;

// Parses a simple text `.kmp` file (`<ascii_hex_or_char>=<code_hex_or_dec>`
// per line) into `outConfig`.
[[nodiscard]] bool ParseKeyMapText(const QByteArray& content, KeyMapConfig* outConfig, QString* outError = nullptr);

// Exports `config` to a human-editable `.kmp` text representation.
[[nodiscard]] QByteArray FormatKeyMapText(const KeyMapConfig& config);

// Serializes `config` into a v6 "KMAP" metadata chunk payload.
[[nodiscard]] QByteArray SerializeKeyMapChunk(const KeyMapConfig& config);

// Deserializes a v6 "KMAP" metadata chunk payload into `outConfig`.
[[nodiscard]] bool DeserializeKeyMapChunk(const QByteArray& payload, KeyMapConfig* outConfig);

} // namespace vchar64

#endif // VCHAR64_CORE_KEYMAP_H_
