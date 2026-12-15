/****************************************************************************
Copyright 2015-2026 Ricardo Quesada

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
 * @file vicesnapshot.h
 * @brief Immutable VICE `.vsf` (C64 and C128 2-bank/4-bank) snapshot container,
 *        raw-memory factory, packed wire structs, and buffer parser (`vchar64_vice`).
 *
 * Links strictly against `vchar64_core`, `Qt6::Core`, and `Qt6::Gui` (zero
 * `Qt6::Widgets` and zero `Qt6::Network` dependencies).
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include <QIODevice>
#include <QString>

#include "core/result.h"

namespace vchar64::vice {

/** @brief Size in bytes of a single 64 KiB C64/C128 RAM bank (`65,536`). */
inline constexpr size_t kViceRamBankBytes = 65536U;
/** @brief Maximum number of 64 KiB RAM banks stored in a C128 snapshot (`4`). */
inline constexpr int kMaxC128RamBanks = 4;
/** @brief Size in bytes of the `C128MEM` MMU header preceding RAM banks (`11`). */
inline constexpr qint64 kC128MmuHeaderBytes = 11;
/** @brief Minimum valid `C128MEM` payload size (`11` MMU bytes + 2 x 64 KiB = `131,083` B). */
inline constexpr qint64 kMinC128MemPayloadBytes = kC128MmuHeaderBytes
    + 2 * static_cast<qint64>(kViceRamBankBytes);

#pragma pack(push, 1)
/** @brief Packed 37-byte top-level VICE `.vsf` file header. */
struct VICESnapshotHeader {
    char id[19]; // "VICE Snapshot File\032"
    uint8_t major;
    uint8_t minor;
    char machine[16]; // "C64", "C128", ...
};
static_assert(sizeof(VICESnapshotHeader) == 37, "Invalid VICESnapshotHeader size");

/** @brief Packed 21-byte optional VICE 2.4.x+ `"VICE Version\032"` header extension. */
struct VICESnapshotVersion {
    char id[13]; // "VICE Version\032"
    uint8_t viceversion[4];
    uint32_t vice_svn_rev;
};
static_assert(sizeof(VICESnapshotVersion) == 21, "Invalid VICESnapshotVersion size");

/** @brief Packed 22-byte header preceding each module chunk inside a VICE `.vsf` stream. */
struct VICESnapshotModule {
    char moduleName[16];
    uint8_t major;
    uint8_t minor;
    uint32_t length; // 32-bit LE total module size (including this 22-byte header)
};
static_assert(sizeof(VICESnapshotModule) == 22, "Invalid VICESnapshotModule size");

/** @brief Packed `C64MEM` module payload (4 CPU port bytes + 64 KiB system RAM). */
struct VICESnapshotC64Mem {
    uint8_t cpudata;
    uint8_t cpudir;
    uint8_t exrom;
    uint8_t game;
    uint8_t ram[65536];
};

/** @brief Packed 4-bank `C128MEM` module payload (11 MMU bytes + 256 KiB RAM across 4 banks). */
struct VICESnapshotC128Mem {
    uint8_t mmu[11];
    uint8_t ram[4 * 65536];
};

/** @brief Packed `CIA2` module payload (`39` bytes in v1.1+; `ora & 0x03` selects the 16 KiB VIC-II bank). */
struct VICESnapshotCIA2 {
    uint8_t ora;
    uint8_t orb;
    uint8_t ddra;
    uint8_t ddrb;
    uint16_t tac;
    uint16_t tbc;
    uint8_t tod_ten;
    uint8_t tod_sec;
    uint8_t tod_min;
    uint8_t tod_hr;
    uint8_t sdr;
    uint8_t ier;
    uint8_t cra;
    uint8_t crb;
    uint16_t tal;
    uint16_t tbl;
    uint8_t ifr;
    uint8_t pbstate;
    uint8_t srhbits;
    uint8_t alarm_ten;
    uint8_t alarm_sec;
    uint8_t alarm_min;
    uint8_t alarm_hr;
    uint8_t readicr;
    uint8_t todlatched;
    uint8_t todl_ten;
    uint8_t todl_sec;
    uint8_t todl_min;
    uint8_t todl_hr;
    uint32_t tod_ticks;
    uint16_t tastate;
    uint16_t tbstate;
};

