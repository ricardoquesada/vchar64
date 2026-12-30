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

#include "utils.h"

#include <array>
#include <cstdint>

#include <QtGlobal>

#include "core/keymap.h"
#include "state.h"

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
        return vchar64::MapAsciiWithKeyMap(state->keyMapConfig(), ascii);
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
    // Preserve legacy C64 shifted (Lower/Upper) screen codes: 'a'..'z' -> $01..$1A,
    // 'A'..'Z' -> $41..$5A.
    static const std::array<uint8_t, 128> kC64Table = vchar64::BuildKeyMapPresetTable(
        vchar64::KeyMapPreset::kC64LowerScreen);
    return kC64Table[ascii];
}

quint8 utilsAsciiToAtari8Bit(quint8 ascii)
{
    if (ascii >= 128U) {
        return ascii;
    }
    static const std::array<uint8_t, 128> kAtariTable = vchar64::BuildKeyMapPresetTable(
        vchar64::KeyMapPreset::kAtari8BitInternal);
    return kAtariTable[ascii];
}
