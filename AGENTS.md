# VChar64 for Agents

## Project Overview

VChar64 is a multiplatform (Linux, macOS, Windows) desktop editor for creating Commodore 64, C128, and Atari 8-bit charsets, tilesets, and screen maps.

## Tech Stack

- **Language**: ISO C++20 (`CMAKE_CXX_STANDARD 20`, `CMAKE_CXX_EXTENSIONS OFF`)
- **Framework**: Qt 6 (`Core`, `Gui`, `Network`, `Widgets`, `LinguistTools`, `Test`)
- **Build System**: CMake (>= 3.16)
- **Formatting & Hooks**: `clang-format` (`.clang-format`, WebKit base style) and `pre-commit` (`.pre-commit-config.yaml`)
- **CI/CD**: GitHub Actions (`.github/workflows/`)

## Layered Target Architecture

`src/CMakeLists.txt` enforces a strict layered acyclic dependency graph so core domain logic, VICE snapshot parsing, and network protocols can be unit-tested headlessly without a window server:

1. **`vchar64_core` (`STATIC`)**: Headless C64/VIC-II document model (`State`), `QUndoCommand`s (`commands.*`), cached rasterizers (`CharsetImageCache`, `TileAtlasCache`, `DocumentImageRenderer`), `ClipboardCodec`, file importers/exporters (`StateImport`, `StateExport`, `FileUtils`), `Palette`, and `ActiveDocumentRelay`. Links **only** `Qt6::Core` and `Qt6::Gui` — never `Qt6::Widgets` or `Qt6::Network`.
2. **`vchar64_vice` (`STATIC`)**: Headless VICE snapshot (`.vsf`) parser, smart discovery scanners, map/tileset ripper, and JSON recipe serialization (`src/vice/`). Links **only** `vchar64_core`, `Qt6::Core`, and `Qt6::Gui`.
3. **`vchar64_net` (`STATIC`)**: Headless Contiki TCP live preview (`ServerPreview`, C89 wire protocol in `serverprotocol.h`) and HTTPS `AutoUpdater`. Links **only** `vchar64_core` and `Qt6::Network`.
4. **`vchar64_ui` (`STATIC`)**: Desktop `Qt6::Widgets` MDI shell (`MainWindow`), canvas/palette widgets, VICE Snapshot Studio UI (`src/vice_ui/`), and dialogs. Links `vchar64_core`, `vchar64_vice`, `vchar64_net`, and `Qt6::Widgets`.
5. **`vchar64` (`EXECUTABLE`)**: Thin desktop launcher linking `vchar64_ui`.
6. **`vchar64-cli` (`EXECUTABLE`)**: Headless asset inspection and export CLI (`src/cli/`) linking **only** `vchar64_core`, `Qt6::Core`, and `Qt6::Gui`.

All library, executable, and test targets link privately against `vchar64_warnings` (`cmake/VChar64CompilerOptions.cmake`), enabling `-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow -Wnon-virtual-dtor -Wold-style-cast -Wcast-align -Woverloaded-virtual -Wnull-dereference -Wformat=2`. Every change must compile with zero warnings.

## Directory Structure

- `src/`: Application source code (`src/cli/`, `src/core/`, `src/preview/`, `src/ui/`, `src/vice/`, `src/vice_ui/`, widgets, and dialogs).
- `tests/unit_tests/`: 15 headless Qt Test suites (`tst_state_and_commands`, `tst_stateimport`, `tst_stateexport`, `tst_assetoptimizer`, `tst_imageconverter`, `tst_fontimporter`, `tst_fontimporter_raster`, `tst_fontkerning`, `tst_viewport_navigation`, `tst_clipboard_and_network`, `tst_materials_terrains_and_tools`, `tst_entities_export_and_cli`, `tst_animations_profiles_and_keymaps`, `tst_vice_studio`, `tst_gui_workflows`).
- `translations/`: Qt Linguist translation catalogs (`vchar64_es.ts`).
- `server/`: Commodore 64 / Contiki TCP/IP live-preview receiver.
- `cmake/`: Shared compiler warning, sanitizer, and macOS SDK CMake modules.
- `tools/`: Developer and pre-commit helper scripts (`tools/cmake_run_tests.sh`).
- `examples/`: Sample projects and C64 assets.

## Build & Test Workflows

### Standard Build & Headless Unit Tests

```bash
cmake -B build
cmake --build build --parallel
QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure
```

You can also run `./tools/cmake_run_tests.sh` from the repository root to auto-detect the newest configured build directory, perform a parallel incremental build, and run the full CTest suite headlessly.

### AddressSanitizer + UndefinedBehaviorSanitizer Build

```bash
cmake -B build_san -DVCHAR64_ENABLE_SANITIZERS=ON
cmake --build build_san --parallel
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 \
UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
QT_QPA_PLATFORM=offscreen ctest --test-dir build_san --output-on-failure
```

### Pre-Commit & Translations

- **Format C++ files**: `clang-format -i $(find src -name '*.cpp' -o -name '*.h')`
- **Verify formatting**: `clang-format --dry-run --Werror $(find src -name '*.cpp' -o -name '*.h')`
- **Run all pre-commit hooks**: `pre-commit run --all-files`
- **Update / release translations**:
    - `cmake --build build --target update_translations`
    - `cmake --build build --target release_translations`

## C++ Readability & Style Conventions

VChar64 pairs `.clang-format` (`BasedOnStyle: WebKit`) layout with **Google C++ Style Guide** readability conventions inside implementation files (`src/**/*.cpp`), while preserving Qt API conventions in headers (`src/**/*.h`):

### 1. Naming Boundary (`.h` vs `.cpp`)

