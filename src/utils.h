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

// 8-bit ASCII-to-screencode conversion helpers for Commodore and Atari
// mappings.

#ifndef VCHAR64_UTILS_H_
#define VCHAR64_UTILS_H_

#include <QtGlobal>

class State;

// Maps a printable ASCII code to a screen code using `state`'s active key map
// (or the default C64 Upper/Graphics or Atari 8-bit ATASCII mapping).
[[nodiscard]] quint8 utilsAsciiToScreenCode(const State* state, quint8 ascii);

// Maps a printable ASCII code to its standard Commodore 8-bit PETSCII screen
// code.
[[nodiscard]] quint8 utilsAsciiToCommodore8Bit(quint8 ascii);

// Maps a printable ASCII code to its standard Atari 8-bit ATASCII internal
// screen code.
[[nodiscard]] quint8 utilsAsciiToAtari8Bit(quint8 ascii);

#endif // VCHAR64_UTILS_H_
