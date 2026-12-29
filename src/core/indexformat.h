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

#ifndef VCHAR64_CORE_INDEXFORMAT_H_
#define VCHAR64_CORE_INDEXFORMAT_H_

#include <QLatin1Char>
#include <QString>

namespace vchar64 {

// Formats a C64 char, tile, or map index as decimal followed by a `$`-prefixed
// uppercase hexadecimal value. Hex digits are zero-padded to at least two
// digits and widen naturally for values above 255. Negative (invalid) values
// are rendered as plain decimal.
//
// Examples:
// - 0   -> "0 ($00)"
// - 66  -> "66 ($42)"
// - 300 -> "300 ($12C)"
// - -1  -> "-1"
[[nodiscard]] inline QString formatIndexDecHex(int value)
{
    if (value < 0) {
        return QString::number(value);
    }
    const QString hex_digits = QString::number(value, 16).toUpper().rightJustified(2, QLatin1Char('0'));
    return QStringLiteral("%1 ($%2)").arg(value).arg(hex_digits);
}

} // namespace vchar64

#endif // VCHAR64_CORE_INDEXFORMAT_H_
