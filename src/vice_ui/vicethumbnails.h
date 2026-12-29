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

#ifndef VCHAR64_VICE_UI_VICETHUMBNAILS_H_
#define VCHAR64_VICE_UI_VICETHUMBNAILS_H_

// Thumbnail icon rasterizers for VICE Snapshot Studio candidate lists
// (charsets, palette swatch strips, tilesets, and 8 KiB bitmaps).

#include <cstdint>
#include <vector>

#include <QIcon>

class State;

namespace vchar64::vice {
struct ActiveVicSummary;
struct BitmapDiscovery;
struct TilesetDiscovery;
} // namespace vchar64::vice

namespace vchar64::vice::ui {

inline constexpr int kCharsetThumbPx = 40;
inline constexpr int kTilesetThumbW = 56;
inline constexpr int kTilesetThumbH = 28;
inline constexpr int kMapThumbW = 144;
inline constexpr int kMapThumbH = 80;
inline constexpr int kBitmapThumbW = 80;
inline constexpr int kBitmapThumbH = 50;

// Renders a 40x40 thumbnail of the first 16 non-empty glyphs of a 2 KiB charset.
[[nodiscard]] QIcon RenderCharsetThumb(
    const uint8_t* ram64k,
    uint16_t charsetAddress,
    bool multicolorHint,
    const State* previewState,
    const ActiveVicSummary& activeVic);

// Renders a horizontal strip of C64 palette swatches.
[[nodiscard]] QIcon RenderSwatchStripIcon(const std::vector<uint8_t>& colors);

// Renders a 56x28 thumbnail showing the first 2 decoded tiles of a TilesetDiscovery.
[[nodiscard]] QIcon RenderTilesetThumb(
    const uint8_t* ram64k,
    const TilesetDiscovery& discovery,
    const State* previewState,
    const ActiveVicSummary& activeVic,
    uint8_t characterMode);

// Renders an 80x50 downsampled thumbnail of an 8 KiB C64 bitmap slot.
[[nodiscard]] QIcon RenderBitmapThumb(
    const uint8_t* ram64k,
    const uint8_t* colorRam1024,
    const BitmapDiscovery& discovery,
    const ActiveVicSummary& activeVic);

} // namespace vchar64::vice::ui

#endif // VCHAR64_VICE_UI_VICETHUMBNAILS_H_
