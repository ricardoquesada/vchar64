---
icon: material/download
description: Download pre-compiled binaries or build VChar64 and headless vchar64-cli from source on Linux, macOS, and Windows.
---

# Installation & Building

VChar64 runs natively on **Linux**, **macOS**, and **Windows**. Each build produces the desktop GUI editor (`vchar64`) and the headless command-line exporter (`vchar64-cli`).

---

## Pre-Compiled Releases

Download ready-to-run packages from [GitHub Releases](https://github.com/ricardoquesada/vchar64/releases).

---

## Building from Source

### Requirements

- **Qt 6.8 or later** (`Core`, `Gui`, `Network`, `Widgets`, `LinguistTools`, `Test`)
- **CMake 3.16 or later**
- **C++20 compiler** (Clang, GCC, or MSVC)

### Install Qt 6

=== "macOS (Homebrew)"

    ```bash
    brew install qt cmake ninja
    ```

=== "Ubuntu / Debian"

    ```bash
    sudo apt-get update
    sudo apt-get install -y cmake ninja-build g++ \
        qt6-base-dev qt6-tools-dev qt6-tools-dev-tools qt6-l10n-tools
    ```

=== "Windows / Official Installer"

    Install Qt 6.8 or later from [qt.io/download](https://www.qt.io/download). Add `cmake` and your Qt kit's `bin` directory to `PATH`.

### Configure, Build, and Test

```bash
git clone https://github.com/ricardoquesada/vchar64.git
cd vchar64
cmake -B build
cmake --build build --parallel
QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure
```

The build creates three outputs inside `build/`:

| Output | Purpose |
| :--- | :--- |
| `build/src/vchar64` (`vchar64.app` on macOS) | Desktop Qt Widgets editor. |
| `build/src/vchar64-cli` | Headless project inspector and multi-format exporter for Makefiles and CI. Requires no window server. |
| `build/tests/unit_tests/tst_*` | Headless and offscreen unit test suites. |

### Sanitizer Build (Development)

Check memory safety and undefined behavior with AddressSanitizer and UndefinedBehaviorSanitizer:

```bash
cmake -B build_san -DVCHAR64_ENABLE_SANITIZERS=ON
cmake --build build_san --parallel
ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
QT_QPA_PLATFORM=offscreen ctest --test-dir build_san --output-on-failure
```

### Launch VChar64

Pass one or more project files on the command line, or drag files onto the main window:

```bash
# macOS
open build/src/vchar64.app --args examples/game_commando_multi_charset_multimap.vchar64proj

# Linux
./build/src/vchar64 examples/game_commando_multi_charset_multimap.vchar64proj
```

---

## Building the Documentation Locally

Create a local Python virtual environment in `docs/venv` and install `docs/requirements.txt`:

```bash
python3 -m venv docs/venv
./docs/venv/bin/pip install -r docs/requirements.txt
./docs/venv/bin/mkdocs serve
```

Run `./docs/venv/bin/mkdocs build --strict` to check all pages, links, and images.
