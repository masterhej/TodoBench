// SPDX-License-Identifier: GPL-3.0-or-later
#include "domain/markdown_diff.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace todobench {
namespace {

using Lines = std::vector<std::string_view>;
using Position = std::ptrdiff_t;
using Frontier = std::vector<Position>;
using Trace = std::vector<Frontier>;
constexpr Position maxDistance = 2000;

Lines split_lines(std::string_view text) {
    Lines result;
    while (!text.empty()) {
        const auto end = text.find_first_of("\r\n");
        result.push_back(text.substr(0, end));
        if (end == text.npos) break;
        text.remove_prefix(end + (text.substr(end).starts_with("\r\n") ? 2 : 1));
    }
    return result;
}

std::vector<DiffLine> side_by_side(const Lines& oldLines, const Lines& newLines) {
    std::vector<DiffLine> result;
    for (std::size_t i = 0; i < std::max(oldLines.size(), newLines.size()); ++i) {
        if (i < oldLines.size() && i < newLines.size() && oldLines[i] == newLines[i]) {
            result.push_back({DiffKind::Equal, std::string(oldLines[i]), i + 1, i + 1});
            continue;
        }
        if (i < oldLines.size()) result.push_back({DiffKind::Removed, std::string(oldLines[i]), i + 1, 0});
        if (i < newLines.size()) result.push_back({DiffKind::Added, std::string(newLines[i]), 0, i + 1});
    }
    return result;
}

// At distance d store just the d+1 reachable diagonals. Index j counts
// deletions, so x-y = 2*j-d. Use the same tie break during reconstruction.
bool insertion(const Frontier& previous, std::size_t j) {
    return j == 0 || (j < previous.size() && previous[j - 1] < previous[j]);
}

Position advance(const Lines& a, const Lines& b, Position x, Position diagonal) {
    Position y = x - diagonal;
    while (x < std::ssize(a) && y < std::ssize(b) && a[x] == b[y]) {
        ++x;
        ++y;
    }
    return x;
}

Trace shortest_path(const Lines& a, const Lines& b) {
    const auto delta = std::ssize(a) - std::ssize(b);
    if (delta > maxDistance || delta < -maxDistance) return {};
    Trace trace{{advance(a, b, 0, 0)}};
    if (delta == 0 && trace.front()[0] == std::ssize(a)) return {};
    for (Position d = 1; d <= maxDistance; ++d) {
        const auto& previous = trace.back();
        Frontier row(d + 1);
        for (Position j = 0; j <= d; ++j) {
            const auto x = insertion(previous, j) ? previous[j] : previous[j - 1] + 1;
            const auto diagonal = 2 * j - d;
            row[j] = advance(a, b, x, diagonal);
            if (diagonal == delta && row[j] == std::ssize(a)) return trace;
        }
        trace.push_back(std::move(row));
    }
    return {};
}

// Each saved row is the frontier immediately before one edit.
std::vector<DiffLine> reconstruct(const Lines& a, const Lines& b, const Trace& trace) {
    std::vector<DiffLine> result;
    auto x = std::ssize(a);
    auto y = std::ssize(b);
    for (auto d = std::ssize(trace); d > 0; --d) {
        const auto& previous = trace[d - 1];
        const auto j = (x - y + d) / 2;
        const bool add = insertion(previous, j);
        const auto start = add ? previous[j] : previous[j - 1] + 1;
        while (x > start) {
            result.push_back({DiffKind::Equal, std::string(a[x - 1]), std::size_t(x), std::size_t(y)});
            --x;
            --y;
        }
        if (add) {
            result.push_back({DiffKind::Added, std::string(b[y - 1]), 0, std::size_t(y)});
            --y;
        } else {
            result.push_back({DiffKind::Removed, std::string(a[x - 1]), std::size_t(x), 0});
            --x;
        }
    }
    while (x > 0) {
        result.push_back({DiffKind::Equal, std::string(a[x - 1]), std::size_t(x), std::size_t(x)});
        --x;
    }
    std::reverse(result.begin(), result.end());
    return result;
}

}  // namespace

std::vector<DiffLine> markdown_diff(std::string_view before, std::string_view after) {
    const auto a = split_lines(before);
    const auto b = split_lines(after);
    const auto trace = shortest_path(a, b);
    if (trace.empty()) return side_by_side(a, b);
    return reconstruct(a, b, trace);
}

}  // namespace todobench
