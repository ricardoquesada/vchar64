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
 * @file c64previewlayout.h
 * @brief Bounds-checked `40x25` C64 Screen RAM and `$D800` Color RAM layout builders (`vchar64_net`).
 *
 * Pure value-returning helpers shared by `ServerPreview` and headless unit tests so
 * `40x25` screen and color-RAM layouts are verified deterministically without a live socket.
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "state.h"

namespace vchar64 {

inline constexpr int kC64ScreenCols = 40;
inline constexpr int kC64ScreenRows = 25;
inline constexpr size_t kC64ScreenBytes = 1000U;

inline constexpr int kC64CharsetCols = 32;
inline constexpr int kC64CharsetRows = 8;
inline constexpr size_t kC64CharsetRegionBytes = 320U; // 8 * 40 bytes

inline constexpr int kC64TileGridCols = 32;
inline constexpr int kC64TileStartRow = 12;
inline constexpr size_t kC64TileRegionOffset = 480U; // 12 * 40 bytes
inline constexpr size_t kC64TileRegionBytes = 520U; // 13 * 40 bytes ([480..1000))

using C64ScreenBuffer = std::array<uint8_t, kC64ScreenBytes>;

/**
 * @brief Builds a bounds-checked 1,000-byte (40 x 25) C64 Screen RAM buffer.
 *
 * Layout matches `server/vchar64d.c`:
 *
 * - Initialized entirely to `0x20` (PETSCII/screen space).
 * - Rows `0..7`, columns `0..31`: raw charset indices `0..255` (`row * 32 + col`).
 * - Rows `8..11`: blank separator (`0x20`).
 * - Rows `12..24`: tileset preview wrapped at 32 columns (`col + tw > 32 -> col = 0, row += th`)
 *   and guarded by whole-tile fit bounds (`col + tw <= 40` and `row + th <= 25`).
 */
[[nodiscard]] C64ScreenBuffer buildC64PreviewScreen(const State::TileProperties& props) noexcept;

/**
 * @brief Builds a bounds-checked 1,000-byte (40 x 25) C64 Screen RAM buffer from `state`.
 *
 * Supports both `TILE_LAYOUT_FORMULA` and `TILE_LAYOUT_ARBITRARY` (`state.maxTiles()` up to
 * `1,024` tiles via `state.getTileCharIndex()`), stopping cleanly at the row-24 fit guard.
 */
[[nodiscard]] C64ScreenBuffer buildC64PreviewScreen(const State& state) noexcept;

/**
 * @brief Builds a bounds-checked 1,000-byte (40 x 25) C64 `$D800` Color RAM buffer (`0x00..0x0F`).
 *
 * - In `State::FOREGROUND_COLOR_GLOBAL` / `PER_CHAR` modes, fills all 1,000 nibbles with the
 *   masked global foreground pen color (`& 0x0FU`).
 * - In `State::FOREGROUND_COLOR_PER_TILE` / `PER_CHAR_DEF` modes, initializes unused cells to
 *   `0x08`, assigns each glyph cell in rows `0..7` (`cols 0..31`) its foreground color, and
 *   assigns each tile placed in rows `12..24` its per-tile or per-char color (`& 0x0FU`).
 */
[[nodiscard]] C64ScreenBuffer buildC64PreviewColorRam(const State& state) noexcept;

} // namespace vchar64

using vchar64::buildC64PreviewColorRam;
using vchar64::buildC64PreviewScreen;
