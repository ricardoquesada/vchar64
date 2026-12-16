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

#include "core/crtfilter.h"

#include <algorithm>
#include <cstddef>
#include <vector>

#include <QImage>
#include <QRgb>

namespace vchar64 {

namespace {

    // Rounds `value` to the nearest integer and clamps it to the 8-bit channel
    // range [0, 255].
    [[nodiscard]] int ClampByte(double value) noexcept
    {
        return std::clamp(static_cast<int>(value + 0.5), 0, 255);
    }

} // namespace

QImage ApplyCrtPalEffect(const QImage& source, const CrtFilterOptions& options)
{
    if (source.isNull() || !options.enabled) {
        return source;
    }

    QImage image = (source.format() == QImage::Format_RGB32 || source.format() == QImage::Format_ARGB32)
        ? source.copy()
        : source.convertToFormat(QImage::Format_ARGB32);

    const int width = image.width();
    const int height = image.height();
    if (width <= 0 || height <= 0) {
        return image;
    }

    // Pass 1: PAL horizontal chroma bleed in YUV space (preserves crisp luma Y while
    // blending U/V horizontally across adjacent pixels, reproducing classic C64 dither mixing).
    if (options.palChromaBleed && width >= 2) {
        const double neighbor_weight = std::clamp(options.chromaBleedWeight, 0.0, 0.45);
        const double center_weight = 1.0 - 2.0 * neighbor_weight;

        std::vector<double> row_y(static_cast<size_t>(width));
        std::vector<double> row_u(static_cast<size_t>(width));
        std::vector<double> row_v(static_cast<size_t>(width));

        for (int y = 0; y < height; ++y) {
            QRgb* const scanline = static_cast<QRgb*>(static_cast<void*>(image.scanLine(y)));
            for (int x = 0; x < width; ++x) {
                const QRgb pixel = scanline[x];
                const double red = static_cast<double>(qRed(pixel));
                const double green = static_cast<double>(qGreen(pixel));
                const double blue = static_cast<double>(qBlue(pixel));
                row_y[static_cast<size_t>(x)] = 0.299 * red + 0.587 * green + 0.114 * blue;
                row_u[static_cast<size_t>(x)] = -0.14713 * red - 0.28886 * green + 0.436 * blue;
                row_v[static_cast<size_t>(x)] = 0.615 * red - 0.51499 * green - 0.10001 * blue;
            }

            for (int x = 0; x < width; ++x) {
                const size_t left_x = static_cast<size_t>(std::max(0, x - 1));
                const size_t center_x = static_cast<size_t>(x);
                const size_t right_x = static_cast<size_t>(std::min(width - 1, x + 1));

                const double luma = row_y[center_x];
                const double chroma_u = neighbor_weight * row_u[left_x]
                    + center_weight * row_u[center_x]
                    + neighbor_weight * row_u[right_x];
                const double chroma_v = neighbor_weight * row_v[left_x]
                    + center_weight * row_v[center_x]
                    + neighbor_weight * row_v[right_x];

                const int red = ClampByte(luma + 1.13983 * chroma_v);
                const int green = ClampByte(luma - 0.39465 * chroma_u - 0.58060 * chroma_v);
                const int blue = ClampByte(luma + 2.03211 * chroma_u);
                scanline[x] = qRgba(red, green, blue, qAlpha(scanline[x]));
            }
        }
    }

    // Pass 2: Subtle CRT scanlines on alternating display rows.
    if (options.scanlines && height >= 2) {
        const double scanline_scale = 1.0 - std::clamp(options.scanlineStrength, 0.0, 0.6);
        for (int y = 1; y < height; y += 2) {
            QRgb* const scanline = static_cast<QRgb*>(static_cast<void*>(image.scanLine(y)));
            for (int x = 0; x < width; ++x) {
                const QRgb pixel = scanline[x];
                scanline[x] = qRgba(
                    ClampByte(static_cast<double>(qRed(pixel)) * scanline_scale),
                    ClampByte(static_cast<double>(qGreen(pixel)) * scanline_scale),
                    ClampByte(static_cast<double>(qBlue(pixel)) * scanline_scale),
                    qAlpha(pixel));
            }
        }
    }

    return image;
}

} // namespace vchar64
