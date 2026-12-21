// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace todobench {

enum class DiffKind { Equal, Added, Removed };

struct DiffLine {
    DiffKind kind;
    std::string text;
    std::size_t oldLine{}, newLine{};  // One-based, zero for the missing side.
};

// Line text excludes terminators. Beyond 2000 edits, compare remaining lines
// side by side, emitting a removal followed by an addition for each mismatch.
std::vector<DiffLine> markdown_diff(std::string_view before, std::string_view after);

}  // namespace todobench