- **Headers (`src/**/*.h`)**: Preserve existing Qt/project API names for classes (`PascalCase`), methods/signals/slots/parameters (`camelCase`), private struct fields (`camelCase`), and member fields (`_camelCase` or `ui`) so public contracts, Qt `moc`/`uic` bindings, and unit tests remain stable. Initialize raw pointer members in-class (`= nullptr`). Use `#ifndef VCHAR64_..._H_` include guards (matching the file path), consistent section ordering (`public` -> `public slots` -> `signals` -> `protected` -> `private slots` -> `private`), and within-section ordering (`types/aliases` -> `static constants` -> `factories` -> `constructors/copy-delete` -> `destructor` -> `methods` -> `data members`). Move non-template methods longer than ~10 lines out of headers into `.cpp`.
- **`.cpp` Internals (`src/**/*.cpp`)**:
    - **Parameters & local variables**: `lower_snake_case` with descriptive domain names (`is_multicolor`, `tile_width`, `char_bytes`, `active_palette`). Avoid cryptic abbreviations (`ismc`, `tw`, `chardef`, `res`, `ret`, `tmp`, `buf`, `dst`, `props`, `ch`, `*_idx`) and single-letter indices (`b`, `m`, `a`, `c`) in multi-line loops — prefer domain indices (`bank_index`, `map_index`, `char_index`, `tile_index`).
    - **File-local helper functions & types**: `PascalCase` (`ResolveCharPixelColorIndex`, `StartupBanner`), with `lower_snake_case` fields on file-local structs.
    - **Constants**: `kCamelCase` (`kAsciiToPetscii`, `kMulticolorMasks`, `ImportedFileType::kVChar64`) strictly for `constexpr` or static-storage-duration constants and file-local `enum class` values. Runtime-computed `const` locals use `lower_snake_case`.

### 2. Internal Linkage, Constants & Includes

- Place all `.cpp`-local constants, lookup tables, helper structs, and free helper functions inside a single unnamed `namespace { ... } // namespace` near the top of the `.cpp` file (after `#include`s and before class/public function definitions), ordered before their callers.
- Prefer unnamed-namespace free functions over `private` helper methods whenever the helper does not need access to `private` class members, and never use file-scope `static` or forward declarations in `.cpp` files.
- Use `inline constexpr` for namespace-scope constants in `.h` files and plain `constexpr` inside `.cpp` unnamed namespaces. Never define namespace-scope or function-local `static` constants with non-trivial destructors (`QString`, `QHash`, `QRegularExpression`, `std::string`, `std::vector`); use `constexpr` aggregates (`std::array`, `std::string_view`, `QLatin1StringView`) instead.
- Include headers directly for every type, macro, or enum used in both `.h` and `.cpp` files rather than relying on transitive includes — especially `<QtGlobal>` (`qreal`, `qsizetype`, `qint64`, `Q_ASSERT`, `Q_UNUSED`, `Q_OS_*`), `<Qt>`, `<QLatin1Char>`, `<optional>`, `<utility>`, `<cstdint>`, and `<cstddef>`. Order `#include` blocks as: matching header (and `ui_*.h`) first, C++/STL `<...>` headers, Qt `<Q...>` headers, then project `"..."` headers.

### 3. Method Order, Types & Control Flow

- **Declaration-mirrored definitions**: Order method definitions in each `.cpp` file to match their declaration order in the corresponding `.h` file (`public` -> `public slots` -> `protected` -> `private slots` -> `private`).
- **Explicit types over opaque `auto`**: Spell out concrete return types (`const State::CharsetBuffer&`, `vchar64::Result<void>`, `QMdiSubWindow*`) whenever the type is not literally written on the right-hand side. Reserve `auto` (qualified with `const`, `&`, or `*`) for `std::make_unique<T>`, `qobject_cast<T*>`, `new T(...)`, verbose iterators, structured bindings, and generic lambdas.
- **Flat control flow & braces**: Prefer early-return / `continue` guard clauses over deeply nested conditionals, and avoid `else` after an unconditional `return`. Always wrap all branches of `if` / `else` chains in `{ ... }` braces.
- **Type safety & idioms**: Use C++ casts (`static_cast`, `qobject_cast`) — never C-style casts (`-Wold-style-cast`). Match ternary operand types so implicit conversions do not create hidden temporaries. Compare strings with `==` rather than `.compare() == 0` (except `QStringView::compare(..., Qt::CaseInsensitive)` for case-insensitive checks), connect unambiguous Qt 6 signals directly instead of using legacy `qOverload<...>()`, avoid `std::endl`, and never write `using namespace ...;`.

### 4. Comments, Licenses & Qt Translations

- **License headers**: Preserve the Apache 2.0 `/*** ... ***/` copyright block at the top of every source file.
- **Google-style `//` prose comments**: Below the license header, use `//` line comments in both `.h` and `.cpp` files (except the C89 wire protocol header `src/serverprotocol.h`) written in clear, complete sentences explaining *what* and *why* (including brief class comments on non-trivial classes/dialogs and return-value contracts on non-trivial helpers). Do not use Doxygen tags (`@file`, `@brief`, `@param`, `@return`) or `/* ... */` block comments; call-site argument comments (`/*transparentBackground=*/false`) are allowed, while unused parameters should use `Q_UNUSED(param)` (or omit the name) rather than `int /*param*/`. Keep limit, format-version, and architecture comments in sync whenever constants or modes change.
- **Translation stability**: Never alter string literals or context names passed to `tr(...)`, `QCoreApplication::translate(...)`, or `QT_TR_NOOP(...)` during refactors unless intentionally updating `translations/vchar64_es.ts`. Keep `tr(...)` calls inside `QObject` subclass methods (or qualify explicitly as `ClassName::tr(...)` in helpers) so Qt `lupdate` preserves the translation context.
