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
#include <cstdint>
#include <vector>

#include <QRgb>

namespace vchar64 {

namespace {

    inline int ClampByte(double value) noexcept
    {
        return std::clamp(static_cast<int>(value + 0.5), 0, 255);
    }

} // namespace

QImage ApplyCrtPalEffect(const QImage& source, const CrtFilterOptions& options)
{
    if (source.isNull() || !options.enabled) {
        return source;
    }

    QImage img = (source.format() == QImage::Format_RGB32 || source.format() == QImage::Format_ARGB32)
        ? source.copy()
        : source.convertToFormat(QImage::Format_ARGB32);

    const int width = img.width();
    const int height = img.height();
    if (width <= 0 || height <= 0) {
        return img;
    }

    // Pass 1: PAL horizontal chroma bleed in YUV space (preserves crisp luma Y while
    // blending U/V horizontally across adjacent pixels, reproducing classic C64 dither mixing).
    if (options.palChromaBleed && width >= 2) {
        const double w_neighbor = std::clamp(options.chromaBleedWeight, 0.0, 0.45);
        const double w_center = 1.0 - 2.0 * w_neighbor;

        std::vector<double> row_y(static_cast<size_t>(width));
        std::vector<double> row_u(static_cast<size_t>(width));
        std::vector<double> row_v(static_cast<size_t>(width));

        for (int y = 0; y < height; ++y) {
            QRgb* const scan = reinterpret_cast<QRgb*>(img.scanLine(y));
            for (int x = 0; x < width; ++x) {
                const QRgb px = scan[x];
                const double r = static_cast<double>(qRed(px));
                const double g = static_cast<double>(qGreen(px));
                const double b = static_cast<double>(qBlue(px));
                row_y[static_cast<size_t>(x)] = 0.299 * r + 0.587 * g + 0.114 * b;
                row_u[static_cast<size_t>(x)] = -0.14713 * r - 0.28886 * g + 0.436 * b;
                row_v[static_cast<size_t>(x)] = 0.615 * r - 0.51499 * g - 0.10001 * b;
            }

            for (int x = 0; x < width; ++x) {
                const size_t x_l = static_cast<size_t>(std::max(0, x - 1));
                const size_t x_c = static_cast<size_t>(x);
                const size_t x_r = static_cast<size_t>(std::min(width - 1, x + 1));

                const double y_val = row_y[x_c];
                const double u_val = w_neighbor * row_u[x_l] + w_center * row_u[x_c] + w_neighbor * row_u[x_r];
                const double v_val = w_neighbor * row_v[x_l] + w_center * row_v[x_c] + w_neighbor * row_v[x_r];

                const int r = ClampByte(y_val + 1.13983 * v_val);
                const int g = ClampByte(y_val - 0.39465 * u_val - 0.58060 * v_val);
                const int b = ClampByte(y_val + 2.03211 * u_val);
                scan[x] = qRgba(r, g, b, qAlpha(scan[x]));
            }
        }
    }

    // Pass 2: Subtle CRT scanlines on alternating display rows.
    if (options.scanlines && height >= 2) {
        const double factor = 1.0 - std::clamp(options.scanlineStrength, 0.0, 0.6);
        for (int y = 1; y < height; y += 2) {
            QRgb* const scan = reinterpret_cast<QRgb*>(img.scanLine(y));
            for (int x = 0; x < width; ++x) {
                const QRgb px = scan[x];
                scan[x] = qRgba(
                    ClampByte(static_cast<double>(qRed(px)) * factor),
                    ClampByte(static_cast<double>(qGreen(px)) * factor),
                    ClampByte(static_cast<double>(qBlue(px)) * factor),
                    qAlpha(px));
            }
        }
    }

    return img;
}

} // namespace vchar64
