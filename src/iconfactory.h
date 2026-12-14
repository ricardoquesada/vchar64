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
 * @file iconfactory.h
 * @brief HiDPI, palette-aware symbolic vector icons rendered with `QPainter`.
 *
 * Replaces legacy 22x22 raster PNGs with crisp 1x/2x vector glyphs tinted from
 * `QPalette::WindowText` (Normal and Disabled) so toolbars adapt automatically
 * to light and dark themes without requiring `Qt6::Svg`.
 */

#pragma once

#include <QIcon>
#include <QPalette>

namespace vchar64::icons {

/** @brief Symbolic toolbar and action glyphs supported by `CreateSymbolicIcon()`. */
enum class Glyph {
    NewDocument,
    OpenDocument,
    SaveDocument,
    Undo,
    Redo,
    Cut,
    Copy,
    Paste,
    Clear,
    SelectRect,
    PaintBrush,
    BucketFill,
    TextCursor,
    Grid,
    ScreenGrid,
    Minimap,
    ComposeTile,
    RectShape,
    TerrainBrush,
    RandomDice,
    MaterialVision,
    BrushSize2,
    EntityPin,
    CrtScreen,
    PlayCommand,
    PlayAnim,
    HardwareSprite,
};

/**
 * @brief Renders a crisp HiDPI `QIcon` for `glyph` tinted from `palette`.
 *
 * Populates both `QIcon::Normal` (`WindowText`) and `QIcon::Disabled`
 * (`Disabled, WindowText`) states at 2x device pixel ratio so icons stay sharp
 * on Retina displays and legible in both Light and Dark modes.
 */
[[nodiscard]] QIcon CreateSymbolicIcon(Glyph glyph, const QPalette& palette, int logicalSize = 18);

} // namespace vchar64::icons
