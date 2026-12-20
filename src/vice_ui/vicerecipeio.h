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

#ifndef VCHAR64_VICE_UI_VICERECIPEIO_H_
#define VCHAR64_VICE_UI_VICERECIPEIO_H_

// Bounded JSON recipe file I/O for `.vchar64vice.json` files.

#include <optional>

#include <QString>

#include "vice/viceripper.h"

namespace vchar64::vice::ui {

// Atomically writes `recipe` as indented schema-v2 JSON to `filepath`.
// Returns true on success.
[[nodiscard]] bool WriteViceRipRecipeFile(
    const QString& filepath,
    const ViceRipRecipe& recipe);

// Reads and deserializes a bounded (<= 1 MiB) v1/v2 `.vchar64vice.json`
// recipe from `filepath`. On error, populates `errorMessage` (when non-null)
// and returns `std::nullopt`.
[[nodiscard]] std::optional<ViceRipRecipe> ReadViceRipRecipeFile(
    const QString& filepath,
    QString* errorMessage = nullptr);

} // namespace vchar64::vice::ui

#endif // VCHAR64_VICE_UI_VICERECIPEIO_H_
