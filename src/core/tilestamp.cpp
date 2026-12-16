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

// Multi-tile stamp helpers, 9-slot stamp memory, and Bresenham/rectangle grid
// rasterizers for MapWidget.

#include "core/tilestamp.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include <QPoint>
#include <QRect>

namespace vchar64 {

namespace {

    // Returns `value` reduced modulo `modulus` into `[0, modulus)`, or 0 when `modulus <= 0`.
    [[nodiscard]] int PositiveModulo(int value, int modulus) noexcept
    {
        if (modulus <= 0) {
            return 0;
        }
        const int remainder = value % modulus;
        return (remainder < 0) ? (remainder + modulus) : remainder;
    }

    // Applies a Murmur3-style 32-bit finalizer mix to `value` and returns the scrambled hash.
    [[nodiscard]] uint32_t MixHash32(uint32_t value) noexcept
    {
        uint32_t mixed = value + 0x9E3779B9U;
        mixed ^= mixed >> 16U;
        mixed *= 0x85EBCA6BU;
        mixed ^= mixed >> 13U;
        mixed *= 0xC2B2AE35U;
        mixed ^= mixed >> 16U;
        return mixed;
    }

} // namespace

TileStamp TileStamp::fromSingleTile(uint16_t tile_index)
{
    TileStamp stamp;
    stamp.width = 1;
    stamp.height = 1;
    stamp.tiles = { tile_index };
    return stamp;
}

bool TileStamp::isValid() const noexcept
{
    if (width <= 0 || height <= 0) {
        return false;
    }
    const size_t expected = static_cast<size_t>(width) * static_cast<size_t>(height);
    if (tiles.size() != expected) {
        return false;
    }
    if (!colors.empty() && colors.size() != expected) {
        return false;
    }
    if (!screenColors.empty() && screenColors.size() != expected) {
        return false;
    }
    return true;
}

bool TileStamp::isMultiTile() const noexcept
{
    return isValid() && (width > 1 || height > 1);
}

uint16_t TileStamp::tileAtWrapped(int x, int y) const noexcept
{
    if (!isValid()) {
        return 0U;
    }
    const int wrapped_x = PositiveModulo(x, width);
    const int wrapped_y = PositiveModulo(y, height);
    return tiles[static_cast<size_t>(wrapped_y) * static_cast<size_t>(width) + static_cast<size_t>(wrapped_x)];
}

std::optional<uint8_t> TileStamp::colorAtWrapped(int x, int y) const noexcept
{
    if (!isValid() || colors.empty()) {
        return std::nullopt;
    }
    const int wrapped_x = PositiveModulo(x, width);
    const int wrapped_y = PositiveModulo(y, height);
    return colors[static_cast<size_t>(wrapped_y) * static_cast<size_t>(width) + static_cast<size_t>(wrapped_x)];
}

std::optional<uint8_t> TileStamp::screenColorAtWrapped(int x, int y) const noexcept
{
    if (!isValid() || screenColors.empty()) {
        return std::nullopt;
    }
    const int wrapped_x = PositiveModulo(x, width);
    const int wrapped_y = PositiveModulo(y, height);
    return screenColors[static_cast<size_t>(wrapped_y) * static_cast<size_t>(width) + static_cast<size_t>(wrapped_x)];
}

size_t TileStamp::pickRandomCellIndex(uint32_t seed) const noexcept
{
    if (!isValid() || tiles.empty()) {
        return 0U;
    }
    return static_cast<size_t>(MixHash32(seed) % static_cast<uint32_t>(tiles.size()));
}

void TileStamp::clampTiles(int max_tiles) noexcept
{
    const uint16_t limit = static_cast<uint16_t>(std::max(0, max_tiles - 1));
    for (uint16_t& tile : tiles) {
        if (tile > limit) {
            tile = limit;
        }
    }
}

void StampMemory::store(int slot_index, const TileStamp& stamp)
{
    if (slot_index < 0 || slot_index >= kSlotCount || !stamp.isValid()) {
        return;
    }
    entries[static_cast<size_t>(slot_index)] = stamp;
}

const TileStamp* StampMemory::recall(int slot_index) const noexcept
{
    if (slot_index < 0 || slot_index >= kSlotCount) {
        return nullptr;
    }
    const TileStamp& stamp = entries[static_cast<size_t>(slot_index)];
    return stamp.isValid() ? &stamp : nullptr;
}

bool StampMemory::hasSlot(int slot_index) const noexcept
{
    return recall(slot_index) != nullptr;
}

void StampMemory::clearAll()
{
    for (TileStamp& stamp : entries) {
        stamp = TileStamp { };
    }
}

std::vector<QPoint> ComputeBresenhamLine(const QPoint& start, const QPoint& end)
{
    std::vector<QPoint> points;
    int current_x = start.x();
    int current_y = start.y();
    const int end_x = end.x();
    const int end_y = end.y();

    const int delta_x = std::abs(end_x - current_x);
    const int delta_y = -std::abs(end_y - current_y);
    const int step_x = (current_x < end_x) ? 1 : -1;
    const int step_y = (current_y < end_y) ? 1 : -1;
    int error = delta_x + delta_y;

    points.reserve(static_cast<size_t>(std::max(delta_x, -delta_y) + 1));
    while (true) {
        points.emplace_back(current_x, current_y);
        if (current_x == end_x && current_y == end_y) {
            break;
        }
        const int doubled_error = 2 * error;
        if (doubled_error >= delta_y) {
            error += delta_y;
            current_x += step_x;
        }
        if (doubled_error <= delta_x) {
            error += delta_x;
            current_y += step_y;
        }
    }
    return points;
}

std::vector<QPoint> ComputeRectPoints(const QRect& rect, bool filled)
{
    const QRect normalized = rect.normalized();
    if (!normalized.isValid() || normalized.width() <= 0 || normalized.height() <= 0) {
        return { };
    }

    std::vector<QPoint> points;
    if (filled) {
        points.reserve(static_cast<size_t>(normalized.width()) * static_cast<size_t>(normalized.height()));
        for (int y = normalized.top(); y <= normalized.bottom(); ++y) {
            for (int x = normalized.left(); x <= normalized.right(); ++x) {
                points.emplace_back(x, y);
            }
        }
        return points;
    }

    const int top = normalized.top();
    const int bottom = normalized.bottom();
    const int left = normalized.left();
    const int right = normalized.right();
    points.reserve(static_cast<size_t>(normalized.width() * 2 + normalized.height() * 2));

    for (int x = left; x <= right; ++x) {
        points.emplace_back(x, top);
    }
    if (bottom > top) {
        for (int x = left; x <= right; ++x) {
            points.emplace_back(x, bottom);
        }
    }
    for (int y = top + 1; y < bottom; ++y) {
        points.emplace_back(left, y);
        if (right > left) {
            points.emplace_back(right, y);
        }
    }
    return points;
}

} // namespace vchar64
