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

// Immutable VICE .vsf snapshot parser (C64, C128 2-bank 128 KiB and 4-bank
// 256 KiB) and network-free raw-memory factory for vchar64_vice.
//
// Enforces moduleLength >= sizeof(VICESnapshotModule) to prevent zero-length
// module infinite loops, accepts both 35-byte CIA2 v1.0 and 39-byte CIA2 v1.1+
// payloads, streams RAM banks directly into heap-owned vectors, and guarantees
// atomic zero-mutation error semantics in ParseViceSnapshotToBuffers().

#include "vice/vicesnapshot.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

#include <QFile>
#include <QIODevice>
#include <QString>
#include <QtEndian>
#include <QtGlobal>

#include "core/result.h"
#include "state.h"

namespace {

constexpr std::array<char, 19> kViceHeaderMagic = {
    'V', 'I', 'C', 'E', ' ', 'S', 'n', 'a', 'p', 's', 'h', 'o', 't', ' ', 'F', 'i', 'l', 'e', '\032'
};
constexpr std::array<char, 13> kViceVersionMagic = {
    'V', 'I', 'C', 'E', ' ', 'V', 'e', 'r', 's', 'i', 'o', 'n', '\032'
};
constexpr char kViceC64Mem[] = "C64MEM";
constexpr char kViceC128Mem[] = "C128MEM";
constexpr char kViceVic2[] = "VIC-II";
constexpr char kViceCia2[] = "CIA2";
constexpr char kSeuckSignature[] = "PRESS FIRE TO COMMENCE SUPADEATH";

// CIA2 v1.0 snapshots omit the trailing 4-byte v1.1 tastate/tbstate fields.
constexpr qint64 kMinCia2PayloadSize = static_cast<qint64>(
    sizeof(vchar64::vice::VICESnapshotCIA2) - 4U);

// Size of the 4-byte CPU port header preceding the 64 KiB RAM block in C64MEM.
constexpr qint64 kC64CpuHeaderBytes = 4;

// Ensures `device` is open for reading without reopening already-open streams.
// Returns true when `device` is readable.
[[nodiscard]] bool EnsureOpenReadOnly(QIODevice& device)
{
    if (device.isOpen()) {
        return device.isReadable();
    }
    return device.open(QIODevice::ReadOnly);
}

// Reads exactly `byte_count` bytes into `dest`, returning false on negative
// counts, EOF, or short reads.
[[nodiscard]] bool ReadExactBytes(QIODevice& device, void* dest, qint64 byte_count)
{
    if (byte_count < 0) {
        return false;
    }
    if (byte_count == 0) {
        return true;
    }
    return device.read(static_cast<char*>(dest), byte_count) == byte_count;
}

// Returns true when any byte in `bank` is non-zero.
[[nodiscard]] bool BankHasNonZeroByte(
    const std::array<uint8_t, vchar64::vice::kViceRamBankBytes>& bank) noexcept
{
    return std::any_of(bank.begin(), bank.end(), [](uint8_t value) { return value != 0U; });
}

// Decodes hardware telemetry (VIC bank, SEUCK detection, display mode, and
// charset, bitmap, and screen addresses) identically for `.vsf` files and raw
// live dumps. Returns the populated `ViceSnapshotInfo`.
[[nodiscard]] vchar64::vice::ViceSnapshotInfo BuildViceSnapshotInfo(
    const uint8_t* bank0_ram,
    const uint8_t* vic_registers,
    uint8_t cia2_ora,
    bool is_c128) noexcept
{
    const uint8_t vic_bank = static_cast<uint8_t>(3U - (cia2_ora & 0x03U));
    const uint16_t bank_address = static_cast<uint16_t>(static_cast<unsigned int>(vic_bank) * 16384U);

    const bool is_seuck = std::memcmp(
                              kSeuckSignature,
                              &bank0_ram[0x3FDC],
                              sizeof(kSeuckSignature) - 1U)
        == 0;
    const bool is_ecm = ((vic_registers[0x11] >> 6U) & 0x01U) != 0U;
    const bool is_bmm = ((vic_registers[0x11] >> 5U) & 0x01U) != 0U;
    const bool is_mcm = ((vic_registers[0x16] >> 4U) & 0x01U) != 0U;
    const bool detected_bitmap_mode = is_bmm && !is_ecm;

    State::CharacterMode detected_mode = State::CHARACTER_MODE_HIRES;
    if (is_ecm) {
        detected_mode = State::CHARACTER_MODE_EXTENDED_COLOR;
    } else if (is_bmm) {
        detected_mode = is_mcm
            ? State::CHARACTER_MODE_BITMAP_MULTICOLOR
            : State::CHARACTER_MODE_BITMAP_HIRES;
    } else if (is_mcm) {
        detected_mode = State::CHARACTER_MODE_MULTICOLOR;
    }

    const uint16_t charset_offset = static_cast<uint16_t>(
        ((vic_registers[0x18] & 0x0EU) >> 1U) * 2048U);
    const uint16_t detected_charset_address = is_seuck
        ? uint16_t { 0xF800U }
        : static_cast<uint16_t>(bank_address + charset_offset);

    // VIC-II Bitmap Mode ignores $D018 bits 1..2 (unlike Text Mode's 2 KiB charset
    // slots) and selects strictly between two 8 KiB offsets ($0000 or $2000) via
    // bit 3 alone (e.g. $12 -> $0000, $1C -> $2000). ECM takes precedence over BMM
    // because enabling both simultaneously produces illegal blank video on hardware.
    const uint16_t bitmap_offset = ((vic_registers[0x18] & 0x08U) != 0U)
        ? uint16_t { 0x2000U }
        : uint16_t { 0x0000U };
    const uint16_t detected_bitmap_address = static_cast<uint16_t>(bank_address + bitmap_offset);

    const uint16_t screen_offset = static_cast<uint16_t>((vic_registers[0x18] >> 4U) * 1024U);
    const uint16_t detected_screen_address = is_seuck
        ? uint16_t { 0xEC00U }
        : static_cast<uint16_t>(bank_address + screen_offset);

    vchar64::vice::ViceSnapshotInfo info { };
    info.isC128 = is_c128;
    info.isSeuck = is_seuck;
    info.vicBank = vic_bank;
    info.detectedCharsetAddress = detected_charset_address;
    info.detectedBitmapAddress = detected_bitmap_address;
    info.detectedScreenRamAddress = detected_screen_address;
    info.detectedVideoMode = static_cast<uint8_t>(detected_mode);
    info.detectedBitmapMode = detected_bitmap_mode;
    return info;
}

// Copies Bank 0 RAM, addresses, Color RAM, VIC registers, and optional telemetry
// atomically from a validated ViceSnapshot into caller output buffers.
void CopySnapshotToLegacyBuffers(
    const vchar64::vice::ViceSnapshot& snapshot,
    uint8_t* buffer_64k,
    uint16_t* out_charset_address,
    uint16_t* out_screen_ram_address,
    uint8_t* out_color_ram_buffer,
    uint8_t* out_vic_registers_buffer,
    vchar64::vice::ViceSnapshotInfo* out_info) noexcept
{
    std::memcpy(buffer_64k, snapshot.ramBankData(0), vchar64::vice::kViceRamBankBytes);

    const vchar64::vice::ViceSnapshotInfo& info = snapshot.info();
    if (info.isSeuck) {
        *out_charset_address = 0xF800U;
        *out_screen_ram_address = 0xEC00U;
    } else {
        *out_charset_address = info.detectedBitmapMode
            ? info.detectedBitmapAddress
            : info.detectedCharsetAddress;
        *out_screen_ram_address = info.detectedScreenRamAddress;
    }

    const std::array<uint8_t, 1024>& color_ram = snapshot.colorRam();
    std::memcpy(out_color_ram_buffer, color_ram.data(), color_ram.size());

    const std::array<uint8_t, 64>& vic_registers = snapshot.rawVicRegisters();
    std::memcpy(out_vic_registers_buffer, vic_registers.data(), vic_registers.size());

    if (out_info != nullptr) {
        *out_info = info;
    }
}

} // namespace

