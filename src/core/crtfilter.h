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

#ifndef VCHAR64_CORE_CRTFILTER_H_
#define VCHAR64_CORE_CRTFILTER_H_

// Headless PAL chroma-bleed preview post-processor.

#include <QImage>

namespace vchar64 {

// Default horizontal neighbor chroma blend weight in [0.0, 0.45].
inline constexpr double kDefaultPalChromaBleedWeight = 0.28;

// Applies PAL horizontal chroma blending to `image` directly in place with zero
// copy when `image` is already `QImage::Format_RGB32` or `QImage::Format_ARGB32`
// (other formats convert once to `Format_ARGB32`). Operates purely on CPU with
// zero `Qt6::Widgets` dependency so canvas previews and headless exports share
// the same implementation.
void ApplyCrtPalEffectInPlace(
    QImage& image,
    double chromaBleedWeight = kDefaultPalChromaBleedWeight);

} // namespace vchar64

#endif // VCHAR64_CORE_CRTFILTER_H_
