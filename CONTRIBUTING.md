# Contributing to VChar64

Send a Pull Request on GitHub and follow these rules:

- Format C++ code with `clang-format` (`.clang-format` in the repository root).
- Keep zero compiler warnings under `vchar64_warnings` (`-Wall -Wextra -Wpedantic`).
- In headers, use `PascalCase` for classes, `camelCase` for methods, and `_camelCase` for member variables (for example `_myVar`, not `mMyVar`).
- In `.cpp` implementations, use `lower_snake_case` for local variables and parameters.
- Write a clear description of what the Pull Request changes.
- Add unit tests in `tests/unit_tests/` when your change adds or fixes behavior.
- Run `QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure` before you submit.