namespace vchar64::vice {

Result<std::shared_ptr<const ViceSnapshot>> ViceSnapshot::loadFromFile(
    const QString& filepath)
{
    QFile file(filepath);
    if (!file.open(QIODevice::ReadOnly)) {
        return Result<std::shared_ptr<const ViceSnapshot>>::err(
            ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open '%1': %2").arg(filepath, file.errorString()));
    }
    return loadFromDevice(file, filepath);
}

Result<std::shared_ptr<const ViceSnapshot>> ViceSnapshot::loadFromDevice(
    QIODevice& device,
    const QString& source_label)
{
    if (!EnsureOpenReadOnly(device)) {
        return Result<std::shared_ptr<const ViceSnapshot>>::err(
            ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open VICE snapshot device for reading"));
    }

    const qint64 file_size = device.size();
    if (file_size < static_cast<qint64>(sizeof(VICESnapshotHeader))) {
        return Result<std::shared_ptr<const ViceSnapshot>>::err(
            ErrorCode::FileTooSmall,
            QStringLiteral("VICE snapshot smaller than 37-byte header"));
    }

    if (!device.seek(0)) {
        return Result<std::shared_ptr<const ViceSnapshot>>::err(
            ErrorCode::FileReadFailed,
            QStringLiteral("Failed to seek to beginning of VICE snapshot"));
    }

    VICESnapshotHeader header { };
    if (!ReadExactBytes(device, &header, static_cast<qint64>(sizeof(header)))) {
        return Result<std::shared_ptr<const ViceSnapshot>>::err(
            ErrorCode::FileReadFailed,
            QStringLiteral("Failed to read VICE snapshot header"));
    }

    if (std::memcmp(header.id, kViceHeaderMagic.data(), kViceHeaderMagic.size()) != 0) {
        return Result<std::shared_ptr<const ViceSnapshot>>::err(
            ErrorCode::InvalidMagic,
            QStringLiteral("Invalid VICE snapshot header magic"));
    }

    // Optional 21-byte VICE Version block immediately following the main header.
    const qint64 offset_after_header = device.pos();
    if (file_size - offset_after_header >= static_cast<qint64>(sizeof(VICESnapshotVersion))) {
        VICESnapshotVersion version { };
        if (!ReadExactBytes(device, &version, static_cast<qint64>(sizeof(version)))) {
            return Result<std::shared_ptr<const ViceSnapshot>>::err(
                ErrorCode::CorruptViceSnapshot,
                QStringLiteral("Failed to inspect VICE version header"));
        }
        if (std::memcmp(version.id, kViceVersionMagic.data(), kViceVersionMagic.size()) != 0) {
            if (!device.seek(offset_after_header)) {
                return Result<std::shared_ptr<const ViceSnapshot>>::err(
                    ErrorCode::FileReadFailed,
                    QStringLiteral("Failed to rewind after optional VICE version check"));
            }
        }
    }

    qint64 module_start_offset = device.pos();
    qint64 c64mem_offset = -1;
    qint64 c64mem_payload_size = 0;
    qint64 c128mem_offset = -1;
    qint64 c128mem_payload_size = 0;
    qint64 cia2_offset = -1;
    qint64 cia2_payload_size = 0;
    qint64 vic2_offset = -1;
    qint64 vic2_payload_size = 0;

    while (module_start_offset < file_size) {
        if (file_size - module_start_offset < static_cast<qint64>(sizeof(VICESnapshotModule))) {
            return Result<std::shared_ptr<const ViceSnapshot>>::err(
                ErrorCode::CorruptViceSnapshot,
                QStringLiteral("Truncated VICE module header at offset %1").arg(module_start_offset));
        }

        VICESnapshotModule module { };
        if (!ReadExactBytes(device, &module, static_cast<qint64>(sizeof(module)))) {
            return Result<std::shared_ptr<const ViceSnapshot>>::err(
                ErrorCode::CorruptViceSnapshot,
                QStringLiteral("Failed to read VICE module header"));
        }

        const uint32_t module_length = qFromLittleEndian<quint32>(module.length);
        if (module_length < sizeof(VICESnapshotModule)) {
            return Result<std::shared_ptr<const ViceSnapshot>>::err(
                ErrorCode::CorruptViceSnapshot,
                QStringLiteral("Corrupt VICE module length (%1 < %2)")
                    .arg(module_length)
                    .arg(sizeof(VICESnapshotModule)));
        }

        const qint64 next_module_offset = module_start_offset + static_cast<qint64>(module_length);
        if (next_module_offset > file_size) {
            return Result<std::shared_ptr<const ViceSnapshot>>::err(
                ErrorCode::CorruptViceSnapshot,
                QStringLiteral("Truncated VICE module payload extends past EOF"));
        }

        const qint64 payload_offset = device.pos();
        const qint64 payload_size = next_module_offset - payload_offset;

        if (c64mem_offset == -1
            && std::memcmp(module.moduleName, kViceC64Mem, sizeof(kViceC64Mem)) == 0) {
            c64mem_offset = payload_offset;
            c64mem_payload_size = payload_size;
        } else if (c128mem_offset == -1
            && std::memcmp(module.moduleName, kViceC128Mem, sizeof(kViceC128Mem)) == 0) {
            c128mem_offset = payload_offset;
            c128mem_payload_size = payload_size;
        } else if (cia2_offset == -1
            && std::memcmp(module.moduleName, kViceCia2, sizeof(kViceCia2)) == 0) {
            cia2_offset = payload_offset;
            cia2_payload_size = payload_size;
        } else if (vic2_offset == -1
            && std::memcmp(module.moduleName, kViceVic2, sizeof(kViceVic2)) == 0) {
            vic2_offset = payload_offset;
            vic2_payload_size = payload_size;
        }

        module_start_offset = next_module_offset;
        if (module_start_offset < file_size && !device.seek(module_start_offset)) {
            return Result<std::shared_ptr<const ViceSnapshot>>::err(
                ErrorCode::CorruptViceSnapshot,
                QStringLiteral("Failed to seek to next VICE module"));
        }
    }

    if ((c64mem_offset == -1 && c128mem_offset == -1) || cia2_offset == -1 || vic2_offset == -1) {
        return Result<std::shared_ptr<const ViceSnapshot>>::err(
            ErrorCode::CorruptViceSnapshot,
            QStringLiteral("Missing required VICE C64MEM/C128MEM, CIA2, or VIC-II module"));
    }

    // Validate all required module sizes before reading payloads or allocating RAM banks.
    const bool is_c128 = (c64mem_offset == -1);
    if (!is_c128) {
        if (c64mem_payload_size < static_cast<qint64>(sizeof(VICESnapshotC64Mem))) {
            return Result<std::shared_ptr<const ViceSnapshot>>::err(
                ErrorCode::CorruptViceSnapshot,
                QStringLiteral("Truncated VICE C64MEM module"));
        }
    } else if (c128mem_payload_size < kMinC128MemPayloadBytes) {
        return Result<std::shared_ptr<const ViceSnapshot>>::err(
            ErrorCode::CorruptViceSnapshot,
            QStringLiteral("Truncated VICE C128MEM module"));
    }
    if (cia2_payload_size < kMinCia2PayloadSize) {
        return Result<std::shared_ptr<const ViceSnapshot>>::err(
            ErrorCode::CorruptViceSnapshot,
            QStringLiteral("Truncated VICE CIA2 module"));
    }
    if (vic2_payload_size < static_cast<qint64>(sizeof(VICESnapshotVICII))) {
        return Result<std::shared_ptr<const ViceSnapshot>>::err(
            ErrorCode::CorruptViceSnapshot,
            QStringLiteral("Truncated VICE VIC-II module"));
    }

    // Read compact CIA2 and VIC-II payloads before allocating 64 KiB..256 KiB RAM banks.
    if (!device.seek(cia2_offset)) {
        return Result<std::shared_ptr<const ViceSnapshot>>::err(
            ErrorCode::CorruptViceSnapshot,
            QStringLiteral("Failed to seek to VICE CIA2 module"));
    }
    VICESnapshotCIA2 cia2 { };
    const qint64 cia2_bytes_to_read = std::min<qint64>(
        cia2_payload_size,
        static_cast<qint64>(sizeof(VICESnapshotCIA2)));
    if (!ReadExactBytes(device, &cia2, cia2_bytes_to_read)) {
        return Result<std::shared_ptr<const ViceSnapshot>>::err(
            ErrorCode::CorruptViceSnapshot,
            QStringLiteral("Failed to read VICE CIA2 payload"));
    }

    if (!device.seek(vic2_offset)) {
        return Result<std::shared_ptr<const ViceSnapshot>>::err(
            ErrorCode::CorruptViceSnapshot,
            QStringLiteral("Failed to seek to VICE VIC-II module"));
    }
    VICESnapshotVICII vic2 { };
    if (!ReadExactBytes(device, &vic2, static_cast<qint64>(sizeof(VICESnapshotVICII)))) {
        return Result<std::shared_ptr<const ViceSnapshot>>::err(
            ErrorCode::CorruptViceSnapshot,
            QStringLiteral("Failed to read VICE VIC-II payload"));
    }

    std::vector<std::array<uint8_t, kViceRamBankBytes>> ram_banks;
    if (!is_c128) {
        if (!device.seek(c64mem_offset)) {
            return Result<std::shared_ptr<const ViceSnapshot>>::err(
                ErrorCode::CorruptViceSnapshot,
                QStringLiteral("Failed to seek to VICE C64MEM module"));
        }
        std::array<uint8_t, static_cast<size_t>(kC64CpuHeaderBytes)> cpu_header { };
        if (!ReadExactBytes(device, cpu_header.data(), kC64CpuHeaderBytes)) {
            return Result<std::shared_ptr<const ViceSnapshot>>::err(
                ErrorCode::CorruptViceSnapshot,
                QStringLiteral("Failed to read VICE C64MEM CPU port header"));
        }
        ram_banks.resize(1U);
        if (!ReadExactBytes(device, ram_banks[0].data(), static_cast<qint64>(kViceRamBankBytes))) {
            return Result<std::shared_ptr<const ViceSnapshot>>::err(
                ErrorCode::CorruptViceSnapshot,
                QStringLiteral("Failed to read VICE C64MEM RAM payload"));
        }
    } else {
        if (!device.seek(c128mem_offset)) {
            return Result<std::shared_ptr<const ViceSnapshot>>::err(
                ErrorCode::CorruptViceSnapshot,
                QStringLiteral("Failed to seek to VICE C128MEM module"));
        }
        std::array<uint8_t, static_cast<size_t>(kC128MmuHeaderBytes)> mmu_header { };
        if (!ReadExactBytes(device, mmu_header.data(), kC128MmuHeaderBytes)) {
            return Result<std::shared_ptr<const ViceSnapshot>>::err(
                ErrorCode::CorruptViceSnapshot,
                QStringLiteral("Failed to read VICE C128MEM MMU header"));
        }
        const int bank_count = std::min<int>(
            kMaxC128RamBanks,
            static_cast<int>((c128mem_payload_size - kC128MmuHeaderBytes)
                / static_cast<qint64>(kViceRamBankBytes)));
        ram_banks.resize(static_cast<size_t>(bank_count));
        for (int bank_index = 0; bank_index < bank_count; ++bank_index) {
            if (!ReadExactBytes(
                    device,
                    ram_banks[static_cast<size_t>(bank_index)].data(),
                    static_cast<qint64>(kViceRamBankBytes))) {
                return Result<std::shared_ptr<const ViceSnapshot>>::err(
                    ErrorCode::CorruptViceSnapshot,
                    QStringLiteral("Failed to read VICE C128MEM RAM bank %1").arg(bank_index));
            }
        }
    }

    std::shared_ptr<ViceSnapshot> snapshot(new ViceSnapshot());
    snapshot->_ramBanks = std::move(ram_banks);
    snapshot->_nonEmptyBanks.fill(false);
    for (size_t i = 0U; i < snapshot->_ramBanks.size(); ++i) {
        snapshot->_nonEmptyBanks[i] = BankHasNonZeroByte(snapshot->_ramBanks[i]);
    }
    for (size_t i = 0U; i < snapshot->_colorRam.size(); ++i) {
        snapshot->_colorRam[i] = static_cast<uint8_t>(vic2.color_ram[i] & 0x0FU);
    }
    std::memcpy(snapshot->_vicRegisters.data(), vic2.registers, snapshot->_vicRegisters.size());
    snapshot->_info = BuildViceSnapshotInfo(
        snapshot->_ramBanks[0].data(),
        snapshot->_vicRegisters.data(),
        cia2.ora,
        is_c128);
    snapshot->_isLiveCapture = false;
    snapshot->_sourceLabel = source_label;
    snapshot->_bytesRead = file_size;

    return Result<std::shared_ptr<const ViceSnapshot>>::ok(std::move(snapshot));
}

Result<std::shared_ptr<const ViceSnapshot>> ViceSnapshot::fromRawMemory(
    std::vector<std::array<uint8_t, 65536>> ram_banks,
    const std::array<uint8_t, 1024>& color_ram,
    const std::array<uint8_t, 64>& vic_registers,
    uint8_t cia2_ora,
    bool is_c128,
    const QString& source_label)
{
    if (ram_banks.empty() || ram_banks.size() > static_cast<size_t>(kMaxC128RamBanks)) {
        return Result<std::shared_ptr<const ViceSnapshot>>::err(
            ErrorCode::InvalidDimensions,
            QStringLiteral("Invalid RAM bank count (%1); expected 1..%2")
                .arg(ram_banks.size())
                .arg(kMaxC128RamBanks));
    }

    std::shared_ptr<ViceSnapshot> snapshot(new ViceSnapshot());
    snapshot->_ramBanks = std::move(ram_banks);
    snapshot->_nonEmptyBanks.fill(false);
    for (size_t i = 0U; i < snapshot->_ramBanks.size(); ++i) {
        snapshot->_nonEmptyBanks[i] = BankHasNonZeroByte(snapshot->_ramBanks[i]);
    }
    for (size_t i = 0U; i < snapshot->_colorRam.size(); ++i) {
        snapshot->_colorRam[i] = static_cast<uint8_t>(color_ram[i] & 0x0FU);
    }
    snapshot->_vicRegisters = vic_registers;
    snapshot->_info = BuildViceSnapshotInfo(
        snapshot->_ramBanks[0].data(),
        snapshot->_vicRegisters.data(),
        cia2_ora,
        is_c128);
    snapshot->_isLiveCapture = true;
    snapshot->_sourceLabel = source_label;
    snapshot->_bytesRead = 0;

    return Result<std::shared_ptr<const ViceSnapshot>>::ok(std::move(snapshot));
}

int ViceSnapshot::ramBankCount() const noexcept
{
    return static_cast<int>(_ramBanks.size());
}

bool ViceSnapshot::isRamBankNonEmpty(int bank_index) const noexcept
{
    if (bank_index < 0 || bank_index >= ramBankCount()) {
        return false;
    }
    return _nonEmptyBanks[static_cast<size_t>(bank_index)];
}

const uint8_t* ViceSnapshot::ramBankData(int bank_index) const noexcept
{
    const int clamped_index = std::clamp(bank_index, 0, ramBankCount() - 1);
    return _ramBanks[static_cast<size_t>(clamped_index)].data();
}

const std::array<uint8_t, 1024>& ViceSnapshot::colorRam() const noexcept
{
    return _colorRam;
}

const std::array<uint8_t, 64>& ViceSnapshot::rawVicRegisters() const noexcept
{
    return _vicRegisters;
}

const ViceSnapshotInfo& ViceSnapshot::info() const noexcept
{
    return _info;
}

bool ViceSnapshot::isLiveCapture() const noexcept
{
    return _isLiveCapture;
}

const QString& ViceSnapshot::sourceLabel() const noexcept
{
    return _sourceLabel;
}

qint64 ViceSnapshot::bytesRead() const noexcept
{
    return _bytesRead;
}

Result<ImportReport> ParseViceSnapshotToBuffers(
    QIODevice& device,
    uint8_t* buffer_64k,
    uint16_t* out_charset_address,
    uint16_t* out_screen_ram_address,
    uint8_t* out_color_ram_buffer,
    uint8_t* out_vic_registers_buffer,
    ViceSnapshotInfo* out_info)
{
    if (buffer_64k == nullptr
        || out_charset_address == nullptr
        || out_screen_ram_address == nullptr
        || out_color_ram_buffer == nullptr
        || out_vic_registers_buffer == nullptr) {
        return Result<ImportReport>::err(
            ErrorCode::InvalidDimensions,
            QStringLiteral("Null output buffer passed to ParseViceSnapshotToBuffers"));
    }

    const Result<std::shared_ptr<const ViceSnapshot>> loaded = ViceSnapshot::loadFromDevice(device);
    if (!loaded.isOk()) {
        return Result<ImportReport>::err(loaded.error().code, loaded.error().detail);
    }

    CopySnapshotToLegacyBuffers(
        *loaded.value(),
        buffer_64k,
        out_charset_address,
        out_screen_ram_address,
        out_color_ram_buffer,
        out_vic_registers_buffer,
        out_info);

    ImportReport report;
    report.bytesRead = loaded.value()->bytesRead();
    return Result<ImportReport>::ok(std::move(report));
}

Result<ImportReport> ParseViceSnapshotToBuffers(
    const QString& filename,
    uint8_t* buffer_64k,
    uint16_t* out_charset_address,
    uint16_t* out_screen_ram_address,
    uint8_t* out_color_ram_buffer,
    uint8_t* out_vic_registers_buffer,
    ViceSnapshotInfo* out_info)
{
    if (buffer_64k == nullptr
        || out_charset_address == nullptr
        || out_screen_ram_address == nullptr
        || out_color_ram_buffer == nullptr
        || out_vic_registers_buffer == nullptr) {
        return Result<ImportReport>::err(
            ErrorCode::InvalidDimensions,
            QStringLiteral("Null output buffer passed to ParseViceSnapshotToBuffers"));
    }

    const Result<std::shared_ptr<const ViceSnapshot>> loaded = ViceSnapshot::loadFromFile(filename);
    if (!loaded.isOk()) {
        return Result<ImportReport>::err(loaded.error().code, loaded.error().detail);
    }

    CopySnapshotToLegacyBuffers(
        *loaded.value(),
        buffer_64k,
        out_charset_address,
        out_screen_ram_address,
        out_color_ram_buffer,
        out_vic_registers_buffer,
        out_info);

    ImportReport report;
    report.bytesRead = loaded.value()->bytesRead();
    return Result<ImportReport>::ok(std::move(report));
}

} // namespace vchar64::vice
