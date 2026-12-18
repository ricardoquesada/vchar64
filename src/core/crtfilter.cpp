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
#include <cmath>

#include <QImage>
#include <QRgb>

namespace vchar64 {

namespace {

    struct YuvPixel {
        float y = 0.0f;
        float u = 0.0f;
        float v = 0.0f;
    };

    // Rounds `value` to the nearest integer and clamps it to the 8-bit channel
    // range [0, 255]. Non-finite inputs return 0 without undefined behavior.
    [[nodiscard]] int ClampByte(float value) noexcept
    {
        if (!std::isfinite(value)) {
            return 0;
        }
        const float clamped = std::clamp(value, 0.0f, 255.0f);
        return static_cast<int>(std::lround(clamped));
    }

    // Converts one packed RGB32/ARGB32 pixel into BT.601 YUV float channels.
    [[nodiscard]] YuvPixel RgbToYuv(QRgb pixel) noexcept
    {
        const float red = static_cast<float>(qRed(pixel));
        const float green = static_cast<float>(qGreen(pixel));
        const float blue = static_cast<float>(qBlue(pixel));
        return YuvPixel {
            (0.299f * red) + (0.587f * green) + (0.114f * blue),
            (-0.14713f * red) - (0.28886f * green) + (0.436f * blue),
            (0.615f * red) - (0.51499f * green) - (0.10001f * blue),
        };
    }

} // namespace

void ApplyCrtPalEffectInPlace(QImage& image, const CrtFilterOptions& options)
{
    if (image.isNull() || !options.enabled) {
        return;
    }

    if (image.format() != QImage::Format_RGB32 && image.format() != QImage::Format_ARGB32) {
        image = image.convertToFormat(QImage::Format_ARGB32);
        if (image.isNull()) {
            return;
        }
    }

    const int width = image.width();
    const int height = image.height();
    if (width <= 0 || height <= 0) {
        return;
    }

    // Pass 1: PAL horizontal chroma bleed in YUV space using a stack-only 3-pixel
    // sliding window so crisp luma Y is preserved while U/V blends horizontally
    // across adjacent pixels with zero per-frame heap allocations.
    if (options.palChromaBleed && width >= 2) {
        const double safe_bleed_weight = std::isfinite(options.chromaBleedWeight)
            ? std::clamp(options.chromaBleedWeight, 0.0, 0.45)
            : 0.0;
        const float neighbor_weight = static_cast<float>(safe_bleed_weight);
        const float center_weight = 1.0f - (2.0f * neighbor_weight);

        for (int y = 0; y < height; ++y) {
            QRgb* const scanline = static_cast<QRgb*>(static_cast<void*>(image.scanLine(y)));
            YuvPixel curr = RgbToYuv(scanline[0]);
            float u_prev = curr.u;
            float v_prev = curr.v;
            YuvPixel next = RgbToYuv(scanline[1]);

            for (int x = 0; x < width; ++x) {
                const float u_next = next.u;
                const float v_next = next.v;

                const float chroma_u = (neighbor_weight * u_prev)
                    + (center_weight * curr.u)
                    + (neighbor_weight * u_next);
                const float chroma_v = (neighbor_weight * v_prev)
                    + (center_weight * curr.v)
                    + (neighbor_weight * v_next);

                const int red = ClampByte(curr.y + (1.13983f * chroma_v));
                const int green = ClampByte(curr.y - (0.39465f * chroma_u) - (0.58060f * chroma_v));
                const int blue = ClampByte(curr.y + (2.03211f * chroma_u));
                scanline[x] = qRgba(red, green, blue, qAlpha(scanline[x]));

                u_prev = curr.u;
                v_prev = curr.v;
                curr = next;
                if (x + 2 < width) {
                    next = RgbToYuv(scanline[x + 2]);
                }
            }
        }
    }

    // Pass 2: Subtle CRT scanlines on alternating display rows.
    if (options.scanlines && height >= 2) {
        const double safe_scanline_strength = std::isfinite(options.scanlineStrength)
            ? std::clamp(options.scanlineStrength, 0.0, 0.6)
            : 0.0;
        const float scanline_scale = 1.0f - static_cast<float>(safe_scanline_strength);
        for (int y = 1; y < height; y += 2) {
            QRgb* const scanline = static_cast<QRgb*>(static_cast<void*>(image.scanLine(y)));
            for (int x = 0; x < width; ++x) {
                const QRgb pixel = scanline[x];
                scanline[x] = qRgba(
                    ClampByte(static_cast<float>(qRed(pixel)) * scanline_scale),
                    ClampByte(static_cast<float>(qGreen(pixel)) * scanline_scale),
                    ClampByte(static_cast<float>(qBlue(pixel)) * scanline_scale),
                    qAlpha(pixel));
            }
        }
    }
}

QImage ApplyCrtPalEffect(const QImage& source, const CrtFilterOptions& options)
{
    if (source.isNull() || !options.enabled) {
        return source;
    }

    QImage image = (source.format() == QImage::Format_RGB32 || source.format() == QImage::Format_ARGB32)
        ? source.copy()
        : source.convertToFormat(QImage::Format_ARGB32);
    ApplyCrtPalEffectInPlace(image, options);
    return image;
}

} // namespace vchar64