/** @brief Packed `VIC-II` module payload providing 1 KiB Color RAM (`color_ram`) and 64 `$D000` registers (`registers`). */
struct VICESnapshotVICII {
    uint8_t allow_bad_lines;
    uint8_t bad_line;
    uint8_t blank_enabled;
    uint8_t color_buf[40];
    uint8_t color_ram[1024];
    uint8_t idle_state;
    uint8_t lp_trigger;
    uint8_t lp_x;
    uint8_t lp_Y;
    uint8_t matrix_buf[40];
    uint8_t new_sprite_dma_mask;
    uint32_t ram_base;
    uint8_t raster_cycle;
    uint16_t raster_line;
    uint8_t registers[64];
};
#pragma pack(pop)

/**
 * @brief Decoded hardware telemetry extracted from a VICE `.vsf` snapshot or live RAM dump.
 *
 * Written atomically by `ParseViceSnapshotToBuffers()` only on success so error
 * paths leave caller structs untouched.
 */
struct ViceSnapshotInfo {
    bool isC128 = false; /**< True when loaded from `C128MEM` or constructed with `isC128 = true`. */
    bool isSeuck = false; /**< True when Shoot-'Em-Up Construction Kit signature is detected at `$3FDC`. */
    uint8_t vicBank = 0U; /**< Active 16 KiB VIC-II bank (`0..3`, computed from CIA2 `$DD00` bits `0..1`). */
    uint16_t detectedCharsetAddress = 0x1000U; /**< Charset base address (`bank + (($D018 & $0E) >> 1) * $0800`, or `$F800` for SEUCK). */
    uint16_t detectedBitmapAddress = 0x2000U; /**< Bitmap base address (`bank + (($D018 & $08) ? $2000 : $0000)`). */
    uint16_t detectedScreenRamAddress = 0x0400U; /**< Screen RAM base address (`bank + ($D018 >> 4) * $0400`, or `$EC00` for SEUCK). */
    uint8_t detectedVideoMode = 0U; /**< Decoded `State::CharacterMode` (`$D011` bits 5..6, `$D016` bit 4). */
    bool detectedBitmapMode = false; /**< True when `($D011 & $20) != 0` (`BMM`) and `($D011 & $40) == 0` (`!ECM`). */
};

/**
 * @brief Immutable, thread-safe VICE C64/C128 snapshot container.
 *
 * Holds 1 (C64) or 2..4 (C128) 64 KiB RAM banks, 1 KiB masked Color RAM,
 * 64 raw VIC-II registers, and decoded `ViceSnapshotInfo` telemetry so both the
 * UI thread and background `QThreadPool` analyzers can read memory concurrently
 * without locks or copying.
 */
class ViceSnapshot {
public:
    /** @brief Parses a `.vsf` file from disk into an immutable `ViceSnapshot`. */
    [[nodiscard]] static Result<std::shared_ptr<const ViceSnapshot>> loadFromFile(
        const QString& filepath);

    /** @brief Parses a `.vsf` stream from `device` into an immutable `ViceSnapshot`. */
    [[nodiscard]] static Result<std::shared_ptr<const ViceSnapshot>> loadFromDevice(
        QIODevice& device,
        const QString& sourceLabel = QString());

