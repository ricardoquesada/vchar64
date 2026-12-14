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
 * @file crtfilter.h
 * @brief Headless PAL chroma-bleed and CRT scanline preview post-processor (`vchar64_core`).
 */

#pragma once

#include <QImage>

namespace vchar64 {

/** @brief Configuration for the PAL / CRT preview filter. */
struct CrtFilterOptions {
    bool enabled = true;
    bool palChromaBleed = true; /**< Subtle horizontal YUV chroma mixing approximating PAL delay-line blending. */
    bool scanlines = true; /**< Subtle odd-row scanline darkening when output height >= 2x source height. */
    double scanlineStrength = 0.22; /**< `[0.0, 0.6]` darkening ratio applied to alternate display rows. */
    double chromaBleedWeight = 0.28; /**< `[0.0, 0.5]` horizontal neighbor chroma blend weight. */
};

/**
 * @brief Applies authentic PAL horizontal chroma blending (and optional scanlines) to `source`.
 *
 * Operates on `QImage::Format_RGB32` / `QImage::Format_ARGB32` purely on CPU with zero
 * `Qt6::Widgets` dependency so both canvas previews and headless exports/tests can share it.
 */
[[nodiscard]] QImage ApplyCrtPalEffect(const QImage& source, const CrtFilterOptions& options = { });

} // namespace vchar64
