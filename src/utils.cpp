/****************************************************************************
Copyright 2016-2026 Ricardo Quesada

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

// 8-bit ASCII-to-screen-code lookup tables for Commodore PETSCII and Atari ATASCII.

#include "utils.h"

#include <array>
#include <cstdint>

#include <QtGlobal>

#include "core/keymap.h"
#include "state.h"

namespace {

// Table taken from Contiki OS:
// https://github.com/contiki-os/contiki/blob/master/core/lib/petsciiconv.c
// clang-format off
constexpr std::array<uint8_t, 128> kAsciiToPetscii = {
    0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,
    0x14,0x09,0x0d,0x11,0x93,0x0a,0x0e,0x0f,
    0x10,0x0b,0x12,0x13,0x08,0x15,0x16,0x17,
    0x18,0x19,0x1a,0x1b,0x1c,0x1d,0x1e,0x1f,
    0x20,0x21,0x22,0x23,0x24,0x25,0x26,0x27,
    0x28,0x29,0x2a,0x2b,0x2c,0x2d,0x2e,0x2f,
    0x30,0x31,0x32,0x33,0x34,0x35,0x36,0x37,
    0x38,0x39,0x3a,0x3b,0x3c,0x3d,0x3e,0x3f,
    0x40,0xc1,0xc2,0xc3,0xc4,0xc5,0xc6,0xc7,
    0xc8,0xc9,0xca,0xcb,0xcc,0xcd,0xce,0xcf,
    0xd0,0xd1,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,
    0xd8,0xd9,0xda,0x5b,0x5c,0x5d,0x5e,0x5f,
    0xc0,0x41,0x42,0x43,0x44,0x45,0x46,0x47,
    0x48,0x49,0x4a,0x4b,0x4c,0x4d,0x4e,0x4f,
    0x50,0x51,0x52,0x53,0x54,0x55,0x56,0x57,
    0x58,0x59,0x5a,0xdb,0xdd,0xdd,0x5e,0xdf,
};
// clang-format on

} // namespace

quint8 utilsAsciiToScreenCode(const State* state, quint8 ascii)
{
    if (state == nullptr) {
        return 0U;
    }

    if (state->hasCustomKeyMap()) {
        return vchar64::MapAsciiWithKeyMap(state->keyMapConfig(), ascii);
    }

    switch (state->getKeyboardMapping()) {
    case State::KeyboardMapping::KEYBOARD_MAPPING_C64:
        return utilsAsciiToCommodore8Bit(ascii);
    case State::KeyboardMapping::KEYBOARD_MAPPING_ATARI8:
        return utilsAsciiToAtari8Bit(ascii);
    }
    return 0U;
}

quint8 utilsAsciiToCommodore8Bit(quint8 ascii)
{
    if (ascii >= 128U) {
        return ascii;
    }

    uint8_t petscii = kAsciiToPetscii[ascii];

    // Convert PETSCII to C64 screen code: http://sta.c64.org/cbm64pettoscr.html
    if (petscii <= 31U) {
        petscii = static_cast<uint8_t>(petscii + 128U);
    } else if (petscii <= 63U) {
        // PETSCII values 32..63 already match C64 screen codes without adjustment.
    } else if (petscii <= 95U) {
        petscii = static_cast<uint8_t>(petscii - 64U);
    } else if (petscii <= 127U) {
        petscii = static_cast<uint8_t>(petscii - 32U);
    } else if (petscii <= 159U) {
        petscii = static_cast<uint8_t>(petscii + 64U);
    } else if (petscii <= 191U) {
        petscii = static_cast<uint8_t>(petscii - 64U);
    } else if (petscii <= 254U) {
        petscii = static_cast<uint8_t>(petscii - 128U);
    } else {
        petscii = 94U;
    }

    return petscii;
}

quint8 utilsAsciiToAtari8Bit(quint8 ascii)
{
    if (ascii >= 128U) {
        return ascii;
    }

    if (ascii <= 0x1FU) {
        return 0U;
    }
    if (ascii <= 0x5FU) {
        return static_cast<quint8>(ascii - 0x20U);
    }
    return ascii;
}
