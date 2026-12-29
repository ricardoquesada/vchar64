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

#ifndef VCHAR64_CORE_RESULT_H_
#define VCHAR64_CORE_RESULT_H_

// Zero-overhead, exception-free error propagation primitives for `vchar64_core`
// and `vchar64_net`, avoiding C++ exceptions across Qt signal/slot boundaries
// and direct UI side effects inside headless parsers, exporters, and codecs.

#include <cstdint>
#include <utility>
#include <variant>
#include <vector>

#include <QString>
#include <QStringList>
#include <QtGlobal>

namespace vchar64 {

// Structured domain and I/O error codes returned by headless core operations.
enum class ErrorCode {
    FileOpenFailed,
    FileReadFailed,
    FileWriteFailed,
    FileCommitFailed,
    FileTooSmall,
    InvalidMagic,
    UnsupportedVersion,
    HeaderOutOfBounds,
    UnexpandedCtmUnsupported,
    CorruptViceSnapshot,
    InvalidDimensions,
    InvalidExportFormat,
    UnsupportedFormat,
};

// Pairs a machine-testable `ErrorCode` with a human-readable diagnostic
// message.
struct IoError {
    ErrorCode code = ErrorCode::FileOpenFailed;
    QString detail;
};

// Summary of a single trailing FourCC metadata chunk encountered while parsing
// a v6 `.vchar64proj` file.
struct MetadataChunkInfo {
    QString id;
    uint32_t payloadBytes = 0U;
    bool recognized = true;
};

// Container-level metadata populated by `StateImport` loaders so headless
// inspectors (`vchar64-cli info`) can surface exact file format versions,
// binary header flags, cell widths, and trailing FourCC chunks without
// re-parsing the input file.
struct ContainerInfo {
    QString format;
    uint8_t formatVersion = 0U;
    bool hasVChar64Header = false;
    uint8_t mapCellWidth = 1U;
    uint8_t tileTableCellWidth = 1U;
    uint16_t colorsCount = 0U;
    bool hasScreenColors = false;
    uint8_t v6Flags = 0U;
    bool variableMapSizes = false;
    bool perMapScreenColors = false;
    uint16_t prgLoadAddress = 0U;
    std::vector<MetadataChunkInfo> chunks;
};

// Non-fatal diagnostics, byte statistics, and container metadata produced by
// binary importers. `warnings` collects user-visible truncation notices (for
// example, when a PC CharPad `.ctm` file exceeds 256 C64 hardware glyphs or
// tiles and is clamped during import).
struct ImportReport {
    qint64 bytesRead = 0;
    QStringList warnings;
    ContainerInfo container;
};

// Value-semantic, exception-free result wrapper holding either `T` or
// `IoError`. Marked `[[nodiscard]]` so callers cannot silently ignore I/O or
// validation failures.
template <typename T>
class [[nodiscard]] Result {
public:
    // Constructs a successful result owning `value`.
    static Result ok(T value)
    {
        return Result(std::move(value));
    }

    // Constructs a failed result with `code` and an optional diagnostic
    // `detail`.
    static Result err(ErrorCode code, QString detail = { })
    {
        return Result(IoError { code, std::move(detail) });
    }

    Result(const Result&) = default;
    Result& operator=(const Result&) = default;
    Result(Result&&) = default;
    Result& operator=(Result&&) = default;

    // Returns true when this result holds a valid `T` value.
    [[nodiscard]] bool isOk() const noexcept
    {
        return std::holds_alternative<T>(_storage);
    }

    [[nodiscard]] explicit operator bool() const noexcept
    {
        return isOk();
    }

    // Accesses the contained value; requires `isOk() == true`.
    [[nodiscard]] const T& value() const&
    {
        return std::get<T>(_storage);
    }

    // Accesses the mutable contained value; requires `isOk() == true`.
    [[nodiscard]] T& value() &
    {
        return std::get<T>(_storage);
    }

    // Moves out the contained value; requires `isOk() == true`.
    [[nodiscard]] T&& value() &&
    {
        return std::get<T>(std::move(_storage));
    }

    // Accesses the failure payload; requires `isOk() == false`.
    [[nodiscard]] const IoError& error() const&
    {
        return std::get<IoError>(_storage);
    }

    // Returns `error().detail` on failure, or an empty `QString` on success.
    [[nodiscard]] QString errorMessage() const
    {
        return isOk() ? QString { } : std::get<IoError>(_storage).detail;
    }

    // Converts this result into a `Result<void>`, discarding the value on
    // success and preserving the error payload on failure.
    [[nodiscard]] Result<void> toVoid() const;

private:
    explicit Result(T value)
        : _storage(std::move(value))
    {
    }

    explicit Result(IoError ioError)
        : _storage(std::move(ioError))
    {
    }

    std::variant<T, IoError> _storage;
};

// `void` specialization of `Result` for fallible operations with no return
// value.
template <>
class [[nodiscard]] Result<void> {
public:
    static Result ok()
    {
        return Result(true);
    }

    static Result err(ErrorCode code, QString detail = { })
    {
        return Result(IoError { code, std::move(detail) });
    }

    Result(const Result&) = default;
    Result& operator=(const Result&) = default;
    Result(Result&&) = default;
    Result& operator=(Result&&) = default;

    [[nodiscard]] bool isOk() const noexcept
    {
        return std::holds_alternative<std::monostate>(_storage);
    }

    [[nodiscard]] explicit operator bool() const noexcept
    {
        return isOk();
    }

    [[nodiscard]] const IoError& error() const&
    {
        return std::get<IoError>(_storage);
    }

    [[nodiscard]] QString errorMessage() const
    {
        return isOk() ? QString { } : std::get<IoError>(_storage).detail;
    }

private:
    explicit Result(bool)
        : _storage(std::monostate { })
    {
    }

    explicit Result(IoError ioError)
        : _storage(std::move(ioError))
    {
    }

    std::variant<std::monostate, IoError> _storage;
};

template <typename T>
inline Result<void> Result<T>::toVoid() const
{
    if (!isOk()) {
        const IoError& io_error = std::get<IoError>(_storage);
        return Result<void>::err(io_error.code, io_error.detail);
    }
    return Result<void>::ok();
}

} // namespace vchar64

#endif // VCHAR64_CORE_RESULT_H_