    /**
     * @brief Network-free factory building an immutable `ViceSnapshot` from raw RAM
     *        banks, Color RAM, VIC-II registers, and CIA2 ORA (used for live capture).
     *
     * Rejects empty `ramBanks` or `ramBanks.size() > 4` with `ErrorCode::InvalidDimensions`.
     */
    [[nodiscard]] static Result<std::shared_ptr<const ViceSnapshot>> fromRawMemory(
        std::vector<std::array<uint8_t, 65536>> ramBanks,
        const std::array<uint8_t, 1024>& colorRam,
        const std::array<uint8_t, 64>& vicRegisters,
        uint8_t cia2Ora,
        bool isC128,
        const QString& sourceLabel);

    /** @brief Number of available contiguous 64 KiB RAM banks (`1` for C64, `2` or `4` for C128). */
    [[nodiscard]] int ramBankCount() const noexcept;
    /** @brief Returns `true` when `bankIndex` is in `[0, ramBankCount() - 1]` and contains any non-zero byte. */
    [[nodiscard]] bool isRamBankNonEmpty(int bankIndex) const noexcept;
    /** @brief Returns a 65,536-byte pointer to `bankIndex` (clamped to `[0, ramBankCount() - 1]`). */
    [[nodiscard]] const uint8_t* ramBankData(int bankIndex = 0) const noexcept;
    /** @brief Returns the 1,024-byte hardware `$D800` Color RAM (every entry masked `& 0x0FU`). */
    [[nodiscard]] const std::array<uint8_t, 1024>& colorRam() const noexcept;
    /** @brief Returns the raw 64-byte VIC-II register file (`$D000`–`$D03F`). */
    [[nodiscard]] const std::array<uint8_t, 64>& rawVicRegisters() const noexcept;
    /** @brief Returns decoded hardware telemetry (`isC128`, `isSeuck`, `vicBank`, mode, addresses). */
    [[nodiscard]] const ViceSnapshotInfo& info() const noexcept;
    /** @brief Returns `true` when constructed via `fromRawMemory()`, `false` when loaded from `.vsf`. */
    [[nodiscard]] bool isLiveCapture() const noexcept;
    /** @brief Returns the filepath or human-readable source label for this snapshot. */
    [[nodiscard]] const QString& sourceLabel() const noexcept;
    /** @brief Returns the number of bytes read from the `.vsf` stream (`0` for raw live captures). */
    [[nodiscard]] qint64 bytesRead() const noexcept;

private:
    ViceSnapshot() = default;

    std::vector<std::array<uint8_t, kViceRamBankBytes>> _ramBanks;
    std::array<bool, kMaxC128RamBanks> _nonEmptyBanks { };
    std::array<uint8_t, 1024> _colorRam { };
    std::array<uint8_t, 64> _vicRegisters { };
    ViceSnapshotInfo _info { };
    bool _isLiveCapture = false;
    QString _sourceLabel;
    qint64 _bytesRead = 0;
};

/**
 * @brief Extracts Bank 0 64 KiB RAM, VIC-II charset/screen pointers, Color RAM,
 *        VIC registers, and optional `ViceSnapshotInfo` from a `.vsf` stream.
 *
 * All caller output buffers—including optional `outInfo`—are written atomically
 * only on success so error paths leave caller state untouched.
 */
[[nodiscard]] Result<ImportReport> ParseViceSnapshotToBuffers(
    QIODevice& device,
    uint8_t* buffer64k,
    uint16_t* outCharsetAddress,
    uint16_t* outScreenRamAddress,
    uint8_t* outColorRamBuf,
    uint8_t* outVicRegistersBuf,
    ViceSnapshotInfo* outInfo = nullptr);

/** @brief Filepath overload of `ParseViceSnapshotToBuffers()`. */
[[nodiscard]] Result<ImportReport> ParseViceSnapshotToBuffers(
    const QString& filename,
    uint8_t* buffer64k,
    uint16_t* outCharsetAddress,
    uint16_t* outScreenRamAddress,
    uint8_t* outColorRamBuf,
    uint8_t* outVicRegistersBuf,
    ViceSnapshotInfo* outInfo = nullptr);

} // namespace vchar64::vice
